/* src/core/kits/kits_standin_ver.c — Pure-C23 1:1 Port of All 9 Stand-In Kits
 * (standin-*.js) and All 56 Version / 4-5 Star Operator Kits (ver-*.js).
 *
 * Zero-per-tick-malloc, deterministic IEEE-754 implementation using sh_kits_shared.h.
 * Registers all 65 operator kits via sh_opkits_register_standin_ver().
 */

#include "stronghold/sh_kits_shared.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

extern void sh_battle_kill_unit(ShBattle *b, int32_t unit_slot, int32_t killer_slot);

/* =========================================================================
 * Section 0: Shared Internal Helpers & Zero-Malloc Auxiliary Pool
 * ========================================================================= */

#define SV_AUX_CAP      128
#define SV_QUEUE_CAP    32
#define SV_SEEN_CAP     32
#define SV_ZONE_CAP     32
#define SV_LURE_CAP     16

typedef struct SvQueueItem {
    int32_t target_id;
    double until;
} SvQueueItem;

typedef struct SvUnitAux {
    bool in_use;
    const ShBattle *battle;
    int32_t unit_slot;
    int32_t unit_id;

    bool has_saved_prof;
    ShAttackProfile saved_prof;

    bool has_saved_range;
    int8_t saved_rel_rc[SH_MAX_RANGE_CELLS * 2];
    int16_t saved_rel_count;

    bool has_saved_bat;
    double saved_bat;

    /* Per-unit ID sets / queues (zero-malloc) */
    int32_t ids[SV_SEEN_CAP];
    int32_t id_count;

    SvQueueItem queue[SV_QUEUE_CAP];
    int32_t queue_count;

    /* Generic aux floats/ints for complex kits */
    double af[8];
    int32_t ai[8];
    int32_t last_tick;
} SvUnitAux;

typedef struct SvHboundZone {
    bool active;
    const ShBattle *battle;
    int32_t owner_slot;
    int32_t owner_id;
    int32_t last_tick;
    double x;
    double y;
    double radius;
    double until;
    double cut;
    double heavy_cut;
    double heavy_at;
} SvHboundZone;

typedef struct SvLureSource {
    bool active;
    const ShBattle *battle;
    int32_t unit_slot;
    int32_t unit_id;
    int32_t last_tick;
    double phys_cut;
    double arts_cut;
} SvLureSource;

typedef struct SvLureRoll {
    const ShBattle *battle;
    int32_t unit_id;
    int32_t stat_attacks;
    int32_t last_tick;
    bool miss;
} SvLureRoll;

static SvUnitAux g_sv_aux[SV_AUX_CAP];
static SvHboundZone g_sv_hbound_zones[SV_ZONE_CAP];
static SvLureSource g_sv_lures[SV_LURE_CAP];
static SvLureRoll g_sv_lure_rolls[SH_MAX_UNITS];

static void sv_prune_battle_tables(const ShBattle *b) {
    if (!b) return;
    int32_t t = b->tick_count;
    for (int32_t i = 0; i < SV_ZONE_CAP; i++) {
        if (g_sv_hbound_zones[i].active && g_sv_hbound_zones[i].battle == b &&
            (t < g_sv_hbound_zones[i].last_tick || (t == 0 && g_sv_hbound_zones[i].last_tick > 0))) {
            g_sv_hbound_zones[i].active = false;
        }
    }
    for (int32_t i = 0; i < SV_LURE_CAP; i++) {
        if (g_sv_lures[i].active && g_sv_lures[i].battle == b &&
            (t < g_sv_lures[i].last_tick || (t == 0 && g_sv_lures[i].last_tick > 0))) {
            g_sv_lures[i].active = false;
        }
    }
    for (int32_t i = 0; i < SH_MAX_UNITS; i++) {
        if (g_sv_lure_rolls[i].battle == b &&
            (t < g_sv_lure_rolls[i].last_tick || (t == 0 && g_sv_lure_rolls[i].last_tick > 0))) {
            g_sv_lure_rolls[i].battle = NULL;
        }
    }
}

static inline const ShTile *sv_tile(const ShGrid *g, int32_t r, int32_t c) {
    if (!g || !sh_grid_in_bounds(r, c)) return NULL;
    return &g->tiles[r * SH_COLS + c];
}

static inline bool sv_valid_slot(const ShBattle *b, int32_t slot) {
    return b != NULL && slot >= 0 && slot < b->unit_count;
}

static SvUnitAux *sv_aux_get(const ShBattle *b, const ShUnit *u, bool create) {
    if (!b || !u) return NULL;
    int32_t free_idx = -1;
    for (int32_t i = 0; i < SV_AUX_CAP; i++) {
        if (g_sv_aux[i].in_use) {
            if (g_sv_aux[i].battle == b && g_sv_aux[i].unit_slot == u->slot) {
                if (g_sv_aux[i].unit_id != u->id || b->tick_count < g_sv_aux[i].last_tick) {
                    /* Recycled battle/slot with new unit id or new battle on same heap addr */
                    memset(&g_sv_aux[i], 0, sizeof(SvUnitAux));
                    g_sv_aux[i].in_use = true;
                    g_sv_aux[i].battle = b;
                    g_sv_aux[i].unit_slot = u->slot;
                    g_sv_aux[i].unit_id = u->id;
                }
                g_sv_aux[i].last_tick = b->tick_count;
                return &g_sv_aux[i];
            }
        } else if (free_idx < 0) {
            free_idx = i;
        }
    }
    if (!create) return NULL;
    if (free_idx < 0) {
        /* Reclaim oldest slot from a different battle or dead unit */
        free_idx = u->slot % SV_AUX_CAP;
    }
    memset(&g_sv_aux[free_idx], 0, sizeof(SvUnitAux));
    g_sv_aux[free_idx].in_use = true;
    g_sv_aux[free_idx].battle = b;
    g_sv_aux[free_idx].unit_slot = u->slot;
    g_sv_aux[free_idx].unit_id = u->id;
    g_sv_aux[free_idx].last_tick = b->tick_count;
    return &g_sv_aux[free_idx];
}

static uint32_t sv_hook(ShOpKitCtx *ctx, ShHookEvent ev, ShHookFn fn,
                        void *ud, int32_t prio, bool once) {
    if (!ctx || !ctx->bus || !ctx->u) return 0u;
    uint32_t h = sh_hooks_on(ctx->bus, ev, fn, ud, prio, ctx->u->slot, once);
    ShAllyKitData *ad = sh_kit_ally_data(ctx->rt, ctx->u->slot);
    if (ad && h != 0u && ad->hook_count < SH_OPKIT_MAX_HOOKS) {
        ad->hook_handles[ad->hook_count++] = h;
    }
    return h;
}

static int32_t sv_sel_skill(const ShOpKitCtx *ctx, const char *s1,
                            const char *s2, const char *s3, int32_t def_idx) {
    if (ctx && ctx->skill_id && ctx->skill_id[0]) {
        if (s1 && strcmp(ctx->skill_id, s1) == 0) return 1;
        if (s2 && strcmp(ctx->skill_id, s2) == 0) return 2;
        if (s3 && strcmp(ctx->skill_id, s3) == 0) return 3;
    }
    if (ctx && ctx->skill_idx >= 0) {
        int32_t pick = ctx->skill_idx + 1;
        if (pick == 3 && !s3) pick = s2 ? 2 : 1;
        if (pick == 2 && !s2) pick = 1;
        if (pick >= 1 && pick <= 3) return pick;
    }
    return def_idx;
}

static inline double sv_sp_cost(const ShUnit *u, double def_sp) {
    double v = sh_kit_bb(u, "sp_cost", def_sp);
    return v > 0.0 ? v : def_sp;
}

static inline double sv_init_sp(const ShUnit *u, double def_init) {
    return sh_kit_bb(u, "init_sp", def_init);
}

static inline double sv_dur(const ShUnit *u, double def_dur) {
    double v = sh_kit_bb(u, "duration", def_dur);
    return v > 0.0 ? v : def_dur;
}

static inline int32_t sv_max_charges(const ShUnit *u, int32_t def_ch) {
    int32_t c = (int32_t)floor(sh_kit_bb(u, "max_charge_time", (double)def_ch));
    return c > 1 ? c : def_ch;
}

static inline ShAttackProfile *sv_profile_mut(ShBattle *b, ShUnit *u) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges) return NULL;
    return &b->ally_ranges[u->ally_idx].profile;
}

static inline ShUnitBase *sv_base_mut(ShBattle *b, ShUnit *u) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges) return NULL;
    return &b->ally_ranges[u->ally_idx].base;
}

static void sv_save_profile(ShBattle *b, ShUnit *u) {
    ShAttackProfile *p = sv_profile_mut(b, u);
    SvUnitAux *aux = sv_aux_get(b, u, true);
    if (!p || !aux) return;
    if (!aux->has_saved_prof) {
        aux->saved_prof = *p;
        aux->has_saved_prof = true;
    }
}

static void sv_restore_profile(ShBattle *b, ShUnit *u) {
    ShAttackProfile *p = sv_profile_mut(b, u);
    SvUnitAux *aux = sv_aux_get(b, u, false);
    if (!p || !aux || !aux->has_saved_prof) return;
    *p = aux->saved_prof;
    aux->has_saved_prof = false;
}

static void sv_apply_range(ShBattle *b, ShUnit *u, const int32_t *rel_rc, int32_t count) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges || !rel_rc || count <= 0) return;
    ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    SvUnitAux *aux = sv_aux_get(b, u, true);
    if (aux && !aux->has_saved_range) {
        aux->saved_rel_count = ar->rel_range_count;
        int32_t n = ar->rel_range_count > SH_MAX_RANGE_CELLS ? SH_MAX_RANGE_CELLS : ar->rel_range_count;
        if (n > 0) memcpy(aux->saved_rel_rc, ar->rel_range_rc, (size_t)(n * 2));
        aux->has_saved_range = true;
    }
    int32_t c = count > SH_MAX_RANGE_CELLS ? SH_MAX_RANGE_CELLS : count;
    ar->rel_range_count = (int16_t)c;
    for (int32_t i = 0; i < c * 2; i++) ar->rel_range_rc[i] = (int8_t)rel_rc[i];
    sh_unit_refresh_range(b, u);
}

static void sv_restore_range(ShBattle *b, ShUnit *u) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges) return;
    SvUnitAux *aux = sv_aux_get(b, u, false);
    if (!aux || !aux->has_saved_range) return;
    ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    ar->rel_range_count = aux->saved_rel_count;
    int32_t n = aux->saved_rel_count > SH_MAX_RANGE_CELLS ? SH_MAX_RANGE_CELLS : aux->saved_rel_count;
    if (n > 0) memcpy(ar->rel_range_rc, aux->saved_rel_rc, (size_t)(n * 2));
    aux->has_saved_range = false;
    sh_unit_refresh_range(b, u);
}

static void sv_release_blocked(ShBattle *b, ShUnit *u) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges) return;
    ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    for (int32_t i = 0; i < u->blocking_count; i++) {
        int32_t eslot = ar->blocking[i];
        if (sv_valid_slot(b, eslot) && b->units[eslot].blocked_by == u->slot) {
            b->units[eslot].blocked_by = -1;
        }
    }
    u->blocking_count = 0;
    u->block_used = 0;
}

static inline double sv_hp_ratio(const ShBattle *b, ShUnit *u) {
    if (!b || !u) return 1.0;
    const ShUnitStats *s = sh_unit_stats_fast(b, u);
    return s->max_hp > 0.0 ? (u->hp / s->max_hp) : 1.0;
}

static inline bool sv_adj4(const ShUnit *a, const ShUnit *u) {
    if (!a || !u) return false;
    int32_t dr = a->tile_r - u->tile_r;
    int32_t dc = a->tile_c - u->tile_c;
    if (dr < 0) dr = -dr;
    if (dc < 0) dc = -dc;
    return (dr + dc) == 1;
}

static bool sv_has_status(const ShBattle *b, const ShUnit *u, ShStatusId st) {
    if (!b || !u || !b->buff_pool) return false;
    for (int32_t i = 0; i < u->buff_count; i++) {
        if (b->buff_pool[u->buff_ids[i]].status == (uint8_t)st) return true;
    }
    return false;
}

static inline bool sv_in_any_burst(const ShBattle *b, ShUnit *e) {
    if (!b || !e) return false;
    if (sh_unit_stats_fast(b, e)->flags & SH_FLAG_BURST_LOCK) return true;
    return sv_has_status(b, e, SH_STATUS_BURN_BURST) ||
           sv_has_status(b, e, SH_STATUS_NEURAL_BURST) ||
           sv_has_status(b, e, SH_STATUS_NECROSIS_BURST) ||
           sv_has_status(b, e, SH_STATUS_APOPTOSIS_BURST) ||
           sv_has_status(b, e, SH_STATUS_EROSION_BURST);
}

static inline bool sv_is_airborne(const ShBattle *b, ShUnit *u) {
    if (!b || !u) return false;
    if (sh_unit_stats_fast(b, u)->flags & SH_FLAG_LIFTOFF) return true;
    return sh_unit_is_flying_fast(b, u);
}

static inline bool sv_unit_can_act(const ShBattle *b, ShUnit *u) {
    if (!b || !u || !sh_kit_unit_up(u)) return false;
    uint64_t fl = sh_unit_stats_fast(b, u)->flags;
    return (fl & (SH_FLAG_STUN | SH_FLAG_FREEZE | SH_FLAG_SLEEP | SH_FLAG_DISARM)) == 0u;
}

static inline bool sv_is_medic(const ShBattle *b, const ShUnit *a) {
    if (!b || !a || a->kind != SH_KIND_OP) return false;
    const ShOpKitState *st = sh_kit_state_unit(a);
    if (st) {
        if (st->subprof == SH_SUBPROF_MEDIC || st->subprof == SH_SUBPROF_CHAIN_MEDIC) return true;
    }
    const ShAttackProfile *p = sh_unit_profile_ro(b, a);
    return p && (p->is_heal || p->dmg_type == SH_DMG_HEAL);
}

static inline bool sv_is_caster(const ShBattle *b, const ShUnit *a) {
    if (!b || !a || a->kind != SH_KIND_OP) return false;
    const ShOpKitState *st = sh_kit_state_unit(a);
    if (st) {
        if (strcmp(st->char_id, "char_612_accast") == 0 || strcmp(st->char_id, "char_604_ccast") == 0) return true;
        if (strcmp(st->char_id, "char_614_acsupo") == 0 || strcmp(st->char_id, "char_606_csuppo") == 0) return false;
        if (st->subprof == SH_SUBPROF_BARD ||
            st->subprof == SH_SUBPROF_MEDIC || st->subprof == SH_SUBPROF_CHAIN_MEDIC) return false;
        if (st->subprof == SH_SUBPROF_CHAIN || st->subprof == SH_SUBPROF_DRONE ||
            st->subprof == SH_SUBPROF_MYSTIC) return true;
    }
    const ShAttackProfile *p = sh_unit_profile_ro(b, a);
    return p && !a->ground && !p->is_heal && p->dmg_type == SH_DMG_ARTS;
}

static inline bool sv_is_pioneer_or_guard(const ShUnit *a) {
    if (!a || a->kind != SH_KIND_OP) return false;
    const ShOpKitState *st = sh_kit_state_unit(a);
    if (st) {
        if (st->subprof == SH_SUBPROF_MUSHA || st->subprof == SH_SUBPROF_REAPER) return true;
        if (st->subprof == SH_SUBPROF_FORTRESS || st->subprof == SH_SUBPROF_MEDIC ||
            st->subprof == SH_SUBPROF_CHAIN_MEDIC || st->subprof == SH_SUBPROF_BARD) return false;
    }
    return a->ground;
}

static bool sv_is_student(const ShUnit *a) {
    if (!a || a->kind != SH_KIND_OP) return false;
    const ShOpKitState *st = sh_kit_state_unit(a);
    if (!st || !st->char_id[0]) return false;
    static const char *const k_students[7] = {
        "char_196_sunbr", "char_115_headbr", "char_194_leto",
        "char_405_absin", "char_195_glassb", "char_197_poca", "char_1051_headb2"
    };
    for (int32_t i = 0; i < 7; i++) {
        if (strcmp(st->char_id, k_students[i]) == 0) return true;
    }
    return false;
}

static bool sv_is_abyssal(const ShUnit *a) {
    if (!a || a->kind != SH_KIND_OP) return false;
    const ShOpKitState *st = sh_kit_state_unit(a);
    if (!st || !st->char_id[0]) return false;
    static const char *const k_abyss[7] = {
        "char_263_skadi", "char_143_ghost", "char_1023_ghost2",
        "char_474_glady", "char_218_cuttle", "char_4145_ulpia", "char_1012_skadi2"
    };
    for (int32_t i = 0; i < 7; i++) {
        if (strcmp(st->char_id, k_abyss[i]) == 0) return true;
    }
    return false;
}

static bool sv_is_minos(const ShUnit *a) {
    if (!a || a->kind != SH_KIND_OP) return false;
    const ShOpKitState *st = sh_kit_state_unit(a);
    if (!st || !st->char_id[0]) return false;
    static const char *const k_minos[8] = {
        "char_4166_varkis", "char_485_pallas", "char_275_breeze",
        "char_144_red", "char_302_glaze", "char_252_bibeak",
        "char_190_clour", "char_265_sophia"
    };
    for (int32_t i = 0; i < 8; i++) {
        if (strcmp(st->char_id, k_minos[i]) == 0) return true;
    }
    return false;
}

static bool sv_is_ranged_ally(const ShBattle *b, const ShUnit *a) {
    if (!b || !a) return false;
    if (!a->ground) return true;
    const ShAttackProfile *p = sh_unit_profile_ro(b, a);
    return p && p->ranged;
}

static bool sv_add_zero_def_buff(ShBattle *b, ShUnit *u, const char *key) {
    ShBuff bf;
    memset(&bf, 0, sizeof(bf));
    bf.key_hash = sh_key_hash(key);
    bf.source_uid = u->slot;
    bf.duration = INFINITY;
    bf.stacks = 1;
    bf.max_stacks = 1;
    bf.refresh = SH_REFRESH_REPLACE;
    bf.visible = true;
    bf.mul_mask = (1u << SH_MUL_DEF);
    bf.mul_vals[SH_MUL_DEF] = 0.0;
    return sh_unit_add_buff(b, u, &bf);
}

static void sv_activate_deploy_skill(ShSkillRuntime *sk, ShBattle *b, ShUnit *u) {
    if (!sk || !b || !u || !sh_kit_unit_up(u)) return;
    if (sk->active) sh_skill_rt_end(sk, b, u, SH_SK_END_WITHDRAWN);
    sk->charges = 1;
    if (sh_skill_rt_cast(sk, b, u) && b->hooks && sh_hooks_has(b->hooks, SH_HOOK_SKILL_START)) {
        ShHookCtx sc;
        sh_hook_ctx_init(&sc);
        sc.unit_slot = u->slot;
        sc.source_slot = u->slot;
        sh_hooks_emit(b->hooks, b, SH_HOOK_SKILL_START, &sc);
    }
}

static void sv_on_deploy_activate_cb(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !sv_valid_slot(b, slot)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShSkillRuntime *sk = sh_kit_skill_rt(rt, slot);
    if (!sk) return;
    if (hc->initial && sk->active) return;
    sv_activate_deploy_skill(sk, b, &b->units[slot]);
}

static void sv_set_trig_range(ShSkillRuntime *sk, const int32_t *rel_rc, int32_t count) {
    if (!sk || !rel_rc || count <= 0) return;
    if (count > SH_MAX_RANGE_CELLS) count = SH_MAX_RANGE_CELLS;
    sk->has_range_override = true;
    sk->range_override_count = (int16_t)count;
    for (int32_t i = 0; i < count * 2; i++) sk->range_override_rc[i] = (int8_t)rel_rc[i];
}

static bool sv_is_abnormal(ShStatusId s) {
    switch (s) {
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

/* Standard range grids used by stand-in and version kits */
static const int32_t SV_GRID_3X3[18] = {
    -1, -1, -1, 0, -1, 1,
     0, -1,  0, 0,  0, 1,
     1, -1,  1, 0,  1, 1
};

static const int32_t SV_GRID_TOUCH_S2[30] = {
    -1, 0, -1, 1, -1, 2, -1, 3, -1, 4,
     0, 0,  0, 1,  0, 2,  0, 3,  0, 4,
     1, 0,  1, 1,  1, 2,  1, 3,  1, 4
};

static const int32_t SV_GRID_TOUCH_S3[36] = {
    -1, 0, -1, 1, -1, 2, -1, 3, -1, 4, -1, 5,
     0, 0,  0, 1,  0, 2,  0, 3,  0, 4,  0, 5,
     1, 0,  1, 1,  1, 2,  1, 3,  1, 4,  1, 5
};

static const int32_t SV_GRID_CASTER_WIDE[26] = {
    -1, 0, -1, 1, -1, 2, -1, 3,
     0, 0,  0, 1,  0, 2,  0, 3,  0, 4,
     1, 0,  1, 1,  1, 2,  1, 3
};

static const int32_t SV_GRID_ACCAST_SPCX[20] = {
    -1, 0, -1, 1, -1, 2,
     0, 0,  0, 1,  0, 2,  0, 3,
     1, 0,  1, 1,  1, 2
};

static const int32_t SV_GRID_ACPION_S3[26] = {
    -2, 0,
    -1, -1, -1, 0, -1, 1,
     0, -2,  0, -1, 0, 0, 0, 1, 0, 2,
     1, -1,  1, 0,  1, 1,
     2, 0
};

static const int32_t SV_GRID_ACSUPO_S3[38] = {
    -2, -1, -2, 0, -2, 1,
    -1, -1, -1, 0, -1, 1, -1, 2,
     0, -1,  0, 0,  0, 1,  0, 2,  0, 3,
     1, -1,  1, 0,  1, 1,  1, 2,
     2, -1,  2, 0,  2, 1
};

/* =========================================================================
 * PART 1: ALL 9 STAND-IN OPERATORS (standin-*.js)
 * ========================================================================= */

/* -------------------------------------------------------------------------
 * 1/65. Sharp (char_609_acguad) — standin-acguad.js
 * T1: +atk, +dodge_phys. T2: after interval (30s) deployed, +attack_speed.
 * DRE-X trait: vs blocked enemy, dmg * atk_scale.
 * S1: +atk, double hit w/ prob1. S2: DEF=0, +max_hp, atk_scale.
 * S3: +atk, +atk_each_stack per attack on same target (reset on target swap, cap max_atk_stack_cnt), undying (HP >= 1).
 * ------------------------------------------------------------------------- */
static void acguad_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    double p = sh_kit_bb(u, "attack@prob1", 0.25);
    if (p > 0.0 && sh_rng_chance(&b->rng, p)) {
        int32_t tgt = -1;
        if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, &tgt) > 0) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 1.0);
            o.is_attack = true;
            o.is_skill = true;
            sh_kit_deal_damage(b, u->slot, tgt, &o);
        }
    }
}

static void acguad_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_add_zero_def_buff(b, u, "acguad:s2def0");
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) {
        double sc = sh_kit_bb(u, "attack@atk_scale", 1.8);
        if (sc > 0.0) p->dmg_mul *= sc;
    }
}

static void acguad_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sh_kit_remove_buff_tag(b, u->slot, "acguad:s2def0");
    sv_restore_profile(b, u);
}

static void acguad_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sh_kit_remove_buff_tag(b, u->slot, "acguad:s3stack");
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) {
        st->i[1] = -1; /* last target id */
        st->i[2] = 0;  /* stacks */
    }
}

static void acguad_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sh_kit_remove_buff_tag(b, u->slot, "acguad:s3stack");
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) {
        st->i[1] = -1;
        st->i[2] = 0;
    }
}

static void acguad_before_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || (hc->source_slot != slot && hc->unit_slot != slot) || !sv_valid_slot(b, slot)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!sh_kit_skill_active(rt, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || st->i[0] != 3) return;
    double layer = sh_kit_bb(u, "atk_each_stack", 0.2);
    int32_t cap = (int32_t)floor(sh_kit_bb(u, "max_atk_stack_cnt", 8.0));
    if (cap < 1) cap = 1;
    if (!(layer > 0.0)) return;
    int32_t tgt = (sv_valid_slot(b, hc->target_slot) && b->units[hc->target_slot].side == SH_SIDE_ENEMY &&
                   b->units[hc->target_slot].alive) ? hc->target_slot : -1;
    if (tgt < 0 && sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, &tgt) <= 0) return;
    int32_t tid = b->units[tgt].id;
    if (st->i[1] != tid) {
        st->i[1] = tid;
        st->i[2] = 0;
        sh_kit_remove_buff_tag(b, u->slot, "acguad:s3stack");
    }
    if (st->i[2] < cap) st->i[2]++;
    ShKitBuffSpec sb = {0};
    sb.atk_pct = layer * (double)st->i[2];
    sb.refresh = SH_REFRESH_REPLACE;
    sh_kit_add_buff(b, u->slot, u->slot, "acguad:s3stack", &sb);
}

static void acguad_on_fatal(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShOpKitState *st = sh_kit_state(rt, slot);
    if (st && st->i[0] == 3 && sh_kit_skill_active(rt, slot)) {
        hc->prevented = true;
    }
}

static void acguad_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !sv_valid_slot(b, hc->target_slot)) return;
    if (hc->dmg_type == SH_DMG_ELEMENTAL) return;
    double bscale = sh_kit_trait_bb(&b->units[slot], "atk_scale", 0.0);
    if (bscale > 0.0 && b->units[hc->target_slot].blocked_by >= 0) {
        hc->amount *= bscale;
    }
}

static void acguad_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    double after = sh_kit_talent_bb(u, 1, "interval", 30.0);
    double aspd = sh_kit_talent_bb(u, 1, "attack_speed", 15.0);
    bool want = sh_kit_unit_up(u) && (b->time - u->deployed_at >= after - 1e-9);
    ShKitBuffSpec bs = {0};
    bs.aspd = aspd;
    sh_kit_hold_buff(b, slot, slot, "acguad:t2", want && aspd != 0.0, &bs);
}

static bool kit_char_609_acguad(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_acguad_1", "skchr_acguad_2", "skchr_acguad_3", 3);
    ctx->st->i[0] = sel;
    ctx->st->i[1] = -1;
    ctx->st->i[2] = 0;

    /* T1: +ATK, +phys dodge */
    ShKitBuffSpec t1 = {0};
    t1.atk_pct = sh_kit_talent_bb(u, 0, "atk", 0.12);
    t1.dodge_phys = sh_kit_talent_bb(u, 0, "prob", 0.20);
    t1.persist = true;
    if (t1.atk_pct != 0.0 || t1.dodge_phys != 0.0) sh_kit_add_buff(b, u->slot, u->slot, "acguad:t1", &t1);

    /* T2 & DRE-X & S3 fatal guard */
    sv_hook(ctx, SH_HOOK_TICK, acguad_on_tick, (void *)(intptr_t)u->slot, 0, false);
    sv_hook(ctx, SH_HOOK_HIT, acguad_on_hit, (void *)(intptr_t)u->slot, 0, false);
    if (sel == 3) sv_hook(ctx, SH_HOOK_FATAL, acguad_on_fatal, (void *)(intptr_t)u->slot, 10, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.8);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 30.0), sv_init_sp(u, 15.0), sv_dur(u, 25.0), &sb, NULL, NULL, NULL, NULL);
        if (sk) sk->on_attack = acguad_s1_atk;
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.hp_pct = sh_kit_bb(u, "max_hp", 0.6);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 35.0), sv_init_sp(u, 20.0), sv_dur(u, 25.0), &sb,
            acguad_s2_start, acguad_s2_end, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.9);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 40.0), sv_init_sp(u, 25.0), sv_dur(u, 25.0), &sb,
            acguad_s3_start, acguad_s3_end, NULL, NULL);
        sv_hook(ctx, SH_HOOK_BEFORE_ATTACK, acguad_before_attack, (void *)(intptr_t)u->slot, -100, false);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 2/65. Lord Sharp (char_617_sharp2) — standin-sharp2.js
 * T1: +atk, +dodge_arts. T2: >= cnt enemies in range -> +attack_speed.
 * LOR-X module: magic_atk_scale -> loseHp(target, atk * magic_atk_scale) on damaged.
 * S1: +atk, +aspd, max_target targets, full ranged damage.
 * ------------------------------------------------------------------------- */
static void sharp2_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) {
        int32_t mt = (int32_t)floor(sh_kit_bb(u, "attack@max_target", 2.0));
        p->max_targets = mt > 1 ? mt : 2;
        p->dmg_mul = 1.0;
    }
}

static void sharp2_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_profile(b, u);
}

static void sharp2_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    int32_t cnt = (int32_t)floor(sh_kit_talent_bb(u, 1, "cnt", 2.0));
    if (cnt < 1) cnt = 1;
    double aspd = sh_kit_talent_bb(u, 1, "attack_speed", 18.0);
    bool want = false;
    if (sh_kit_unit_up(u) && aspd != 0.0) {
        int32_t foes[SH_MAX_ENEMIES];
        int32_t n = sh_kit_enemies_in_range(b, slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
        want = (n >= cnt);
    }
    ShKitBuffSpec bs = {0};
    bs.aspd = aspd;
    sh_kit_hold_buff(b, slot, slot, "sharp2:t2", want, &bs);
}

static void sharp2_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !sv_valid_slot(b, hc->target_slot)) return;
    if (hc->dmg_type == SH_DMG_ELEMENTAL) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (sh_kit_skill_active(rt, slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY || e->blocked_by == slot) return;
    int32_t dr = 0, dc = 0;
    sh_dir_vec((ShDir)u->dir, &dr, &dc);
    if (sh_body_on_tile(e, u->tile_r, u->tile_c) || sh_body_on_tile(e, u->tile_r + dr, u->tile_c + dc)) return;
    double rscale = sh_kit_trait_bb(u, "atk_scale", 0.8);
    if (rscale > 0.0 && rscale < 1.0) hc->amount *= rscale;
}

static void sharp2_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !sv_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || st->i[1]) return;
    if (!sh_kit_unit_up(u) || e->side != SH_SIDE_ENEMY || !e->alive || !(e->hp > 0.0)) return;
    double magic = sh_kit_talent_bb(u, 2, "magic_atk_scale",
                                    sh_kit_module_bb(u, "magic_atk_scale", 0.0));
    if (magic > 0.0) {
        st->i[1] = 1;
        sh_deal_hp_lose(b, slot, hc->target_slot, sh_unit_stats_fast(b, u)->atk * magic);
        st->i[1] = 0;
    }
}

static bool kit_char_617_sharp2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShKitBuffSpec t1 = {0};
    t1.atk_pct = sh_kit_talent_bb(u, 0, "atk", 0.12);
    t1.dodge_arts = sh_kit_talent_bb(u, 0, "prob", 0.20);
    t1.persist = true;
    if (t1.atk_pct != 0.0 || t1.dodge_arts != 0.0) sh_kit_add_buff(b, u->slot, u->slot, "sharp2:t1", &t1);

    sv_hook(ctx, SH_HOOK_HIT, sharp2_on_hit, (void *)(intptr_t)u->slot, 0, false);
    sv_hook(ctx, SH_HOOK_TICK, sharp2_on_tick, (void *)(intptr_t)u->slot, 0, false);
    if (sh_kit_talent_bb(u, 2, "magic_atk_scale", sh_kit_module_bb(u, "magic_atk_scale", 0.0)) > 0.0) {
        sv_hook(ctx, SH_HOOK_DAMAGED, sharp2_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    }

    ShKitBuffSpec sb = {0};
    sb.atk_pct = sh_kit_bb(u, "atk", 0.8);
    sb.aspd = sh_kit_bb(u, "attack_speed", 35.0);
    sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
        sv_sp_cost(u, 35.0), sv_init_sp(u, 20.0), sv_dur(u, 25.0), &sb,
        sharp2_s1_start, sharp2_s1_end, NULL, NULL);
    return true;
}

/* -------------------------------------------------------------------------
 * 3/65. Misery (char_615_acspec) — standin-acspec.js
 * T1: +atk, double hit prob. T2: exactly cnt enemies on self+4 adj -> +atk.
 * EXE-X module: lonely -> +atk.
 * S1: ON_DEPLOY duration (10s), +dodge_phys, raised double-hit prob.
 * S2: ON_DEPLOY duration (10s), +atk, +aspd.
 * S3: PASSIVE, on deploy 3x3 ground phys burst + pull unblocked + sluggish.
 * ------------------------------------------------------------------------- */
static void acspec_space_burst(ShBattle *b, ShUnit *u) {
    if (!b || !u || !sh_kit_unit_up(u)) return;
    double scale = sh_kit_bb(u, "atk_scale", 2.8);
    int32_t force = (int32_t)floor(sh_kit_bb(u, "force", 0.0));
    double slug = sh_kit_bb(u, "sluggish", 2.5);
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, SV_GRID_3X3, 9, false, true, false, foes, SH_MAX_ENEMIES);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, scale);
    o.is_skill = true;
    for (int32_t i = 0; i < fn; i++) {
        sh_kit_deal_damage(b, u->slot, foes[i], &o);
    }
    for (int32_t i = 0; i < fn; i++) {
        ShUnit *e = &b->units[foes[i]];
        if (!e->alive || e->blocked_by >= 0) continue;
        sh_kit_pull_to_front(b, u->slot, foes[i], force);
        if (e->alive && slug > 0.0) sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_SLUGGISH, slug, 0.0);
    }
}

static void acspec_update_toggles(ShBattle *b, ShUnit *u) {
    if (!b || !u) return;
    int32_t slot = u->slot;
    /* T2: exactly cnt enemies on self + 4 adj */
    int32_t cnt = (int32_t)floor(sh_kit_talent_bb(u, 1, "cnt", 1.0));
    double t2_atk = sh_kit_talent_bb(u, 1, "atk", 0.20);
    bool want_t2 = false;
    if (sh_kit_unit_up(u) && t2_atk != 0.0) {
        int32_t foes[SH_MAX_ENEMIES];
        int32_t n = sh_kit_enemies_in_range(b, slot, SH_KIT_GRID_X5, 5, true, false, true, foes, SH_MAX_ENEMIES);
        want_t2 = (n == (cnt > 0 ? cnt : 1));
    }
    ShKitBuffSpec b2 = {0};
    b2.atk_pct = t2_atk;
    sh_kit_hold_buff(b, slot, slot, "acspec:t2", want_t2, &b2);

    /* Module EXE-X: lonely */
    double mod_atk = sh_kit_trait_bb(u, "atk", 0.0);
    if (mod_atk > 0.0) {
        ShKitBuffSpec bm = {0};
        bm.atk_pct = mod_atk;
        sh_kit_hold_buff(b, slot, slot, "acspec:module", sh_kit_unit_up(u) && sh_kit_unit_lonely(b, u, false), &bm);
    }
}

static void acspec_on_deploy_toggles(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !sv_valid_slot(b, slot)) return;
    acspec_update_toggles(b, &b->units[slot]);
}

static void acspec_on_deploy_s3(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !sv_valid_slot(b, slot)) return;
    acspec_update_toggles(b, &b->units[slot]);
    acspec_space_burst(b, &b->units[slot]);
}

static void acspec_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    acspec_update_toggles(b, &b->units[slot]);
}

static void acspec_before_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || (hc->source_slot != slot && hc->unit_slot != slot) || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShOpKitState *st = sh_kit_state(rt, slot);
    if (!st || !sh_kit_unit_up(u)) return;
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (!p) return;
    double base_p = sh_kit_talent_bb(u, 0, "attack@prob", 0.25);
    double prob = (st->i[0] == 1 && sh_kit_skill_active(rt, slot)) ? sh_kit_bb(u, "attack@prob", 0.65) : base_p;
    p->multi_hit = (prob > 0.0 && sh_rng_chance(&b->rng, prob)) ? 2 : 1;
}

static bool kit_char_615_acspec(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_acspec_1", "skchr_acspec_2", "skchr_acspec_3", 3);
    ctx->st->i[0] = sel;
    ctx->st->i[3] = u->stat_attacks;

    ShKitBuffSpec t1 = {0};
    t1.atk_pct = sh_kit_talent_bb(u, 0, "atk", 0.0);
    t1.persist = true;
    if (t1.atk_pct != 0.0) sh_kit_add_buff(b, u->slot, u->slot, "acspec:t1", &t1);

    sv_hook(ctx, SH_HOOK_TICK, acspec_on_tick, (void *)(intptr_t)u->slot, 0, false);
    sv_hook(ctx, SH_HOOK_DEPLOY, acspec_on_deploy_toggles, (void *)(intptr_t)u->slot, 0, false);
    sv_hook(ctx, SH_HOOK_BEFORE_ATTACK, acspec_before_attack, (void *)(intptr_t)u->slot, 0, false);
    acspec_update_toggles(b, u);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.dodge_phys = sh_kit_bb(u, "prob", 0.50);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_NEVER, SH_SP_NONE,
            0.0, 0.0, sv_dur(u, 10.0), &sb, NULL, NULL, NULL, NULL);
        sv_hook(ctx, SH_HOOK_DEPLOY, sv_on_deploy_activate_cb, (void *)(intptr_t)u->slot, 0, false);
        sv_activate_deploy_skill(sk, b, u);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.70);
        sb.aspd = sh_kit_bb(u, "attack_speed", 35.0);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_NEVER, SH_SP_NONE,
            0.0, 0.0, sv_dur(u, 10.0), &sb, NULL, NULL, NULL, NULL);
        sv_hook(ctx, SH_HOOK_DEPLOY, sv_on_deploy_activate_cb, (void *)(intptr_t)u->slot, 0, false);
        sv_activate_deploy_skill(sk, b, u);
    } else {
        sh_kit_setup_skill_passive(ctx->rt, u->slot, NULL, NULL, NULL, NULL);
        sv_hook(ctx, SH_HOOK_DEPLOY, acspec_on_deploy_s3, (void *)(intptr_t)u->slot, -10, false);
        if (sh_kit_unit_up(u)) acspec_space_burst(b, u);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 4/65. Touch (char_613_acmedc) — standin-acmedc.js
 * T1: healed ally gains +sp. T2: ally op dies in range -> Touch gains +sp.
 * PHY-X trait: heal ally < hp_ratio -> * heal_scale.
 * S1: +atk, prob chance of extra heal.
 * S2: range 3-10, multi-target heal, global Medic +atk aura.
 * S3: range 5-2, +atk, 2 targets, <hp_ratio * heal_scale, +30% extra heal on target or ortho neighbor.
 * ------------------------------------------------------------------------- */
static bool acmedc_s2_medic_filter(const ShBattle *b, const ShUnit *src, const ShUnit *target, void *ud) {
    (void)ud;
    return target && target->player_idx == src->player_idx && sv_is_medic(b, target);
}

static void acmedc_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    sv_apply_range(b, u, SV_GRID_TOUCH_S2, 15);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) {
        p->is_heal = true;
        p->dmg_type = SH_DMG_HEAL;
        int32_t mt = (int32_t)floor(sh_kit_bb(u, "attack@max_target", 2.0));
        p->max_targets = mt > 1 ? mt : 2;
    }
}

static void acmedc_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_range(b, u);
    sv_restore_profile(b, u);
}

static void acmedc_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    sv_apply_range(b, u, SV_GRID_TOUCH_S3, 18);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) {
        p->is_heal = true;
        p->dmg_type = SH_DMG_HEAL;
        int32_t mt = (int32_t)floor(sh_kit_bb(u, "attack@max_target", 2.0));
        p->max_targets = mt > 1 ? mt : 2;
    }
}

static void acmedc_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_range(b, u);
    sv_restore_profile(b, u);
}

static void acmedc_on_heal(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !sv_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *tg = &b->units[hc->target_slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShOpKitState *st = sh_kit_state(rt, slot);
    if (!st) return;

    double raw_base = hc->amount;
    const ShUnitStats *tgs = sh_unit_stats_fast(b, tg);
    double eff_hp = tg->hp + (st->i[2] ? st->f[3] : 0.0);
    double hr = (tgs->max_hp > 0.0) ? fmin(1.0, eff_hp / tgs->max_hp) : 1.0;

    /* PHY-X module low-HP heal boost */
    double phy_scale = sh_kit_trait_bb(u, "heal_scale", 1.0);
    double phy_ratio = sh_kit_trait_bb(u, "hp_ratio", 0.0);
    if (phy_scale != 1.0 && phy_ratio > 0.0 && hr < phy_ratio - 1e-9) {
        hc->amount *= phy_scale;
    }
    /* S3 low-HP heal boost */
    if (st->i[0] == 3 && sh_kit_skill_active(rt, slot)) {
        double s3_scale = sh_kit_bb(u, "heal_scale", 1.35);
        double s3_ratio = sh_kit_bb(u, "hp_ratio", 0.5);
        if (s3_scale != 1.0 && s3_ratio > 0.0 && hr < s3_ratio - 1e-9) {
            hc->amount *= s3_scale;
        }
    }
    /* T1: grant SP to healed ally */
    double sp = sh_kit_talent_bb(u, 0, "sp", 2.0);
    if (sp > 0.0 && tg->kind != SH_KIND_DEVICE) {
        sh_kit_grant_sp(rt, hc->target_slot, sp, SH_SP_REASON_GRANT);
    }

    /* S1 / S3 immediate extra heal (matches JS onHit timing & target selection) */
    if (!st->i[2] && sh_kit_skill_active(rt, slot) && raw_base > 0.0) {
        if (st->i[0] == 1) {
            double p = sh_kit_bb(u, "attack@prob", 0.40);
            if (p > 0.0 && sh_rng_chance(&b->rng, p)) {
                st->i[2] = 1;
                st->f[3] = hc->amount;
                sh_kit_heal(b, slot, hc->target_slot, raw_base, false, 0.0, false);
                st->f[3] = 0.0;
                st->i[2] = 0;
            }
        } else if (st->i[0] == 3) {
            double extra = sh_kit_bb(u, "attack@addition_heal_scale", 0.30);
            int32_t atk_seq = u->stat_attacks + 1;
            if (extra > 0.0 && st->i[3] != atk_seq) {
                st->i[3] = atk_seq;
                int32_t primary = hc->target_slot;
                int32_t best = primary;
                double best_r = (tgs->max_hp > 0.0) ? fmin(1.0, (tg->hp + hc->amount) / tgs->max_hp) : 1.0;
                for (int32_t i = 0; i < b->ally_count; i++) {
                    int32_t as = b->ally_slots[i];
                    ShUnit *a = &b->units[as];
                    if (as == primary || !sh_kit_unit_up(a) || a->kind == SH_KIND_DEVICE) continue;
                    if (a->player_idx != u->player_idx) continue;
                    const ShUnitStats *as_st = sh_unit_stats_fast(b, a);
                    if (as_st->flags & (SH_FLAG_NO_HEAL | SH_FLAG_HEAL_FREE)) continue;
                    if (!sv_adj4(a, tg)) continue;
                    double r = (as_st->max_hp > 0.0) ? (a->hp / as_st->max_hp) : 1.0;
                    if (r < best_r - 1e-9) { best = as; best_r = r; }
                }
                st->i[2] = 1;
                st->f[3] = (best == primary) ? hc->amount : 0.0;
                sh_kit_heal(b, slot, best, raw_base * extra, false, 0.0, false);
                st->f[3] = 0.0;
                st->i[2] = 0;
            }
        }
    }
}

static void acmedc_on_death(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !sv_valid_slot(b, slot) || !sv_valid_slot(b, hc->unit_slot)) return;
    if (hc->unit_slot == slot) return;
    ShUnit *u = &b->units[slot];
    ShUnit *d = &b->units[hc->unit_slot];
    if (!sh_kit_unit_up(u) || d->kind != SH_KIND_OP || d->player_idx != u->player_idx) return;
    double sp = sh_kit_talent_bb(u, 1, "sp", 6.0);
    if (sp > 0.0 && u->ally_idx >= 0 && b->ally_ranges) {
        int32_t k = d->tile_r * SH_COLS + d->tile_c;
        if (k >= 0 && k < SH_TILES &&
            (b->ally_ranges[u->ally_idx].range_key_bits[k >> 6] & (UINT64_C(1) << (k & 63)))) {
            sh_kit_grant_sp(sh_kit_runtime_for_battle(b), slot, sp, SH_SP_REASON_GRANT);
        }
    }
}

static bool kit_char_613_acmedc(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_acmedc_1", "skchr_acmedc_2", "skchr_acmedc_3", 3);
    ctx->st->i[0] = sel;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) { p->is_heal = true; p->dmg_type = SH_DMG_HEAL; }

    sv_hook(ctx, SH_HOOK_HEAL, acmedc_on_heal, (void *)(intptr_t)u->slot, 10, false);
    sv_hook(ctx, SH_HOOK_DEATH, acmedc_on_death, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.45);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
            sv_sp_cost(u, 30.0), sv_init_sp(u, 15.0), sv_dur(u, 20.0), &sb, NULL, NULL, NULL, NULL);
    } else if (sel == 2) {
        ShKitAuraCfg ac = {0};
        ac.key = "acmedc:apocalypse";
        ac.target_side = SH_SIDE_ALLY;
        ac.area = SH_AURA_AREA_GLOBAL;
        ac.include_self = true;
        ac.ops_only = true;
        ac.only_while_skill = true;
        ac.strongest_only = true;
        ac.spec.atk_pct = sh_kit_bb(u, "attack@atk", 0.35);
        ac.spec.value = ac.spec.atk_pct;
        ac.filter_fn = acmedc_s2_medic_filter;
        if (ac.spec.atk_pct > 0.0) sh_kit_register_aura(ctx->rt, u->slot, &ac);

        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
            sv_sp_cost(u, 40.0), sv_init_sp(u, 20.0), sv_dur(u, 30.0), NULL,
            acmedc_s2_start, acmedc_s2_end, NULL, NULL);
        sv_set_trig_range(sk, SV_GRID_TOUCH_S2, 15);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.50);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
            sv_sp_cost(u, 45.0), sv_init_sp(u, 25.0), sv_dur(u, 40.0), &sb,
            acmedc_s3_start, acmedc_s3_end, NULL, NULL);
        sv_set_trig_range(sk, SV_GRID_TOUCH_S3, 18);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 5/65. Mechanist (char_610_acfend) — standin-acfend.js
 * T1: +def, extra +def when HP < hp_ratio. T2: blocked enemies ASPD down (x talent_mult in S2).
 * PRO-X: blocking -> +def.
 * S1: +max_hp, +def. S2: +def, enhances T2 ASPD down. S3: +def, +block_cnt, 1/s arts AoE to blocked.
 * ------------------------------------------------------------------------- */
static void acfend_apply_feedback(ShBattle *b, ShUnit *u) {
    if (!b || !u || !sh_kit_unit_up(u) || u->ally_idx < 0 || !b->ally_ranges) return;
    double fb = sh_kit_talent_bb(u, 1, "attack_speed", -7.0);
    if (fb == 0.0) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShOpKitState *st = sh_kit_state(rt, u->slot);
    bool s2 = (st && st->i[0] == 2 && sh_kit_skill_active(rt, u->slot));
    double mult = s2 ? sh_kit_bb(u, "talent_mult", 2.0) : 1.0;
    const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    for (int32_t i = 0; i < u->blocking_count; i++) {
        int32_t es = ar->blocking[i];
        if (!sv_valid_slot(b, es) || !b->units[es].alive) continue;
        ShKitBuffSpec bf = {0};
        bf.aspd = fb * mult;
        bf.refresh = SH_REFRESH_REPLACE;
        if (s2) {
            if (!sh_kit_has_buff(b, es, "acfend:feedback2")) {
                sh_kit_remove_buff_tag(b, es, "acfend:feedback");
                sh_kit_add_buff(b, es, u->slot, "acfend:feedback2", &bf);
            }
        } else if (!sh_kit_has_buff(b, es, "acfend:feedback2") && !sh_kit_has_buff(b, es, "acfend:feedback")) {
            sh_kit_add_buff(b, es, u->slot, "acfend:feedback", &bf);
        }
    }
}

static void acfend_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    acfend_apply_feedback(b, u);
}

static void acfend_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    uint32_t kh_fb2 = sh_key_hash("acfend:feedback2");
    for (int32_t i = 0; i < b->enemy_count; i++) {
        ShUnit *e = &b->units[b->enemy_slots[i]];
        int32_t bi = sh_unit_find_buff(b, e, kh_fb2);
        if (bi >= 0 && b->buff_pool[e->buff_ids[bi]].source_uid == u->slot) {
            sh_unit_remove_buff_idx(b, e, bi);
        }
    }
}

static void acfend_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)b; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) st->f[0] = 0.0;
}

static void acfend_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || !sh_kit_unit_up(u) || u->ally_idx < 0 || !b->ally_ranges) return;
    st->f[0] += dt;
    double scale = sh_kit_bb(u, "atk_scale", 1.1);
    int32_t guard = 0;
    while (st->f[0] + 1e-6 >= 1.0 && guard++ < 8) {
        st->f[0] -= 1.0;
        const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, scale);
        o.is_skill = true;
        for (int32_t i = 0; i < u->blocking_count; i++) {
            int32_t es = ar->blocking[i];
            if (sv_valid_slot(b, es) && b->units[es].alive) {
                sh_kit_deal_damage(b, u->slot, es, &o);
            }
        }
    }
}

static void acfend_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return;
    /* PRO-X module DEF while blocking (every tick, matching JS toggleBuff) */
    double md = sh_kit_trait_bb(u, "def", 0.0);
    if (md != 0.0) {
        ShKitBuffSpec mb = {0};
        mb.def_pct = md;
        sh_kit_hold_buff(b, slot, slot, "acfend:pro", sh_kit_unit_up(u) && u->blocking_count > 0, &mb);
    }

    double dt = (hc && hc->dt > 0.0) ? hc->dt : SH_TICK;
    st->f[1] += dt;
    if (st->f[1] + 1e-9 < 0.1) return;
    st->f[1] -= 0.1;

    /* T1 extra DEF below hp_ratio */
    double extra = sh_kit_talent_bb(u, 0, "acfend_t_1[extra].def", 0.15);
    double ratio = sh_kit_talent_bb(u, 0, "hp_ratio", 0.50);
    if (extra != 0.0 && ratio > 0.0) {
        ShKitBuffSpec eb = {0};
        eb.def_pct = extra;
        sh_kit_hold_buff(b, slot, slot, "acfend:t1:extra", sh_kit_unit_up(u) && sv_hp_ratio(b, u) < ratio - 1e-9, &eb);
    }
    /* Clear feedback buffs on unblocked enemies (outlives Mechanist knock-out while blocked) */
    uint32_t kh_fb = sh_key_hash("acfend:feedback");
    uint32_t kh_fb2 = sh_key_hash("acfend:feedback2");
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t es = b->enemy_slots[i];
        ShUnit *e = &b->units[es];
        if (!e->alive || e->blocked_by >= 0) continue;
        int32_t bi = sh_unit_find_buff(b, e, kh_fb);
        if (bi >= 0 && b->buff_pool[e->buff_ids[bi]].source_uid == slot) sh_unit_remove_buff_idx(b, e, bi);
        bi = sh_unit_find_buff(b, e, kh_fb2);
        if (bi >= 0 && b->buff_pool[e->buff_ids[bi]].source_uid == slot) sh_unit_remove_buff_idx(b, e, bi);
    }
    acfend_apply_feedback(b, u);
}

static bool kit_char_610_acfend(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_acfend_1", "skchr_acfend_2", "skchr_acfend_3", 3);
    ctx->st->i[0] = sel;

    ShKitBuffSpec t1 = {0};
    t1.def_pct = sh_kit_talent_bb(u, 0, "def", 0.15);
    t1.persist = true;
    if (t1.def_pct != 0.0) sh_kit_add_buff(b, u->slot, u->slot, "acfend:t1", &t1);

    sv_hook(ctx, SH_HOOK_TICK, acfend_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.hp_pct = sh_kit_bb(u, "max_hp", 0.50);
        sb.def_pct = sh_kit_bb(u, "def", 0.80);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 35.0), sv_init_sp(u, 20.0), sv_dur(u, 40.0), &sb, NULL, NULL, NULL, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.def_pct = sh_kit_bb(u, "def", 0.90);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 30.0), sv_init_sp(u, 15.0), sv_dur(u, 20.0), &sb,
            acfend_s2_start, acfend_s2_end, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.def_pct = sh_kit_bb(u, "def", 1.10);
        sb.block_cnt = sh_kit_bb(u, "block_cnt", 1.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 40.0), sv_init_sp(u, 20.0), sv_dur(u, 30.0), &sb,
            acfend_s3_start, NULL, acfend_s3_tick, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 6/65. Tulip (char_608_acpion) — standin-acpion.js
 * T1: +sp_recovery_per_sec until cnt (2) skill casts per deploy.
 * T2: +atk, +cost DP per kill. SOL-X: blocking -> +atk/+def.
 * S1: instant +cost DP + phys slash up to max_target.
 * S2: duration +aspd, defIgnorePct, gradual DP (trig_cnt * cost every interval).
 * S3: instant +cost DP, invuln+noBlock+disarm+stun/freeze immune, 8 timed slashes on x-1 grid ignoring def_penetrate.
 * ------------------------------------------------------------------------- */
static void acpion_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sh_kit_add_dp(b, u->slot, sh_kit_bb(u, "cost", 8.0));
    int32_t mt = (int32_t)floor(sh_kit_bb(u, "max_target", 2.0));
    if (mt < 1) mt = 1;
    int32_t foes[16];
    int32_t fn = sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, mt < 16 ? mt : 16, false, true, foes);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sh_kit_bb(u, "atk_scale", 2.2));
    o.is_skill = true;
    for (int32_t i = 0; i < fn; i++) sh_kit_deal_damage(b, u->slot, foes[i], &o);
}

static void acpion_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)b; (void)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_unit(u);
    int32_t trig = (int32_t)floor(sh_kit_bb(u, "trig_cnt", 7.0));
    double iv = sh_kit_bb(u, "interval", 1.4);
    double per = sh_kit_bb(u, "cost", 1.0);
    sh_kit_begin_dp_gen(rt, u->slot, iv, trig, per);
}

static void acpion_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    sh_kit_tick_dp_gen(sh_kit_runtime_for_battle(b), b, u->slot, dt);
}

static void acpion_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)ud;
    sh_kit_end_dp_gen(sh_kit_runtime_for_battle(b), b, u->slot, reason);
}

static void acpion_s3_slash_cb(ShBattle *b, uint32_t sched_id, int32_t fire_count, void *ud) {
    (void)sched_id; (void)fire_count;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!sh_kit_unit_up(u)) return;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st && st->i[3] != 0 && u->deploy_seq != st->i[3]) return;
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sh_kit_bb(u, "atk_scale", 1.0));
    o.def_ignore_pct = sh_kit_bb(u, "def_penetrate", 0.50);
    o.is_skill = true;
    sh_kit_deal_in_range(b, slot, SV_GRID_ACPION_S3, 13, &o, true, false, 0, NULL);
}

static void acpion_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) st->i[3] = u->deploy_seq;
    sh_kit_add_dp(b, u->slot, sh_kit_bb(u, "cost", 12.0));
    int32_t times = (int32_t)floor(sh_kit_bb(u, "times", 8.0));
    if (times < 1) times = 1;
    if (times > 16) times = 16;
    double last_at = 0.4 + (double)(times - 1) * (1.0 / 6.0);
    ShKitBuffSpec fr = {0};
    fr.flags = SH_FLAG_INVULNERABLE | SH_FLAG_NO_BLOCK | SH_FLAG_DISARM;
    sh_kit_add_timed_buff(b, u->slot, u->slot, "acpion:fragrance", last_at + 0.233, &fr);
    sv_release_blocked(b, u);
    if (b->hooks) {
        for (int32_t i = 0; i < times; i++) {
            sh_sched_after(b->hooks, b->time, 0.4 + (double)i * (1.0 / 6.0),
                           acpion_s3_slash_cb, (void *)(intptr_t)u->slot, u->slot, false);
        }
    }
}

static void acpion_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) st->i[1] = 0;
    double sp_rec = sh_kit_talent_bb(u, 0, "sp_recovery_per_sec", 0.6);
    if (sp_rec > 0.0) {
        ShKitBuffSpec sb = {0};
        sb.sp_recovery_flat = sp_rec;
        sh_kit_add_buff(b, slot, slot, "acpion:boundless", &sb);
    }
}

static void acpion_on_skill_start(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return;
    st->i[1]++;
    int32_t cnt = (int32_t)floor(sh_kit_talent_bb(u, 0, "cnt", 2.0));
    if (st->i[1] >= (cnt > 0 ? cnt : 2)) {
        sh_kit_remove_buff_tag(b, slot, "acpion:boundless");
    }
}

static void acpion_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return;
    /* T2 kill DP via native kill counter */
    if (u->stat_kills > st->i[2]) {
        int32_t dk = u->stat_kills - st->i[2];
        st->i[2] = u->stat_kills;
        double dp = sh_kit_talent_bb(u, 1, "cost", 1.0);
        if (dp > 0.0) sh_kit_add_dp(b, slot, dp * (double)dk);
    }
    /* SOL-X module */
    double ma = sh_kit_trait_bb(u, "atk", 0.0), md = sh_kit_trait_bb(u, "def", 0.0);
    if (ma != 0.0 || md != 0.0) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = ma;
        sb.def_pct = md;
        sh_kit_hold_buff(b, slot, slot, "acpion:sol", sh_kit_unit_up(u) && u->blocking_count > 0, &sb);
    }
}

static void acpion_before_status(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->target_slot != slot) return;
    if ((hc->status == SH_STATUS_STUN || hc->status == SH_STATUS_FREEZE) &&
        sh_kit_has_buff(b, slot, "acpion:fragrance")) {
        hc->cancel = true;
    }
}

static bool kit_char_608_acpion(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_acpion_1", "skchr_acpion_2", "skchr_acpion_3", 3);
    ctx->st->i[0] = sel;
    ctx->st->i[1] = 0;
    ctx->st->i[2] = u->stat_kills;

    /* T1 initial boundless SP recovery */
    double sp_rec = sh_kit_talent_bb(u, 0, "sp_recovery_per_sec", 0.6);
    if (sp_rec > 0.0) {
        ShKitBuffSpec b0 = {0};
        b0.sp_recovery_flat = sp_rec;
        sh_kit_add_buff(b, u->slot, u->slot, "acpion:boundless", &b0);
    }
    /* T2 ATK */
    ShKitBuffSpec t2 = {0};
    t2.atk_pct = sh_kit_talent_bb(u, 1, "atk", 0.12);
    t2.persist = true;
    if (t2.atk_pct != 0.0) sh_kit_add_buff(b, u->slot, u->slot, "acpion:tide", &t2);

    sv_hook(ctx, SH_HOOK_DEPLOY, acpion_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    sv_hook(ctx, SH_HOOK_SKILL_START, acpion_on_skill_start, (void *)(intptr_t)u->slot, 0, false);
    sv_hook(ctx, SH_HOOK_TICK, acpion_on_tick, (void *)(intptr_t)u->slot, 0, false);
    sv_hook(ctx, SH_HOOK_BEFORE_STATUS, acpion_before_status, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 22.0), sv_init_sp(u, 12.0), false, acpion_s1_start, NULL, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.aspd = sh_kit_bb(u, "attack_speed", 40.0);
        sb.def_ignore_pct = sh_kit_bb(u, "def_penetrate", 0.30);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 28.0), sv_init_sp(u, 14.0), sv_dur(u, 10.0), &sb,
            acpion_s2_start, acpion_s2_end, acpion_s2_tick, NULL);
    } else {
        ShSkillRuntime *sk = sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_CUSTOM_RANGE, SH_SP_TIME,
            sv_sp_cost(u, 32.0), sv_init_sp(u, 18.0), false, acpion_s3_start, NULL, NULL);
        if (sk) sk->manual = true;
        sv_set_trig_range(sk, SV_GRID_ACPION_S3, 13);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 7/65. Stormeye (char_611_acnipe) — standin-acnipe.js
 * T1: prob (25%, raised in S3) to scale attack hit by atk_scale (1.8-1.9).
 * T2: no attack for delay (2s) -> +sp_recovery_per_sec (0.2).
 * S1: +atk, +aspd, +defIgnoreFlat.
 * S2: toggle +atk, max_target targets.
 * S3: max_target (3) targets, times (2) hits, raised T1 prob, extra hit vs target HP >= 90%.
 * ------------------------------------------------------------------------- */
static void acnipe_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) {
        int32_t mt = (int32_t)floor(sh_kit_bb(u, "attack@max_target", 2.0));
        p->max_targets = mt > 1 ? mt : 2;
    }
}

static void acnipe_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_profile(b, u);
}

static void acnipe_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) {
        int32_t mt = (int32_t)floor(sh_kit_bb(u, "attack@max_target", 3.0));
        int32_t hits = (int32_t)floor(sh_kit_bb(u, "attack@times", 2.0));
        p->max_targets = mt > 1 ? mt : 3;
        p->multi_hit = hits > 1 ? hits : 2;
    }
}

static void acnipe_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_profile(b, u);
}

static void acnipe_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !sv_valid_slot(b, slot) || !sv_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || st->i[0] != 3 || st->i[1]) return;
    SvUnitAux *aux = sv_aux_get(b, u, false);
    if (!aux || aux->id_count <= 0) return;
    int32_t found = -1;
    for (int32_t i = 0; i < aux->id_count; i++) {
        if (aux->ids[i] == hc->target_slot) { found = i; break; }
    }
    if (found < 0) return;
    for (int32_t i = found; i + 1 < aux->id_count; i++) aux->ids[i] = aux->ids[i + 1];
    aux->id_count--;

    ShUnit *e = &b->units[hc->target_slot];
    if (!e->alive || !(e->hp > 0.0)) return;
    double ex_sc = sh_kit_bb(u, "attack@atk_scale_extra", 1.0);
    st->i[1] = 1; /* guard: T1 does not roll on S3 extra hit */
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, ex_sc);
    o.is_skill = true;
    sh_kit_deal_damage(b, u->slot, hc->target_slot, &o);
    st->i[1] = 0;
}

static void acnipe_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !sv_valid_slot(b, hc->target_slot)) return;
    if (b->units[hc->target_slot].side != SH_SIDE_ENEMY || hc->dmg_type == SH_DMG_ELEMENTAL) return;
    ShUnit *u = &b->units[slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShOpKitState *st = sh_kit_state(rt, slot);
    if (st && st->i[1]) return; /* S3 extra hit: neither T1 nor re-trigger */

    /* S3: check target HP ratio BEFORE the first hit of each attack */
    if (st && st->i[0] == 3 && sh_kit_skill_active(rt, slot)) {
        SvUnitAux *aux = sv_aux_get(b, u, true);
        if (aux) {
            if (aux->ai[0] != u->stat_attacks) {
                aux->ai[0] = u->stat_attacks;
                aux->id_count = 0;
                aux->queue_count = 0;
            }
            bool seen = false;
            for (int32_t i = 0; i < aux->queue_count; i++) {
                if (aux->queue[i].target_id == hc->target_slot) { seen = true; break; }
            }
            if (!seen && aux->queue_count < SV_QUEUE_CAP) {
                aux->queue[aux->queue_count++].target_id = hc->target_slot;
                double ratio = sh_kit_bb(u, "attack@hp_ratio", 0.90);
                if (sv_hp_ratio(b, &b->units[hc->target_slot]) >= ratio - 1e-9 && aux->id_count < 8) {
                    aux->ids[aux->id_count++] = hc->target_slot;
                }
            }
        }
    }

    /* MAR-X module: +atk_scale vs flying enemies */
    double fly_sc = sh_kit_trait_bb(u, "atk_scale", 0.0);
    if (fly_sc > 1.0 && sh_unit_is_flying_fast(b, &b->units[hc->target_slot])) {
        hc->amount *= fly_sc;
    }

    double sc = sh_kit_talent_bb(u, 0, "atk_scale", 1.80);
    double base_p = sh_kit_talent_bb(u, 0, "prob", 0.25);
    double p = (st && st->i[0] == 3 && sh_kit_skill_active(rt, slot)) ? sh_kit_bb(u, "talent@prob", 0.50) : base_p;
    if (sc > 1.0 && p > 0.0 && sh_rng_chance(&b->rng, p)) {
        hc->amount *= sc;
    }
}

static void acnipe_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    double delay = sh_kit_talent_bb(u, 1, "delay", 2.0);
    double sp_per = sh_kit_talent_bb(u, 1, "sp_recovery_per_sec", 0.2);
    double last = u->last_attack_at > u->deployed_at ? u->last_attack_at : u->deployed_at;
    bool idle = sh_kit_unit_up(u) && (b->time - last >= delay - 1e-9);
    ShKitBuffSpec bs = {0};
    bs.sp_recovery_flat = sp_per;
    sh_kit_hold_buff(b, slot, slot, "acnipe:t2", idle && sp_per > 0.0, &bs);
}

static bool kit_char_611_acnipe(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_acnipe_1", "skchr_acnipe_2", "skchr_acnipe_3", 3);
    ctx->st->i[0] = sel;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) { p->can_hit_fly = true; p->priority = SH_PRIO_FLY; }

    sv_hook(ctx, SH_HOOK_HIT, acnipe_on_hit, (void *)(intptr_t)u->slot, 0, false);
    sv_hook(ctx, SH_HOOK_TICK, acnipe_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.60);
        sb.aspd = sh_kit_bb(u, "attack_speed", 30.0);
        sb.def_ignore_flat = sh_kit_bb(u, "def_penetrate_fixed", 150.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 25.0), sv_init_sp(u, 10.0), sv_dur(u, 20.0), &sb, NULL, NULL, NULL, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.35);
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 40.0), sv_init_sp(u, 20.0), 0.0, &sb,
            acnipe_s2_start, acnipe_s2_end, NULL, NULL);
    } else {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 45.0), sv_init_sp(u, 25.0), sv_dur(u, 25.0), NULL,
            acnipe_s3_start, acnipe_s3_end, NULL, NULL);
        sv_hook(ctx, SH_HOOK_DAMAGED, acnipe_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 8/65. Pith (char_612_accast) — standin-accast.js
 * Trait: splash radius 1.1. T1: +resIgnoreFlat (12). T2: self+4 adj Caster ops +atk.
 * S1: +aspd, splash 1.5. S2: +aspd, global Caster ops +atk aura.
 * S3: onStart AoE arts in range (atk_scale_aoe), +aspd, max_target (2), splash 1.2.
 * ------------------------------------------------------------------------- */
static bool accast_t2_filter(const ShBattle *b, const ShUnit *src, const ShUnit *target, void *ud) {
    (void)ud;
    return target && sv_is_caster(b, target) && (target == src || sv_adj4(target, src));
}

static bool accast_s2_filter(const ShBattle *b, const ShUnit *src, const ShUnit *target, void *ud) {
    (void)src; (void)ud;
    return target && sv_is_caster(b, target);
}

static void accast_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) p->splash_radius = sh_kit_bb(u, "attack@projectile_range", 1.5);
}

static void accast_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_profile(b, u);
}

static void accast_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) {
        int32_t mt = (int32_t)floor(sh_kit_bb(u, "attack@max_target", 2.0));
        p->max_targets = mt > 1 ? mt : 2;
        p->splash_radius = sh_kit_bb(u, "attack@projectile_range", 1.2);
    }
    double scale = sh_kit_bb(u, "atk_scale_aoe", 2.5);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, scale);
    o.is_skill = true;
    sh_kit_deal_in_range(b, u->slot, NULL, 0, &o, true, false, 0, NULL);
}

static void accast_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_profile(b, u);
}

static bool kit_char_612_accast(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_accast_1", "skchr_accast_2", "skchr_accast_3", 3);
    ctx->st->i[0] = sel;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) {
        p->dmg_type = SH_DMG_ARTS;
        p->splash_radius = sh_kit_trait_bb(u, "attack@projectile_range", 1.1);
    }

    /* Module SPC-X: expanded 10-tile range (3x3 + [0,3]) on elite / module 002 */
    if (ctx->golden || (ctx->module_id && strstr(ctx->module_id, "002") != NULL)) {
        if (u->ally_idx >= 0 && b->ally_ranges) {
            ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
            ar->rel_range_count = 10;
            for (int32_t i = 0; i < 20; i++) ar->rel_range_rc[i] = (int8_t)SV_GRID_ACCAST_SPCX[i];
            sh_unit_refresh_range(b, u);
        }
    }

    /* T1: flat RES ignore */
    ShKitBuffSpec t1 = {0};
    t1.res_ignore_flat = sh_kit_talent_bb(u, 0, "magic_resist_penetrate_fixed", 12.0);
    t1.persist = true;
    if (t1.res_ignore_flat > 0.0) sh_kit_add_buff(b, u->slot, u->slot, "talent:accast:res", &t1);

    /* T2: Caster aura on self + 4 adj */
    double t2_atk = sh_kit_talent_bb(u, 1, "atk", 0.15);
    if (t2_atk > 0.0) {
        ShKitAuraCfg ac = {0};
        ac.key = "talent:accast";
        ac.target_side = SH_SIDE_ALLY;
        ac.area = SH_AURA_AREA_GLOBAL;
        ac.include_self = true;
        ac.ops_only = true;
        ac.strongest_only = true;
        ac.spec.atk_pct = t2_atk;
        ac.spec.value = t2_atk;
        ac.filter_fn = accast_t2_filter;
        sh_kit_register_aura(ctx->rt, u->slot, &ac);
    }

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.aspd = sh_kit_bb(u, "attack_speed", 35.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 30.0), sv_init_sp(u, 15.0), sv_dur(u, 25.0), &sb,
            accast_s1_start, accast_s1_end, NULL, NULL);
    } else if (sel == 2) {
        ShKitAuraCfg ac = {0};
        ac.key = "accast:s2";
        ac.target_side = SH_SIDE_ALLY;
        ac.area = SH_AURA_AREA_GLOBAL;
        ac.include_self = true;
        ac.ops_only = true;
        ac.only_while_skill = true;
        ac.strongest_only = true;
        ac.spec.atk_pct = sh_kit_bb(u, "atk", 0.40);
        ac.spec.value = ac.spec.atk_pct;
        ac.filter_fn = accast_s2_filter;
        if (ac.spec.atk_pct > 0.0) sh_kit_register_aura(ctx->rt, u->slot, &ac);

        ShKitBuffSpec sb = {0};
        sb.aspd = sh_kit_bb(u, "attack_speed", 30.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 40.0), sv_init_sp(u, 20.0), sv_dur(u, 35.0), &sb, NULL, NULL, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.aspd = sh_kit_bb(u, "attack_speed", 35.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 45.0), sv_init_sp(u, 25.0), sv_dur(u, 35.0), &sb,
            accast_s3_start, accast_s3_end, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 9/65. Raidian (char_614_acsupo) — standin-acsupo.js
 * T1: self +aspd, 4-adj allies +aspd (x talent_scale during S3).
 * T2: enemies in range phys/arts hit-rate cut (10%).
 * DEC-X module: enemy in range -> +sp_recovery_per_sec (0.2).
 * S1: +atk, 2 targets. S2: -bat, 3 targets, sluggish on hit.
 * S3: range y-4, +atk, T1*scale, fragile + weaken aura on enemies in range.
 * ------------------------------------------------------------------------- */
static bool acsupo_t1_mods(const ShBattle *b, const ShUnit *src, const ShUnit *target,
                           ShKitBuffSpec *out, void *ud) {
    (void)ud;
    if (!target || target == src || target->kind != SH_KIND_OP || !sv_adj4(target, src)) return false;
    double ally_v = sh_kit_talent_bb(src, 0, "acsupo_t_1[ally].attack_speed", 10.0);
    if (ally_v == 0.0) return false;
    const ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    const ShOpKitState *st = sh_kit_state_unit(src);
    double scale = (st && st->i[0] == 3 && sh_kit_skill_active(rt, src->slot)) ? sh_kit_bb(src, "talent_scale", 2.0) : 1.0;
    out->aspd = ally_v * scale;
    out->value = out->aspd;
    return true;
}

static void acsupo_lure_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)ud;
    if (!b || !hc || hc->cancel || !sv_valid_slot(b, hc->source_slot)) return;
    ShUnit *e = &b->units[hc->source_slot];
    if (e->side != SH_SIDE_ENEMY || (hc->dmg_type != SH_DMG_PHYS && hc->dmg_type != SH_DMG_ARTS)) return;
    SvLureRoll *lr = &g_sv_lure_rolls[hc->source_slot];
    bool miss = false;
    if (lr->battle == b && lr->unit_id == e->id && lr->stat_attacks == e->stat_attacks &&
        b->tick_count >= lr->last_tick) {
        miss = lr->miss;
    } else {
        double best_cut = 0.0;
        int32_t bkeys[8];
        int32_t bn = sh_body_keys(e, bkeys, 8);
        for (int32_t i = 0; i < SV_LURE_CAP; i++) {
            SvLureSource *ls = &g_sv_lures[i];
            if (!ls->active || ls->battle != b) continue;
            if (b->tick_count < ls->last_tick) { ls->active = false; continue; }
            ls->last_tick = b->tick_count;
            if (!sv_valid_slot(b, ls->unit_slot) || b->units[ls->unit_slot].id != ls->unit_id) continue;
            ShUnit *u = &b->units[ls->unit_slot];
            if (!sh_kit_unit_up(u) || u->ally_idx < 0 || !b->ally_ranges) continue;
            double v = fabs(hc->dmg_type == SH_DMG_ARTS ? ls->arts_cut : ls->phys_cut);
            if (v <= best_cut) continue;
            if (!sh_kit_can_target_enemy(b, u, e, true, false, false)) continue;
            bool in_rng = false;
            const uint64_t *bits = b->ally_ranges[u->ally_idx].range_key_bits;
            for (int32_t j = 0; j < bn; j++) {
                int32_t k = bkeys[j];
                if (k >= 0 && k < (SH_ROWS * SH_COLS) && (bits[k >> 6] & (UINT64_C(1) << (k & 63)))) {
                    in_rng = true;
                    break;
                }
            }
            if (in_rng) best_cut = v;
        }
        miss = (best_cut > 0.0 && sh_rng_chance(&b->rng, best_cut > 1.0 ? 1.0 : best_cut));
        lr->battle = b;
        lr->unit_id = e->id;
        lr->stat_attacks = e->stat_attacks;
        lr->last_tick = b->tick_count;
        lr->miss = miss;
    }
    if (miss) {
        hc->cancel = true;
        hc->stop_propagation = true;
    }
}

static void acsupo_s3_pulse(ShBattle *b, ShUnit *u) {
    if (!b || !u || !sh_kit_unit_up(u)) return;
    double fragile = sh_kit_bb(u, "damage_scale", 1.30) - 1.0;
    double atk_mul = sh_kit_bb(u, "atk", 0.80);
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
    for (int32_t i = 0; i < fn; i++) {
        if (fragile > 0.0) sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_FRAGILE, 0.4, fragile);
        if (atk_mul > 0.0 && atk_mul < 1.0 && b->units[foes[i]].alive) {
            sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_WEAKEN, 0.4, 1.0 - atk_mul);
        }
    }
}

static void acsupo_s12_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    ShOpKitState *st = sh_kit_state_unit(u);
    if (p && st) {
        int32_t def_mt = (st->i[0] == 2) ? 3 : 2;
        int32_t mt = (int32_t)floor(sh_kit_bb(u, "attack@max_target", (double)def_mt));
        p->max_targets = mt > 1 ? mt : def_mt;
    }
}

static void acsupo_s12_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_profile(b, u);
}

static void acsupo_s2_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    double dur = sh_kit_bb(u, "attack@sluggish", 1.1);
    if (!(dur > 0.0)) return;
    int32_t foes[8];
    int32_t fn = sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 3, true, false, foes);
    for (int32_t i = 0; i < fn; i++) sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_SLUGGISH, dur, 0.0);
}

static void acsupo_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) st->f[0] = 0.0;
    sv_apply_range(b, u, SV_GRID_ACSUPO_S3, 19);
    acsupo_s3_pulse(b, u);
}

static void acsupo_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return;
    st->f[0] += dt;
    if (st->f[0] + 1e-9 >= 0.25) {
        st->f[0] -= 0.25;
        acsupo_s3_pulse(b, u);
    }
}

static void acsupo_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_range(b, u);
}

static void acsupo_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    double sp_per = sh_kit_talent_bb(u, 2, "sp_recovery_per_sec",
                                     sh_kit_module_bb(u, "sp_recovery_per_sec", 0.0));
    if (sp_per > 0.0) {
        int32_t foes[4];
        bool has_e = sh_kit_unit_up(u) &&
                     sh_kit_enemies_in_range(b, slot, NULL, 0, true, false, false, foes, 4) > 0;
        ShKitBuffSpec bs = {0};
        bs.sp_recovery_flat = sp_per;
        sh_kit_hold_buff(b, slot, slot, "acsupo:decx", has_e, &bs);
    }
}

static bool kit_char_614_acsupo(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_acsupo_1", "skchr_acsupo_2", "skchr_acsupo_3", 3);
    ctx->st->i[0] = sel;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) p->dmg_type = SH_DMG_ARTS;

    double self_aspd = sh_kit_talent_bb(u, 0, "attack_speed", 15.0);
    if (self_aspd != 0.0) {
        ShKitBuffSpec t1 = {0};
        t1.aspd = self_aspd;
        t1.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "talent:acsupo", &t1);
    }

    /* T1 ally aura */
    ShKitAuraCfg ac = {0};
    ac.key = "acsupo:t1";
    ac.target_side = SH_SIDE_ALLY;
    ac.area = SH_AURA_AREA_GLOBAL;
    ac.include_self = false;
    ac.ops_only = true;
    ac.strongest_only = true;
    ac.mods_fn = acsupo_t1_mods;
    sh_kit_register_aura(ctx->rt, u->slot, &ac);

    /* T2 lure */
    sv_prune_battle_tables(b);
    double phys_cut = sh_kit_talent_bb(u, 1, "damage_hitrate_physical", -0.10);
    double arts_cut = sh_kit_talent_bb(u, 1, "damage_hitrate_magical", -0.10);
    if (phys_cut != 0.0 || arts_cut != 0.0) {
        int32_t lidx = -1;
        for (int32_t i = 0; i < SV_LURE_CAP; i++) {
            if (!g_sv_lures[i].active || g_sv_lures[i].battle != b ||
                (g_sv_lures[i].battle == b && g_sv_lures[i].unit_slot == u->slot)) {
                lidx = i;
                break;
            }
        }
        if (lidx >= 0) {
            g_sv_lures[lidx].active = true;
            g_sv_lures[lidx].battle = b;
            g_sv_lures[lidx].unit_slot = u->slot;
            g_sv_lures[lidx].unit_id = u->id;
            g_sv_lures[lidx].last_tick = b->tick_count;
            g_sv_lures[lidx].phys_cut = phys_cut;
            g_sv_lures[lidx].arts_cut = arts_cut;
        }
        if (sh_kit_once(ctx->rt, "acsupo:lure")) {
            sv_hook(ctx, SH_HOOK_HIT, acsupo_lure_hit, NULL, 300, false);
        }
    }

    sv_hook(ctx, SH_HOOK_TICK, acsupo_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.50);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 28.0), sv_init_sp(u, 12.0), sv_dur(u, 24.0), &sb,
            acsupo_s12_start, acsupo_s12_end, NULL, NULL);
    } else if (sel == 2) {
        const ShUnitBase *ub = sh_unit_base_ro(b, u);
        ShKitBuffSpec sb = {0};
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", -0.2), ub ? ub->bat : 1.9, false);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 32.0), sv_init_sp(u, 15.0), sv_dur(u, 17.0), &sb,
            acsupo_s12_start, acsupo_s12_end, NULL, NULL);
        if (sk) sk->on_attack = acsupo_s2_atk;
    } else {
        double scale = sh_kit_bb(u, "talent_scale", 2.0);
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "acsupo_s_3.atk", 0.60);
        sb.aspd = self_aspd * (scale - 1.0);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            sv_sp_cost(u, 45.0), sv_init_sp(u, 25.0), sv_dur(u, 35.0), &sb,
            acsupo_s3_start, acsupo_s3_end, acsupo_s3_tick, NULL);
        sv_set_trig_range(sk, SV_GRID_ACSUPO_S3, 19);
    }
    return true;
}

/* =========================================================================
 * PART 2: ALL 56 VERSION / 4-5 STAR OPERATORS (ver-*.js)
 * ========================================================================= */

/* -------------------------------------------------------------------------
 * 10/65. Courier (char_198_blackd) — ver-blackd.js
 * T0: blocking >= cnt (2) -> +def. Module trait: blocking > 0 -> +atk, +def.
 * S1: instant SP_FULL +cost DP.
 * S2: duration +def, instant DP + gradual DP (beginDp/tickDp/endDp).
 * ------------------------------------------------------------------------- */
static void blackd_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sh_kit_add_dp(b, u->slot, sh_kit_bb(u, "cost", 9.0));
}

static void blackd_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sh_kit_add_dp(b, u->slot, sh_kit_bb(u, "blackd_s_2[once].cost", 6.0));
    double iv = sh_kit_bb(u, "blackd_s_2[period].interval", 1.0);
    int32_t cnt = (int32_t)floor(sh_kit_bb(u, "blackd_s_2[period].trig_cnt", 5.0));
    double per = sh_kit_bb(u, "blackd_s_2[period].cost", 1.0);
    sh_kit_begin_dp_gen(sh_kit_runtime_for_battle(b), u->slot, iv, cnt, per);
}

static void blackd_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    sh_kit_tick_dp_gen(sh_kit_runtime_for_battle(b), b, u->slot, dt);
}

static void blackd_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)ud;
    sh_kit_end_dp_gen(sh_kit_runtime_for_battle(b), b, u->slot, reason);
}

static void blackd_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    bool up = sh_kit_unit_up(u);
    double ta = sh_kit_trait_bb(u, "atk", 0.0), td = sh_kit_trait_bb(u, "def", 0.0);
    if (ta != 0.0 || td != 0.0) {
        ShKitBuffSpec bs = {0};
        bs.atk_pct = ta;
        bs.def_pct = td;
        sh_kit_hold_buff(b, slot, slot, "blackd:block", up && u->blocking_count > 0, &bs);
    }
    double pdef = sh_kit_talent_bb(u, 0, "def", 0.16);
    int32_t pcnt = (int32_t)floor(sh_kit_talent_bb(u, 0, "cnt", 2.0));
    if (pdef != 0.0) {
        ShKitBuffSpec ps = {0};
        ps.def_pct = pdef;
        sh_kit_hold_buff(b, slot, slot, "blackd:patrol", up && u->blocking_count >= pcnt, &ps);
    }
}

static bool kit_char_198_blackd(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    int32_t sel = sv_sel_skill(ctx, "skcom_charge_cost[2]", "skchr_blackd_2", NULL, 2);
    ctx->st->i[0] = sel;
    sv_hook(ctx, SH_HOOK_TICK, blackd_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            sv_sp_cost(u, 35.0), sv_init_sp(u, 15.0), false, blackd_s1_start, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.def_pct = sh_kit_bb(u, "blackd_s_2[period].def", 0.60);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            sv_sp_cost(u, 32.0), sv_init_sp(u, 16.0), sv_dur(u, 10.0), &sb,
            blackd_s2_start, blackd_s2_end, blackd_s2_tick, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 11/65. May (char_133_mm) — ver-mm.js
 * T0: +atk, +aspd.
 * S1: instant next-attack atk_scale + sluggish.
 * S2: duration +atk, -bat, onHit prob stun else sluggish.
 * ------------------------------------------------------------------------- */
static void mm_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_FLYING_FIRST, 1, true, false, &tgt) <= 0) return;
    double extra_scale = sh_kit_bb(u, "atk_scale", 1.80) - 1.0;
    if (extra_scale > 0.0) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, extra_scale);
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, tgt, &o);
    }
    double sl = sh_kit_bb(u, "sluggish", 2.0);
    if (sl > 0.0 && b->units[tgt].alive) sh_kit_apply_status(b, tgt, u->slot, SH_STATUS_SLUGGISH, sl, 0.0);
}

static void mm_s2_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_FLYING_FIRST, 1, true, false, &tgt) <= 0) return;
    if (!b->units[tgt].alive) return;
    double p = sh_kit_bb(u, "attack@prob", 0.30);
    double stun = sh_kit_bb(u, "attack@stun", 1.5);
    double sl = sh_kit_bb(u, "attack@sluggish", 1.5);
    if (p > 0.0 && stun > 0.0 && sh_rng_chance(&b->rng, p)) {
        sh_kit_apply_status(b, tgt, u->slot, SH_STATUS_STUN, stun, 0.0);
    } else if (sl > 0.0) {
        sh_kit_apply_status(b, tgt, u->slot, SH_STATUS_SLUGGISH, sl, 0.0);
    }
}

static bool kit_char_133_mm(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_mm_1", "skchr_mm_2", NULL, 2);
    ctx->st->i[0] = sel;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) { p->can_hit_fly = true; p->priority = SH_PRIO_FLY; }

    ShKitBuffSpec t0 = {0};
    t0.atk_pct = sh_kit_talent_bb(u, 0, "atk", 0.08);
    t0.aspd = sh_kit_talent_bb(u, 0, "attack_speed", 8.0);
    t0.persist = true;
    if (t0.atk_pct != 0.0 || t0.aspd != 0.0) sh_kit_add_buff(b, u->slot, u->slot, "mm:agent", &t0);

    if (sel == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            sv_sp_cost(u, 4.0), sv_init_sp(u, 0.0), true, NULL, mm_s1_atk, NULL);
    } else {
        const ShUnitBase *ub = sh_unit_base_ro(b, u);
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.50);
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", -0.2), ub ? ub->bat : 1.0, false);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 30.0), sv_init_sp(u, 15.0), sv_dur(u, 25.0), &sb, NULL, NULL, NULL, NULL);
        if (sk) sk->on_attack = mm_s2_atk;
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 12/65. Gitano (char_109_fmout) — ver-fmout.js
 * T0: on deploy pick 1 of 3 buffs (aspd / atk / max_hp).
 * S1: +aspd. S2: +atk, wide range allInRange, disarm for `time` on duration end.
 * ------------------------------------------------------------------------- */
static void fmout_roll_omen(ShBattle *b, ShUnit *u) {
    if (!b || !u) return;
    sh_kit_remove_buff_tag(b, u->slot, "fmout:omen");
    double aspd = sh_kit_talent_bb(u, 0, "attack_speed", 15.0);
    double atk = sh_kit_talent_bb(u, 0, "atk", 0.15);
    double hp = sh_kit_talent_bb(u, 0, "max_hp", 0.25);
    int32_t picks[3];
    int32_t n = 0;
    if (aspd != 0.0) picks[n++] = 0;
    if (atk != 0.0) picks[n++] = 1;
    if (hp != 0.0) picks[n++] = 2;
    if (n <= 0) return;
    int32_t choice = picks[sh_rng_int(&b->rng, n)];
    ShKitBuffSpec ob = {0};
    ob.persist = true;
    if (choice == 0) ob.aspd = aspd;
    else if (choice == 1) ob.atk_pct = atk;
    else ob.hp_pct = hp;
    sh_kit_add_buff(b, u->slot, u->slot, "fmout:omen", &ob);
}

static void fmout_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !sv_valid_slot(b, slot)) return;
    fmout_roll_omen(b, &b->units[slot]);
}

static void fmout_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    sv_apply_range(b, u, SV_GRID_CASTER_WIDE, 13);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) p->all_in_range = true;
}

static void fmout_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)ud;
    sv_restore_range(b, u);
    sv_restore_profile(b, u);
    if (reason == SH_SK_END_DURATION) {
        double t = sh_kit_bb(u, "time", 15.0);
        if (t > 0.0) {
            ShKitBuffSpec st = {0};
            st.flags = SH_FLAG_DISARM;
            sh_kit_add_timed_buff(b, u->slot, u->slot, "fmout:stop", t, &st);
        }
    }
}

static bool kit_char_109_fmout(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skcom_magic_rage[2]", "skchr_fmout_2", NULL, 2);
    ctx->st->i[0] = sel;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) { p->dmg_type = SH_DMG_ARTS; if (!(p->splash_radius > 0.0)) p->splash_radius = 1.1; }

    sv_hook(ctx, SH_HOOK_DEPLOY, fmout_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    if (sh_kit_unit_up(u)) fmout_roll_omen(b, u);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.aspd = sh_kit_bb(u, "attack_speed", 60.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 35.0), sv_init_sp(u, 15.0), sv_dur(u, 25.0), &sb, NULL, NULL, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.00);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 70.0), sv_init_sp(u, 45.0), sv_dur(u, 30.0), &sb,
            fmout_s2_start, fmout_s2_end, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 13/65. Manticore (char_215_mantic) — ver-mantic.js
 * T0: stealth after `delay` (5s) without attacking; attack from stealth deals *(1+atk).
 * Module: range slow aura.
 * S1: passive, attacks apply slow. S2: +atk, +bat, attacks stun.
 * ------------------------------------------------------------------------- */
static void mantic_hide(ShBattle *b, int32_t slot) {
    if (!sh_kit_has_buff(b, slot, "mantic:hide")) {
        ShKitBuffSpec hb = {0};
        hb.flags = SH_FLAG_STEALTH;
        sh_kit_add_buff(b, slot, slot, "mantic:hide", &hb);
    }
}

static void mantic_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !sv_valid_slot(b, slot)) return;
    ShOpKitState *st = sh_kit_state(sh_kit_runtime_for_battle(b), slot);
    if (st) { st->f[0] = -1.0; st->i[1] = 0; }
    mantic_hide(b, slot);
}

static void mantic_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShOpKitState *st = sh_kit_state(rt, slot);
    if (!st || !sh_kit_unit_up(u)) return;

    if (u->stat_attacks > st->i[2]) {
        st->i[2] = u->stat_attacks;
        bool was_hidden = sh_kit_has_buff(b, slot, "mantic:hide");
        if (was_hidden) {
            sh_kit_remove_buff_tag(b, slot, "mantic:hide");
            double bonus = sh_kit_talent_bb(u, 0, "atk", 0.50);
            if (bonus > 0.0) {
                int32_t foes[SH_MAX_ENEMIES];
                int32_t fn = sh_kit_enemies_in_range(b, slot, NULL, 0, false, true, false, foes, SH_MAX_ENEMIES);
                ShKitDmgOpts o;
                sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, bonus);
                o.is_talent = true;
                for (int32_t i = 0; i < fn; i++) sh_kit_deal_damage(b, slot, foes[i], &o);
            }
        }
        st->f[0] = b->time;
        /* S1 passive slow / S2 stun on attack */
        int32_t foes[SH_MAX_ENEMIES];
        int32_t fn = sh_kit_enemies_in_range(b, slot, NULL, 0, false, true, false, foes, SH_MAX_ENEMIES);
        if (st->i[0] == 1) {
            double slow = fabs(sh_kit_bb(u, "move_speed", -0.50));
            double dur = sh_kit_bb(u, "duration", 5.0);
            if (slow > 0.0 && dur > 0.0) {
                for (int32_t i = 0; i < fn; i++) sh_kit_apply_status(b, foes[i], slot, SH_STATUS_SLOW, dur, slow);
            }
        } else if (st->i[0] == 2 && sh_kit_skill_active(rt, slot)) {
            double stun = sh_kit_bb(u, "attack@stun", 1.0);
            if (stun > 0.0) {
                for (int32_t i = 0; i < fn; i++) sh_kit_apply_status(b, foes[i], slot, SH_STATUS_STUN, stun, 0.0);
            }
        }
    }

    double delay = sh_kit_talent_bb(u, 0, "delay", 5.0);
    if (!sh_kit_has_buff(b, slot, "mantic:hide") && st->f[0] >= 0.0 && (b->time - st->f[0] + 1e-9 >= delay)) {
        mantic_hide(b, slot);
    }
}

static bool kit_char_215_mantic(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_mantic_1", "skchr_mantic_2", NULL, 2);
    ctx->st->i[0] = sel;
    ctx->st->i[2] = u->stat_attacks;
    ctx->st->f[0] = -1.0;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) { p->all_in_range = true; p->ground_only = true; p->can_hit_fly = false; }

    double ms = fabs(sh_kit_module_bb(u, "move_speed", 0.0));
    if (ms > 0.0) {
        ShTraitModSpec tm = { .kind = SH_TRAIT_MOD_RANGE_SLOW, .value = ms };
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }

    sv_hook(ctx, SH_HOOK_DEPLOY, mantic_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    sv_hook(ctx, SH_HOOK_TICK, mantic_on_tick, (void *)(intptr_t)u->slot, 0, false);
    if (sh_kit_unit_up(u)) mantic_hide(b, u->slot);

    if (sel == 1) {
        sh_kit_setup_skill_passive(ctx->rt, u->slot, NULL, NULL, NULL, NULL);
    } else {
        const ShUnitBase *ub = sh_unit_base_ro(b, u);
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.90);
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", 0.8), ub ? ub->bat : 3.5, false);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 25.0), sv_init_sp(u, 10.0), sv_dur(u, 20.0), &sb, NULL, NULL, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 14/65. Savage (char_230_savage) — ver-savage.js
 * T0: >= cnt (2) high ground neighbors -> +atk, +def.
 * Trait: vs blocked by self -> * atk_scale.
 * S1: instant next-attack atk_scale. S2: instant AoE phys up to max_target (4).
 * ------------------------------------------------------------------------- */
static void savage_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    double ex = sh_kit_bb(u, "atk_scale", 2.30) - 1.0;
    if (!(ex > 0.0)) return;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, &tgt) > 0) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, ex);
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, tgt, &o);
    }
}

static void savage_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    int32_t n = (int32_t)floor(sh_kit_bb(u, "max_target", 4.0));
    double sc = sh_kit_bb(u, "atk_scale", 3.60);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
    o.is_skill = true;
    sh_kit_deal_in_range(b, u->slot, NULL, 0, &o, false, true, n > 0 ? n : 4, NULL);
}

static void savage_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !sv_valid_slot(b, hc->target_slot)) return;
    double sc = sh_kit_trait_bb(&b->units[slot], "atk_scale", 1.0);
    if (sc != 1.0 && sc > 0.0 && b->units[hc->target_slot].blocked_by == slot) {
        hc->amount *= sc;
    }
}

static void savage_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    double atk = sh_kit_talent_bb(u, 0, "atk", 0.12);
    double defv = sh_kit_talent_bb(u, 0, "def", 0.12);
    int32_t cnt = (int32_t)floor(sh_kit_talent_bb(u, 0, "cnt", 2.0));
    if (atk != 0.0 || defv != 0.0) {
        ShKitBuffSpec bs = {0};
        bs.atk_pct = atk;
        bs.def_pct = defv;
        sh_kit_hold_buff(b, slot, slot, "savage:valley",
                         sh_kit_unit_up(u) && sh_kit_highland_near(b, u) >= cnt, &bs);
    }
}

static bool kit_char_230_savage(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    int32_t sel = sv_sel_skill(ctx, "skchr_savage_1", "skchr_savage_2", NULL, 2);
    ctx->st->i[0] = sel;

    sv_hook(ctx, SH_HOOK_HIT, savage_on_hit, (void *)(intptr_t)u->slot, 0, false);
    sv_hook(ctx, SH_HOOK_TICK, savage_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            sv_sp_cost(u, 4.0), sv_init_sp(u, 0.0), true, NULL, savage_s1_atk, NULL);
    } else {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            sv_sp_cost(u, 6.0), sv_init_sp(u, 0.0), false, savage_s2_start, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 15/65. Pudding (char_4004_pudd) — ver-pudd.js
 * T0: +atk. S1: +aspd. S2: +atk, enhanced chain jumps on attack.
 * ------------------------------------------------------------------------- */
static void pudd_s2_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, &tgt) <= 0) return;
    int32_t max_t = (int32_t)floor(sh_kit_bb(u, "attack@max_target", 4.0));
    double bmul = sh_kit_trait_bb(u, "attack@chain.atk_scale", 0.85);
    double sl = sh_kit_trait_bb(u, "attack@sluggish", 0.5);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 1.0);
    o.is_skill = true;
    sh_kit_deal_chain(b, u->slot, tgt, &o, max_t > 1 ? max_t : 4, bmul, SH_CHAIN_RADIUS, sl, true, NULL, NULL);
}

static bool kit_char_4004_pudd(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skcom_magic_rage[2]", "skchr_pudd_2", NULL, 2);
    ctx->st->i[0] = sel;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) p->dmg_type = SH_DMG_ARTS;

    ShKitBuffSpec t0 = {0};
    t0.atk_pct = sh_kit_talent_bb(u, 0, "atk", 0.08);
    t0.persist = true;
    if (t0.atk_pct != 0.0) sh_kit_add_buff(b, u->slot, u->slot, "pudd:wave", &t0);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.aspd = sh_kit_bb(u, "attack_speed", 60.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 35.0), sv_init_sp(u, 15.0), sv_dur(u, 25.0), &sb, NULL, NULL, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.45);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 32.0), sv_init_sp(u, 15.0), sv_dur(u, 25.0), &sb, NULL, NULL, NULL, NULL);
        if (sk) sk->on_attack = pudd_s2_atk;
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 16/65. Wanqing (char_4119_wanqin) — ver-wanqin.js
 * T0: ring1 allies +max_hp (+extra if same dir). Module trait: front ally +block while skill active.
 * S1: disarm, gradual DP. S2: disarm, gradual DP, same-dir allies +aspd, 1/s AoE heal.
 * ------------------------------------------------------------------------- */
static void wanqin_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    double iv = sh_kit_bb(u, "interval", 0.5);
    double val = sh_kit_bb(u, "value", 14.0);
    double per = sh_kit_bb(u, "cost", 1.0);
    if (per < 1.0) per = 1.0;
    sh_kit_begin_dp_gen(sh_kit_runtime_for_battle(b), u->slot, iv, (int32_t)floor(val / per), per);
}

static void wanqin_s1_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    sh_kit_tick_dp_gen(sh_kit_runtime_for_battle(b), b, u->slot, dt);
}

static void wanqin_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)ud;
    sh_kit_end_dp_gen(sh_kit_runtime_for_battle(b), b, u->slot, reason);
}

static void wanqin_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) st->f[0] = 0.0;
    double iv = sh_kit_bb(u, "wanqin_s_2[cost].interval", 0.5);
    double val = sh_kit_bb(u, "value", 18.0);
    double per = sh_kit_bb(u, "wanqin_s_2[cost].cost", 1.0);
    if (per < 1.0) per = 1.0;
    sh_kit_begin_dp_gen(sh_kit_runtime_for_battle(b), u->slot, iv, (int32_t)floor(val / per), per);

    double aspd = sh_kit_bb(u, "attack@attack_speed", 22.0);
    if (aspd != 0.0) {
        int32_t allies[SH_MAX_ALLIES];
        int32_t an = sh_kit_allies_in_radius(b, u->slot, u->x, u->y, SH_KIT_RING1_RADIUS, true, false, allies, SH_MAX_ALLIES);
        ShKitBuffSpec ab = {0};
        ab.aspd = aspd;
        for (int32_t i = 0; i < an; i++) {
            if (b->units[allies[i]].dir == u->dir) {
                sh_kit_add_timed_buff(b, allies[i], u->slot, "wanqin:aspd", sk ? sk->time_left : 8.0, &ab);
            }
        }
    }
}

static void wanqin_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    sh_kit_tick_dp_gen(sh_kit_runtime_for_battle(b), b, u->slot, dt);
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return;
    st->f[0] += dt;
    double scale = sh_kit_bb(u, "attack@heal_scale", 0.50);
    int32_t guard = 0;
    while (st->f[0] + 1e-9 >= 1.0 && guard++ < 8) {
        st->f[0] -= 1.0;
        double amt = sh_unit_stats_fast(b, u)->atk * scale;
        if (amt > 0.0) {
            int32_t allies[SH_MAX_ALLIES];
            int32_t an = sh_kit_allies_in_radius(b, u->slot, u->x, u->y, SH_KIT_RING1_RADIUS, true, false, allies, SH_MAX_ALLIES);
            for (int32_t i = 0; i < an; i++) sh_kit_heal(b, u->slot, allies[i], amt, false, 0.0, false);
        }
    }
}

static void wanqin_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)ud;
    sh_kit_end_dp_gen(sh_kit_runtime_for_battle(b), b, u->slot, reason);
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) st->f[0] = 0.0;
}

static bool wanqin_hp_aura_mods(const ShBattle *b, const ShUnit *src, const ShUnit *target,
                                ShKitBuffSpec *out, void *ud) {
    (void)b; (void)ud;
    if (!target || target == src) return false;
    double common = sh_kit_talent_bb(src, 0, "wanqin_t_1[hp_common].max_hp", 0.06);
    double extra = sh_kit_talent_bb(src, 0, "wanqin_t_1[hp_common].wanqin_t_1[hp_extra].max_hp", 0.06);
    double pct = common + (target->dir == src->dir ? extra : 0.0);
    if (pct == 0.0) return false;
    out->hp_pct = pct;
    out->value = pct;
    return true;
}

static void wanqin_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShOpKitState *st = sh_kit_state(rt, slot);
    if (!st) return;
    double dt = (hc && hc->dt > 0.0) ? hc->dt : SH_TICK;
    st->f[1] += dt;
    if (st->f[1] + 1e-9 < 0.25) return;
    st->f[1] = 0.0;
    double extra = sh_kit_trait_bb(u, "block_cnt", 0.0);
    if (extra != 0.0) {
        int32_t fa = (sh_kit_unit_up(u) && sh_kit_skill_active(rt, slot)) ? sh_kit_front_ally(b, u) : -1;
        if (st->i[1] >= 0 && st->i[1] != fa && sv_valid_slot(b, st->i[1])) {
            sh_kit_remove_buff_tag(b, st->i[1], "wanqin:front");
        }
        st->i[1] = fa;
        if (fa >= 0) {
            ShKitBuffSpec fb = {0};
            fb.block_cnt = extra;
            sh_kit_add_timed_buff(b, fa, slot, "wanqin:front", 0.4, &fb);
        }
    }
}

static bool kit_char_4119_wanqin(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    int32_t sel = sv_sel_skill(ctx, "skcom_assist_cost[3]", "skchr_wanqin_2", NULL, 2);
    ctx->st->i[0] = sel;
    ctx->st->i[1] = -1;

    ShKitAuraCfg ac = {0};
    ac.key = "wanqin:hp";
    ac.target_side = SH_SIDE_ALLY;
    ac.area = SH_AURA_AREA_RADIUS;
    ac.radius = SH_KIT_RING1_RADIUS;
    ac.include_self = false;
    ac.interval = 0.5;
    ac.buff_duration = 0.7;
    ac.mods_fn = wanqin_hp_aura_mods;
    sh_kit_register_aura(ctx->rt, u->slot, &ac);

    sv_hook(ctx, SH_HOOK_TICK, wanqin_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.flags = SH_FLAG_DISARM | SH_FLAG_NO_BLOCK;
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            sv_sp_cost(u, 22.0), sv_init_sp(u, 10.0), sv_dur(u, 8.0), &sb,
            wanqin_s1_start, wanqin_s1_end, wanqin_s1_tick, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.flags = SH_FLAG_DISARM | SH_FLAG_NO_BLOCK;
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            sv_sp_cost(u, 26.0), sv_init_sp(u, 12.0), sv_dur(u, 8.0), &sb,
            wanqin_s2_start, wanqin_s2_end, wanqin_s2_tick, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 17/65. Heavyrain (char_304_zebra) — ver-zebra.js
 * T0: self & high-ground allies in ring1 gain +dodgePhys.
 * S1: instant next-attack gives lowest-HP (<50%) ally camo + hpRegen.
 * S2: duration disarm, +max_hp, +def, gives self & surrounding allies camo.
 * ------------------------------------------------------------------------- */
static bool zebra_dodge_filter(const ShBattle *b, const ShUnit *src, const ShUnit *target, void *ud) {
    (void)ud;
    if (!target) return false;
    if (target == src) return true;
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g) return false;
    const ShTile *t = sv_tile(g, target->tile_r, target->tile_c);
    return t && t->height == SH_HEIGHT_HIGH;
}

static void zebra_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_radius(b, u->slot, u->x, u->y, SH_KIT_RING1_RADIUS, true, false, allies, SH_MAX_ALLIES);
    int32_t best = -1;
    double best_hp = INFINITY;
    for (int32_t i = 0; i < an; i++) {
        ShUnit *a = &b->units[allies[i]];
        if (sv_hp_ratio(b, a) < 0.5 - 1e-9 && !sh_kit_has_buff(b, allies[i], "zebra:camou")) {
            if (a->hp < best_hp) { best_hp = a->hp; best = allies[i]; }
        }
    }
    if (best < 0) return;
    double dur = sv_dur(u, 4.0);
    ShKitBuffSpec cb = {0};
    cb.flags = SH_FLAG_CAMOU;
    cb.hp_regen = sh_kit_bb(u, "hp_recovery_per_sec", 200.0);
    sh_kit_add_timed_buff(b, best, u->slot, "zebra:camou", dur, &cb);
    sh_kit_apply_status(b, best, u->slot, SH_STATUS_CAMOU, dur, 0.0);
}

static void zebra_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    double dur = sk ? sk->time_left : 20.0;
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_radius(b, u->slot, u->x, u->y, SH_KIT_RING1_RADIUS, false, false, allies, SH_MAX_ALLIES);
    ShKitBuffSpec cb = {0};
    cb.flags = SH_FLAG_CAMOU;
    for (int32_t i = 0; i < an; i++) {
        sh_kit_add_timed_buff(b, allies[i], u->slot, "zebra:camou2", dur, &cb);
    }
}

static bool kit_char_304_zebra(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    int32_t sel = sv_sel_skill(ctx, "skchr_zebra_1", "skchr_zebra_2", NULL, 2);
    ctx->st->i[0] = sel;

    double p = sh_kit_talent_bb(u, 0, "prob", 0.15);
    if (p > 0.0) {
        ShKitAuraCfg ac = {0};
        ac.key = "zebra:dodge";
        ac.target_side = SH_SIDE_ALLY;
        ac.area = SH_AURA_AREA_RADIUS;
        ac.radius = SH_KIT_RING1_RADIUS;
        ac.include_self = true;
        ac.interval = 0.5;
        ac.buff_duration = 0.7;
        ac.spec.dodge_phys = p;
        ac.filter_fn = zebra_dodge_filter;
        sh_kit_register_aura(ctx->rt, u->slot, &ac);
    }

    if (sel == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 12.0), sv_init_sp(u, 6.0), true, NULL, zebra_s1_atk, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.flags = SH_FLAG_DISARM;
        sb.hp_pct = sh_kit_bb(u, "max_hp", 0.50);
        sb.def_pct = sh_kit_bb(u, "def", 0.60);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 32.0), sv_init_sp(u, 15.0), sv_dur(u, 20.0), &sb,
            zebra_s2_start, NULL, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 18/65. Ceylon (char_348_ceylon) — ver-ceylon.js
 * T0: +atk (+water bonus if deep water on field). Trait: taunt + resist.
 * S1: charges single heal (heal_scale, no far penalty).
 * S2: +atk, 2 targets, grants resist aura to allies in range.
 * ------------------------------------------------------------------------- */
static void ceylon_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    double ex = sh_kit_bb(u, "heal_scale", 1.80) - 1.0;
    if (ex > 0.0) {
        sh_kit_heal_lowest(b, u->slot, 0.0, true, 1, sh_unit_stats_fast(b, u)->atk * ex,
                           false, 0.0, false, 1.0, NULL, NULL);
    }
}

static void ceylon_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) {
        p->is_heal = true;
        p->dmg_type = SH_DMG_HEAL;
        int32_t mt = (int32_t)floor(sh_kit_bb(u, "attack@max_target", 2.0));
        p->max_targets = mt > 1 ? mt : 2;
    }
}

static void ceylon_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)dt; (void)ud;
    double r = sh_kit_resist_value(sh_kit_bb(u, "one_minus_status_resistance", -0.5));
    if (!(r > 0.0)) return;
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, false, allies, SH_MAX_ALLIES);
    for (int32_t i = 0; i < an; i++) sh_kit_apply_status(b, allies[i], u->slot, SH_STATUS_RESIST, 0.6, r);
}

static void ceylon_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_profile(b, u);
}

static void ceylon_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return;
    double dt = (hc && hc->dt > 0.0) ? hc->dt : SH_TICK;
    st->f[0] += dt;
    if (st->f[0] + 1e-9 < 0.5) return;
    st->f[0] = 0.0;
    if (!sh_kit_unit_up(u)) return;
    double common = sh_kit_talent_bb(u, 0, "ceylon_t_1[common].atk", 0.05);
    double water = sh_kit_talent_bb(u, 0, "celyon_t_1[map].atk", 0.15);
    double pct = common + (sh_kit_field_has_deep_water(b) ? water : 0.0);
    if (pct != 0.0) {
        ShKitBuffSpec wb = {0};
        wb.atk_pct = pct;
        sh_kit_add_timed_buff(b, slot, slot, "ceylon:water", 0.7, &wb);
    }
}

static bool kit_char_348_ceylon(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_ceylon_1", "skchr_ceylon_2", NULL, 2);
    ctx->st->i[0] = sel;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) { p->is_heal = true; p->dmg_type = SH_DMG_HEAL; }

    double taunt = sh_kit_trait_bb(u, "taunt_level", 0.0);
    if (taunt != 0.0) {
        ShKitBuffSpec tb = {0};
        tb.taunt = taunt;
        tb.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "ceylon:taunt", &tb);
    }
    double rv = sh_kit_resist_value(sh_kit_trait_bb(u, "one_minus_status_resistance", 0.0));
    if (rv > 0.0 && sh_kit_unit_up(u)) sh_kit_apply_status(b, u->slot, u->slot, SH_STATUS_RESIST, 9999.0, rv);

    sv_hook(ctx, SH_HOOK_TICK, ceylon_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
            sv_sp_cost(u, 7.0), sv_init_sp(u, 0.0), sv_max_charges(u, 2), true,
            NULL, NULL, ceylon_s1_atk, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.55);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
            sv_sp_cost(u, 70.0), sv_init_sp(u, 35.0), sv_dur(u, 40.0), &sb,
            ceylon_s2_start, ceylon_s2_end, ceylon_s2_tick, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 19/65. Arene (char_271_spikes) — ver-spikes.js
 * T0: prioritizes flying/drone enemies, * atk_scale vs flying/drone.
 * S1: block=0 (-9), 2-hit attacks at atk_scale.
 * S2: arts attacks, atk_scale, 2 targets, no ranged penalty.
 * ------------------------------------------------------------------------- */
static void spikes_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) {
        p->multi_hit = 2;
        double sc = sh_kit_bb(u, "attack@atk_scale", 1.25);
        if (sc > 0.0) p->dmg_mul *= sc;
    }
}

static void spikes_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) {
        p->dmg_type = SH_DMG_ARTS;
        int32_t mt = (int32_t)floor(sh_kit_bb(u, "attack@max_target", 2.0));
        p->max_targets = mt > 1 ? mt : 2;
        double sc = sh_kit_bb(u, "attack@atk_scale", 1.40);
        if (sc > 0.0) p->dmg_mul = sc;
    }
}

static void spikes_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_profile(b, u);
}

static void spikes_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !sv_valid_slot(b, hc->target_slot)) return;
    double sc = sh_kit_talent_bb(&b->units[slot], 0, "atk_scale", 1.43);
    if (sc != 1.0 && sc > 0.0 && sh_unit_is_flying_fast(b, &b->units[hc->target_slot])) {
        hc->amount *= sc;
    }
}

static bool kit_char_271_spikes(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_spikes_1", "skchr_spikes_2", NULL, 2);
    ctx->st->i[0] = sel;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) { p->can_hit_fly = true; p->priority = SH_PRIO_FLY; }

    sv_hook(ctx, SH_HOOK_HIT, spikes_on_hit, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.block_cnt = -9.0;
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 25.0), sv_init_sp(u, 10.0), sv_dur(u, 20.0), &sb,
            spikes_s1_start, spikes_end, NULL, NULL);
    } else {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 32.0), sv_init_sp(u, 16.0), sv_dur(u, 25.0), NULL,
            spikes_s2_start, spikes_end, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 20/65. Aurora (char_422_aurora) — ver-aurora.js
 * Duelist trait: no SP when not blocking (or spRecoveryMul with module).
 * T0: when skill inactive and SP <= 50%, disarm + hpRegenRatio.
 * S1: +def, +block, resist during skill, self-stun on end.
 * S2: ammo (9), +atk, +bat, apply cold (or bonus dmg vs frozen).
 * ------------------------------------------------------------------------- */
static void aurora_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    double r = sh_kit_resist_value(sh_kit_bb(u, "one_minus_status_resistance", -0.5));
    if (r > 0.0) sh_kit_apply_status(b, u->slot, u->slot, SH_STATUS_RESIST, sk ? sk->time_left : 20.0, r);
}

static void aurora_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    double st = sh_kit_bb(u, "stun", 5.0);
    if (st > 0.0 && u->alive) sh_kit_apply_status(b, u->slot, u->slot, SH_STATUS_STUN, st, 0.0);
}

static void aurora_s2_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, &tgt) <= 0) return;
    ShUnit *e = &b->units[tgt];
    if (!e->alive) return;
    if (sh_unit_stats_fast(b, e)->flags & SH_FLAG_FREEZE) {
        double atk_pct = sh_kit_bb(u, "atk", 1.20);
        double scale = sh_kit_bb(u, "atk_scale", 2.80);
        double denom = 1.0 + atk_pct;
        if (denom > 1e-6 && scale > denom) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, (scale / denom) - 1.0);
            o.is_skill = true;
            sh_kit_deal_damage(b, u->slot, tgt, &o);
        }
    } else {
        double cold = sh_kit_bb(u, "attack@cold", 4.0);
        if (cold > 0.0) sh_kit_apply_status(b, tgt, u->slot, SH_STATUS_COLD, cold, 0.0);
    }
}

static void aurora_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    bool up = sh_kit_unit_up(u);
    bool unblocked = up && (u->blocking_count == 0);

    double spr = sh_kit_trait_bb(u, "sp_recover_ratio", NAN);
    if (isnan(spr)) {
        ShKitBuffSpec nb = {0};
        nb.flags = SH_FLAG_NO_SP;
        sh_kit_hold_buff(b, slot, slot, "aurora:duel", unblocked, &nb);
    } else {
        ShKitBuffSpec sb = {0};
        sb.sp_recovery_mul = (1.0 + spr > 0.0) ? (1.0 + spr) : 0.01;
        sh_kit_hold_buff(b, slot, slot, "aurora:duel", unblocked, &sb);
    }

    double hpr = sh_kit_talent_bb(u, 0, "hp_recovery_per_sec_by_max_hp_ratio", 0.03);
    double sp_thr = sh_kit_talent_bb(u, 0, "sp_ratio", 0.50);
    ShSkillRuntime *sk = sh_kit_skill_rt(rt, slot);
    bool rest = up && sk && !sk->active && (sk->sp <= sk->sp_cost * sp_thr + 1e-9);
    if (hpr > 0.0) {
        ShKitBuffSpec rb = {0};
        rb.hp_regen_ratio = hpr;
        rb.flags = SH_FLAG_DISARM;
        sh_kit_hold_buff(b, slot, slot, "aurora:rest", rest, &rb);
    }
}

static bool kit_char_422_aurora(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_aurora_1", "skchr_aurora_2", NULL, 2);
    ctx->st->i[0] = sel;
    sv_hook(ctx, SH_HOOK_TICK, aurora_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.def_pct = sh_kit_bb(u, "def", 1.20);
        sb.block_cnt = sh_kit_bb(u, "block_cnt", 1.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 25.0), sv_init_sp(u, 10.0), sv_dur(u, 20.0), &sb,
            aurora_s1_start, aurora_s1_end, NULL, NULL);
    } else {
        const ShUnitBase *ub = sh_unit_base_ro(b, u);
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.20);
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", 0.5), ub ? ub->bat : 1.6, false);
        int32_t ammo = (int32_t)floor(sh_kit_bb(u, "ammo", 9.0));
        sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 25.0), sv_init_sp(u, 12.0), ammo > 0 ? ammo : 9, &sb,
            NULL, NULL, aurora_s2_atk, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 21/65. Waai Fu (char_243_waaifu) — ver-waaifu.js
 * T0: prob to multiply attack by atk_scale and push target.
 * S1: ON_DEPLOY duration, +atk, attacks weaken enemy.
 * S2: passive on deploy AoE phys burst + silence.
 * ------------------------------------------------------------------------- */
static void waaifu_s2_burst(ShBattle *b, ShUnit *u) {
    if (!b || !u || !sh_kit_unit_up(u)) return;
    double scale = sh_kit_bb(u, "atk_scale", 2.80);
    double sil = sh_kit_bb(u, "silence", 7.0);
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, SV_GRID_3X3, 9, true, false, false, foes, SH_MAX_ENEMIES);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, scale);
    o.is_skill = true;
    for (int32_t i = 0; i < fn; i++) {
        sh_kit_deal_damage(b, u->slot, foes[i], &o);
        if (b->units[foes[i]].alive && sil > 0.0) {
            sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_SILENCE, sil, 0.0);
        }
    }
}

static void waaifu_on_deploy_s2(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !sv_valid_slot(b, slot)) return;
    waaifu_s2_burst(b, &b->units[slot]);
}

static void waaifu_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    double deb = sh_kit_bb(u, "attack@waaifu_s_1[debuff].atk", -0.35);
    double dur = sh_kit_bb(u, "attack@waaifu_s_1[debuff].duration", 5.0);
    if (!(deb < 0.0) || !(dur > 0.0)) return;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, &tgt) > 0) {
        sh_kit_apply_status(b, tgt, u->slot, SH_STATUS_WEAKEN, dur, -deb);
    }
}

static void waaifu_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || !sh_kit_unit_up(u)) return;
    if (u->stat_attacks > st->i[1]) {
        st->i[1] = u->stat_attacks;
        double p = sh_kit_talent_bb(u, 0, "prob", 0.20);
        double sc = sh_kit_talent_bb(u, 0, "atk_scale", 1.60);
        int32_t force = (int32_t)floor(sh_kit_talent_bb(u, 0, "force", -1.0));
        if (p > 0.0 && sh_rng_chance(&b->rng, p)) {
            int32_t tgt = -1;
            if (sh_kit_pick_n_targets(b, slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, &tgt) > 0) {
                if (sc > 1.0) {
                    ShKitDmgOpts o;
                    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc - 1.0);
                    o.is_talent = true;
                    sh_kit_deal_damage(b, slot, tgt, &o);
                }
                if (b->units[tgt].alive) sh_kit_push_from(b, slot, tgt, u->x, u->y, force, false, true);
            }
        }
    }
}

static bool kit_char_243_waaifu(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_waaifu_1", "skchr_waaifu_2", NULL, 2);
    ctx->st->i[0] = sel;
    ctx->st->i[1] = u->stat_attacks;

    sv_hook(ctx, SH_HOOK_TICK, waaifu_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "waaifu_s_1[self].atk", 0.65);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_NEVER, SH_SP_NONE,
            0.0, 0.0, sv_dur(u, 10.0), &sb, NULL, NULL, NULL, NULL);
        if (sk) sk->on_attack = waaifu_s1_atk;
        sv_hook(ctx, SH_HOOK_DEPLOY, sv_on_deploy_activate_cb, (void *)(intptr_t)u->slot, 0, false);
        sv_activate_deploy_skill(sk, b, u);
    } else {
        sh_kit_setup_skill_passive(ctx->rt, u->slot, NULL, NULL, NULL, NULL);
        sv_hook(ctx, SH_HOOK_DEPLOY, waaifu_on_deploy_s2, (void *)(intptr_t)u->slot, -10, false);
        if (sh_kit_unit_up(u)) waaifu_s2_burst(b, u);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 22/65. Heidi (char_4045_heidi) — ver-heidi.js
 * Bard: noInspire, regen aura. T0: S1->allies +atk, S2->allies +def.
 * Module: >= cnt (2) other ops in range -> +atkFinal.
 * S1: inspire ATK + blockCnt on allies in range.
 * S2: self +blockCnt, inspire DEF & maxHP on allies in range, enhanced bard regen.
 * ------------------------------------------------------------------------- */
static void heidi_s1_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)dt; (void)ud;
    double val = sh_unit_stats_fast(b, u)->atk * sh_kit_bb(u, "atk", 0.80);
    double blk = sh_kit_bb(u, "block_cnt", -1.0);
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, false, allies, SH_MAX_ALLIES);
    for (int32_t i = 0; i < an; i++) {
        sh_kit_inspire_stat(b, allies[i], u->slot, SH_INSPIRE_ATK, val, 0.75);
        if (blk != 0.0) {
            ShKitBuffSpec bb = {0};
            bb.block_cnt = blk;
            sh_kit_add_timed_buff(b, allies[i], u->slot, "heidi:block", 0.6, &bb);
        }
    }
}

static void heidi_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)dt; (void)ud;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    double dv = us->def * sh_kit_bb(u, "def", 0.80);
    double hv = us->max_hp * sh_kit_bb(u, "max_hp", 0.25);
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, false, allies, SH_MAX_ALLIES);
    for (int32_t i = 0; i < an; i++) {
        sh_kit_inspire_stat(b, allies[i], u->slot, SH_INSPIRE_DEF, dv, 0.75);
        sh_kit_inspire_stat(b, allies[i], u->slot, SH_INSPIRE_HP, hv, 0.75);
    }
}

static void heidi_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShOpKitState *st = sh_kit_state(rt, slot);
    if (!st) return;
    double dt = (hc && hc->dt > 0.0) ? hc->dt : SH_TICK;
    st->f[0] += dt;
    if (st->f[0] + 1e-9 < 0.25) return;
    st->f[0] = 0.0;
    if (!sh_kit_unit_up(u)) return;

    /* Bard regen aura */
    double ratio = (st->i[0] == 2 && sh_kit_skill_active(rt, slot))
        ? sh_kit_bb(u, "attack@atk_to_hp_recovery_ratio", 0.25) : SH_BARD_AURA_RATIO;
    double regen = sh_unit_stats_fast(b, u)->atk * ratio;
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, slot, NULL, 0, false, false, allies, SH_MAX_ALLIES);
    ShKitBuffSpec rg = {0};
    rg.hp_regen = regen;
    for (int32_t i = 0; i < an; i++) sh_kit_add_timed_buff(b, allies[i], slot, "bard:regen", 0.5, &rg);

    /* Module +atkFinal when >= cnt other ops in range */
    double bonus = sh_kit_module_bb(u, "atk", 0.0);
    int32_t cnt = (int32_t)floor(sh_kit_module_bb(u, "cnt", 2.0));
    if (bonus > 0.0) {
        int32_t ops = 0;
        for (int32_t i = 0; i < an; i++) if (allies[i] != slot && b->units[allies[i]].kind == SH_KIND_OP) ops++;
        const ShUnitBase *ub = sh_unit_base_ro(b, u);
        ShKitBuffSpec mb = {0};
        mb.atk_final = (ub ? ub->atk : 300.0) * bonus;
        sh_kit_hold_buff(b, slot, slot, "heidi:mod", ops >= cnt, &mb);
    }
}

static bool kit_char_4045_heidi(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    int32_t sel = sv_sel_skill(ctx, "skchr_heidi_1", "skchr_heidi_2", NULL, 2);
    ctx->st->i[0] = sel;
    ctx->st->flags |= SH_KIT_ST_FLAG_NO_INSPIRE;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) p->no_attack = true;

    /* T0 aura (S1 -> ATK%, S2 -> DEF%) */
    double tv = (sel == 1) ? sh_kit_talent_bb(u, 0, "atk", 0.08) : sh_kit_talent_bb(u, 0, "def", 0.08);
    if (tv != 0.0) {
        ShKitAuraCfg ac = {0};
        ac.key = "heidi:keen";
        ac.target_side = SH_SIDE_ALLY;
        ac.area = SH_AURA_AREA_RANGE;
        ac.include_self = false;
        ac.interval = 0.5;
        ac.buff_duration = 0.7;
        if (sel == 1) ac.spec.atk_pct = tv; else ac.spec.def_pct = tv;
        sh_kit_register_aura(ctx->rt, u->slot, &ac);
    }

    sv_hook(ctx, SH_HOOK_TICK, heidi_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            sv_sp_cost(u, 25.0), sv_init_sp(u, 15.0), sv_dur(u, 15.0), NULL,
            NULL, NULL, heidi_s1_tick, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.block_cnt = sh_kit_bb(u, "block_cnt", 1.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            sv_sp_cost(u, 30.0), sv_init_sp(u, 15.0), sv_dur(u, 15.0), &sb,
            NULL, NULL, heidi_s2_tick, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 23/65. Honeyberry (char_449_glider) — ver-glider.js
 * Wandering Medic. T0: ranged allies in range +max_hp.
 * S1: instant next-attack heals 2 allies prioritized by elem load + elem HoT.
 * S2: +atk, heals max_target (3) allies prioritized by elem load.
 * ------------------------------------------------------------------------- */
static bool glider_ranged_filter(const ShBattle *b, const ShUnit *src, const ShUnit *target, void *ud) {
    (void)ud;
    return target && target != src && sv_is_ranged_ally(b, target);
}

static void glider_sort_by_elem(const ShBattle *b, int32_t *slots, int32_t n) {
    for (int32_t i = 1; i < n; i++) {
        int32_t cur = slots[i];
        double ce = sh_kit_elem_load(&b->units[cur]);
        int32_t j = i - 1;
        while (j >= 0 && sh_kit_elem_load(&b->units[slots[j]]) < ce) {
            slots[j + 1] = slots[j];
            j--;
        }
        slots[j + 1] = cur;
    }
}

static void glider_s1_hot_cb(ShBattle *b, uint32_t sched_id, int32_t fire_count, void *ud) {
    (void)sched_id; (void)fire_count;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!sh_kit_unit_up(u)) return;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return;
    double amt = sh_unit_stats_fast(b, u)->atk * sh_kit_bb(u, "glider_s_1.ep_heal_ratio", 0.35);
    for (int32_t k = 0; k < 2; k++) {
        int32_t ts = st->i[2 + k];
        if (sv_valid_slot(b, ts) && b->units[ts].alive) {
            sh_kit_heal_elem(b, ts, SH_ELEM_COUNT, amt);
        }
    }
}

static void glider_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, false, allies, SH_MAX_ALLIES);
    if (an <= 0) return;
    glider_sort_by_elem(b, allies, an);
    int32_t take = an < 2 ? an : 2;
    double ratio = sh_kit_bb(u, "glider_s_1.ep_heal_ratio", 0.35);
    double dur = sh_kit_bb(u, "glider_s_1.duration", 4.0);
    double iv = sh_kit_bb(u, "glider_s_1.interval", 1.0);
    if (iv < 0.05) iv = 0.05;
    double amt = sh_unit_stats_fast(b, u)->atk * ratio;
    if (st) { st->i[2] = -1; st->i[3] = -1; }
    for (int32_t k = 0; k < take; k++) {
        if (st) st->i[2 + k] = allies[k];
        sh_kit_heal_elem(b, allies[k], SH_ELEM_COUNT, amt);
    }
    int32_t pulses = (int32_t)lround(dur / iv);
    if (b->hooks && pulses > 1) {
        for (int32_t p = 1; p < pulses && p < 12; p++) {
            sh_sched_after(b->hooks, b->time, iv * (double)p, glider_s1_hot_cb,
                           (void *)(intptr_t)u->slot, u->slot, false);
        }
    }
}

static void glider_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) {
        p->is_heal = true;
        p->dmg_type = SH_DMG_HEAL;
        int32_t mt = (int32_t)floor(sh_kit_bb(u, "attack@max_target", 3.0));
        p->max_targets = mt > 1 ? mt : 3;
    }
}

static void glider_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_profile(b, u);
}

static void glider_on_heal(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !sv_valid_slot(b, hc->target_slot)) return;
    double ep_ratio = sh_kit_trait_bb(&b->units[slot], "ep_heal_ratio", 0.50);
    if (ep_ratio > 0.0) {
        sh_kit_heal_elem(b, hc->target_slot, SH_ELEM_COUNT, sh_unit_stats_fast(b, &b->units[slot])->atk * ep_ratio);
    }
}

static bool kit_char_449_glider(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_glider_1", "skchr_glider_2", NULL, 2);
    ctx->st->i[0] = sel;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) { p->is_heal = true; p->dmg_type = SH_DMG_HEAL; }

    double hp = sh_kit_talent_bb(u, 0, "max_hp", 0.12);
    if (hp > 0.0) {
        ShKitAuraCfg ac = {0};
        ac.key = "glider:hp";
        ac.target_side = SH_SIDE_ALLY;
        ac.area = SH_AURA_AREA_RANGE;
        ac.include_self = false;
        ac.interval = 0.5;
        ac.buff_duration = 0.7;
        ac.spec.hp_pct = hp;
        ac.filter_fn = glider_ranged_filter;
        sh_kit_register_aura(ctx->rt, u->slot, &ac);
    }

    sv_hook(ctx, SH_HOOK_HEAL, glider_on_heal, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
            sv_sp_cost(u, 7.0), sv_init_sp(u, 0.0), true, NULL, glider_s1_atk, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.35);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
            sv_sp_cost(u, 45.0), sv_init_sp(u, 25.0), sv_dur(u, 20.0), &sb,
            glider_s2_start, glider_s2_end, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 24/65. Andreana (char_218_cuttle) — ver-cuttle.js
 * T0: Abyssal Hunters global +aspd aura. Trait: distance dmg scale (min_dist..max_dist).
 * S1: +atk. S2: +atk, onHit slow, skips enemies < 50% HP.
 * ------------------------------------------------------------------------- */
static bool cuttle_abyssal_filter(const ShBattle *b, const ShUnit *src, const ShUnit *target, void *ud) {
    (void)b; (void)src; (void)ud;
    return sv_is_abyssal(target);
}

static void cuttle_s2_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    double slow = fabs(sh_kit_bb(u, "attack@move_speed", -0.40));
    double dur = sh_kit_bb(u, "attack@duration", 4.0);
    if (!(slow > 0.0) || !(dur > 0.0)) return;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
    sh_kit_sort_targets(b, u->slot, foes, fn, SH_SORT_LOWEST_DEF);
    for (int32_t i = 0; i < fn; i++) {
        if (sv_hp_ratio(b, &b->units[foes[i]]) >= 0.5) {
            sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_SLOW, dur, slow);
            break;
        }
    }
}

static void cuttle_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !sv_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (!sh_kit_unit_up(u) || e->side != SH_SIDE_ENEMY || hc->dmg_type == SH_DMG_ELEMENTAL) return;
    double ds = sh_kit_trait_bb(u, "damage_scale", 0.0);
    double max_d = sh_kit_trait_bb(u, "max_dist", 0.0);
    if (ds > 0.0 && max_d > 0.0) {
        double lo = sh_kit_trait_bb(u, "min_dist", 0.0);
        double d = sh_kit_euclid_dist(u, e);
        double frac = (max_d > lo) ? ((d - lo) / (max_d - lo)) : 1.0;
        if (frac < 0.0) frac = 0.0;
        if (frac > 1.0) frac = 1.0;
        hc->mul *= (1.0 + ds * frac);
    }
}

static bool kit_char_218_cuttle(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skcom_atk_up[3]", "skchr_cuttle_2", NULL, 2);
    ctx->st->i[0] = sel;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) p->priority = SH_PRIO_LOW_DEF;

    double aspd = sh_kit_talent_bb(u, 0, "attack_speed", 12.0);
    if (aspd != 0.0) {
        ShKitAuraCfg ac = {0};
        ac.key = "cuttle:abyss";
        ac.target_side = SH_SIDE_ALLY;
        ac.area = SH_AURA_AREA_GLOBAL;
        ac.include_self = true;
        ac.ops_only = true;
        ac.strongest_only = true;
        ac.spec.aspd = aspd;
        ac.spec.value = aspd;
        ac.filter_fn = cuttle_abyssal_filter;
        sh_kit_register_aura(ctx->rt, u->slot, &ac);
    }
    sv_hook(ctx, SH_HOOK_HIT, cuttle_on_hit, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.90);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 30.0), sv_init_sp(u, 15.0), sv_dur(u, 25.0), &sb, NULL, NULL, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.30);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 35.0), sv_init_sp(u, 20.0), sv_dur(u, 30.0), &sb, NULL, NULL, NULL, NULL);
        if (sk) sk->on_attack = cuttle_s2_atk;
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 25/65. Ethan (char_355_ethan) — ver-ethan.js
 * T0: on attack prob to bind (frozen_duration); S2 multiplies prob by talent_scale.
 * Module: range slow aura.
 * S1: passive, attacks apply arts poison DoT. S2: duration +atk, boosted bind prob.
 * ------------------------------------------------------------------------- */
static void ethan_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShOpKitState *st = sh_kit_state(rt, slot);
    if (!st) return;

    /* Tick poison DoT on marked enemies (1s interval) */
    double dt = (hc && hc->dt > 0.0) ? hc->dt : SH_TICK;
    if (st->i[0] == 1) {
        st->f[0] += dt;
        if (st->f[0] + 1e-9 >= 1.0) {
            st->f[0] -= 1.0;
            double pdmg = sh_kit_bb(u, "attack@poison_damage", 60.0);
            if (pdmg > 0.0) {
                ShKitDmgOpts po;
                sh_kit_dmg_opts_default(&po, SH_DMG_ARTS, 0.0);
                po.flat_amount = pdmg;
                po.is_dot = true;
                for (int32_t i = 0; i < b->enemy_count; i++) {
                    int32_t es = b->enemy_slots[i];
                    if (sh_kit_has_buff(b, es, "ethan:poison")) {
                        sh_kit_deal_damage(b, slot, es, &po);
                    }
                }
            }
        }
    }

    if (!sh_kit_unit_up(u) || u->stat_attacks <= st->i[1]) return;
    st->i[1] = u->stat_attacks;

    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, slot, NULL, 0, false, true, false, foes, SH_MAX_ENEMIES);
    double prob = sh_kit_talent_bb(u, 0, "prob", 0.25);
    double bdur = sh_kit_talent_bb(u, 0, "frozen_duration", 3.0);
    if (st->i[0] == 2 && sh_kit_skill_active(rt, slot)) {
        prob *= sh_kit_bb(u, "talent_scale", 2.5);
    }
    double pdur = (st->i[0] == 1) ? sh_kit_bb(u, "attack@duration", 4.0) : 0.0;
    for (int32_t i = 0; i < fn; i++) {
        if (pdur > 0.0) {
            ShKitBuffSpec pb = {0};
            sh_kit_add_timed_buff(b, foes[i], slot, "ethan:poison", pdur, &pb);
        }
        if (prob > 0.0 && bdur > 0.0 && sh_rng_chance(&b->rng, prob > 1.0 ? 1.0 : prob)) {
            sh_kit_apply_status(b, foes[i], slot, SH_STATUS_BIND, bdur, 0.0);
        }
    }
}

static bool kit_char_355_ethan(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_ethan_1", "skchr_ethan_2", NULL, 2);
    ctx->st->i[0] = sel;
    ctx->st->i[1] = u->stat_attacks;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) { p->all_in_range = true; p->ground_only = true; p->can_hit_fly = false; }

    double ms = fabs(sh_kit_module_bb(u, "move_speed", 0.0));
    if (ms > 0.0) {
        ShTraitModSpec tm = { .kind = SH_TRAIT_MOD_RANGE_SLOW, .value = ms };
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }

    sv_hook(ctx, SH_HOOK_TICK, ethan_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_passive(ctx->rt, u->slot, NULL, NULL, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.70);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 30.0), sv_init_sp(u, 15.0), sv_dur(u, 20.0), &sb, NULL, NULL, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 26/65. Astgenne (char_135_halo) — ver-halo.js
 * T0: every interval (15s) deployed gain +aspd stack up to max_stack_cnt (5).
 * S1: charges multi-target chain attack (atk_scale, max_target, chain bounces).
 * S2: +atk, 2 targets, wider range.
 * ------------------------------------------------------------------------- */
static void halo_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t mt = (int32_t)floor(sh_kit_bb(u, "max_target", 2.0));
    if (mt < 1) mt = 1;
    if (mt > 4) mt = 4;
    int32_t foes[4];
    int32_t fn = sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, mt, true, false, foes);
    int32_t c_cnt = (int32_t)floor(sh_kit_bb(u, "chain.max_target", 4.0));
    double sl = sh_kit_bb(u, "sluggish", 0.5);
    double bmul = sh_kit_trait_bb(u, "attack@chain.atk_scale", 0.85);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sh_kit_bb(u, "atk_scale", 1.70));
    o.is_skill = true;
    for (int32_t i = 0; i < fn; i++) {
        sh_kit_deal_chain(b, u->slot, foes[i], &o, c_cnt > 1 ? c_cnt : 4, bmul, SH_CHAIN_RADIUS, sl, true, NULL, NULL);
    }
}

static void halo_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    sv_apply_range(b, u, SV_GRID_CASTER_WIDE, 13);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) {
        int32_t mt = (int32_t)floor(sh_kit_bb(u, "attack@max_target", 2.0));
        p->max_targets = mt > 1 ? mt : 2;
    }
}

static void halo_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_range(b, u);
    sv_restore_profile(b, u);
}

static void halo_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot) return;
    ShOpKitState *st = sh_kit_state(sh_kit_runtime_for_battle(b), slot);
    if (st) { st->f[0] = 0.0; st->i[1] = 0; }
    sh_kit_remove_buff_tag(b, slot, "halo:stack");
}

static void halo_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || !sh_kit_unit_up(u)) return;
    double iv = sh_kit_talent_bb(u, 0, "interval", 15.0);
    double step = sh_kit_talent_bb(u, 0, "attack_speed", 3.0);
    int32_t max_s = (int32_t)floor(sh_kit_talent_bb(u, 0, "max_stack_cnt", 5.0));
    if (!(iv > 0.0) || !(step > 0.0) || st->i[1] >= max_s) return;
    double dt = (hc && hc->dt > 0.0) ? hc->dt : SH_TICK;
    st->f[0] += dt;
    int32_t guard = 0;
    while (st->f[0] + 1e-9 >= iv && st->i[1] < max_s && guard++ < 4) {
        st->f[0] -= iv;
        st->i[1]++;
        ShKitBuffSpec sb = {0};
        sb.aspd = step * (double)st->i[1];
        sh_kit_add_buff(b, slot, slot, "halo:stack", &sb);
    }
}

static bool kit_char_135_halo(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_halo_1", "skchr_halo_2", NULL, 2);
    ctx->st->i[0] = sel;
    ctx->st->i[1] = 0;
    ctx->st->f[0] = 0.0;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) p->dmg_type = SH_DMG_ARTS;

    sv_hook(ctx, SH_HOOK_DEPLOY, halo_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    sv_hook(ctx, SH_HOOK_TICK, halo_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 8.0), sv_init_sp(u, 0.0), sv_max_charges(u, 2), true,
            NULL, NULL, halo_s1_atk, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.50);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 30.0), sv_init_sp(u, 15.0), sv_dur(u, 25.0), &sb,
            halo_s2_start, halo_s2_end, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 27/65. Mulberry (char_473_mberry) — ver-mberry.js
 * T0: if another Medic op is deployed, all Medic ops gain +atk.
 * S1: charges single heal + enhanced elem heal.
 * S2: -bat, reduces elem injury taken by allies in range (ep_damage_resistance).
 * ------------------------------------------------------------------------- */
static void mberry_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, false, allies, SH_MAX_ALLIES);
    if (an <= 0) return;
    glider_sort_by_elem(b, allies, an);
    double atk = sh_unit_stats_fast(b, u)->atk;
    double hs = sh_kit_bb(u, "heal_scale", 1.50);
    double ep = sh_kit_bb(u, "ep_heal_ratio", 1.00);
    if (hs > 1.0) sh_kit_heal(b, u->slot, allies[0], atk * (hs - 1.0), false, 0.0, false);
    if (ep > 0.0) sh_kit_heal_elem(b, allies[0], SH_ELEM_COUNT, atk * ep);
}

static void mberry_on_elem_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !sv_valid_slot(b, slot) || !sv_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *a = &b->units[hc->target_slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShOpKitState *st = sh_kit_state(rt, slot);
    if (!st || st->i[0] != 2 || !sh_kit_unit_up(u) || !sh_kit_skill_active(rt, slot)) return;
    if (a->side != SH_SIDE_ALLY || u->ally_idx < 0 || !b->ally_ranges) return;
    int32_t k = a->tile_r * SH_COLS + a->tile_c;
    if (k < 0 || k >= SH_TILES ||
        !(b->ally_ranges[u->ally_idx].range_key_bits[k >> 6] & (UINT64_C(1) << (k & 63)))) return;
    double r = sh_kit_bb(u, "ep_damage_resistance", 0.50);
    if (r > 0.0 && r < 1.0) hc->mul *= (1.0 - r);
}

static void mberry_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return;
    double dt = (hc && hc->dt > 0.0) ? hc->dt : SH_TICK;
    st->f[0] += dt;
    if (st->f[0] + 1e-9 < 0.5) return;
    st->f[0] = 0.0;
    double atk = sh_kit_talent_bb(u, 0, "atk", 0.10);
    if (!(atk > 0.0) || !sh_kit_unit_up(u)) return;
    bool has_other = false;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t as = b->ally_slots[i];
        if (as != slot && sh_kit_unit_up(&b->units[as]) && sv_is_medic(b, &b->units[as])) {
            has_other = true;
            break;
        }
    }
    if (!has_other) return;
    ShKitBuffSpec mb = {0};
    mb.atk_pct = atk;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t as = b->ally_slots[i];
        if (sh_kit_unit_up(&b->units[as]) && sv_is_medic(b, &b->units[as])) {
            sh_kit_add_timed_buff(b, as, slot, "mberry:aide", 0.7, &mb);
        }
    }
}

static bool kit_char_473_mberry(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_mberry_1", "skchr_mberry_2", NULL, 2);
    ctx->st->i[0] = sel;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) { p->is_heal = true; p->dmg_type = SH_DMG_HEAL; }

    sv_hook(ctx, SH_HOOK_ELEMENT_HIT, mberry_on_elem_hit, (void *)(intptr_t)u->slot, 20, false);
    sv_hook(ctx, SH_HOOK_TICK, mberry_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
            sv_sp_cost(u, 6.0), sv_init_sp(u, 0.0), sv_max_charges(u, 3), true,
            NULL, NULL, mberry_s1_atk, NULL);
    } else {
        const ShUnitBase *ub = sh_unit_base_ro(b, u);
        ShKitBuffSpec sb = {0};
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", -0.6), ub ? ub->bat : 2.85, false);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
            sv_sp_cost(u, 45.0), sv_init_sp(u, 25.0), sv_dur(u, 25.0), &sb, NULL, NULL, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 28/65. Folinic (char_345_folnic) — ver-folnic.js
 * T0: resist, terrain damage cut. Module trait: ground ally heal * heal_scale.
 * S1: +atk, wider range. S2: switches to arts attack on enemy, ring1 heal around target.
 * ------------------------------------------------------------------------- */
static void folnic_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_apply_range(b, u, SV_GRID_TOUCH_S2, 12);
}

static void folnic_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_range(b, u);
}

static void folnic_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) {
        p->is_heal = false;
        p->dmg_type = SH_DMG_ARTS;
        double sc = sh_kit_bb(u, "attack@atk_scale", 1.50);
        if (sc > 0.0) p->dmg_mul = sc;
    }
}

static void folnic_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_profile(b, u);
}

static void folnic_s2_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    double hscale = sh_kit_bb(u, "attack@heal_scale", 1.0);
    if (!(hscale > 0.0)) return;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, &tgt) <= 0) return;
    ShUnit *e = &b->units[tgt];
    double amt = sh_unit_stats_fast(b, u)->atk * hscale;
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_radius(b, u->slot, e->x, e->y, SH_KIT_RING1_RADIUS, false, false, allies, SH_MAX_ALLIES);
    for (int32_t i = 0; i < an; i++) sh_kit_heal(b, u->slot, allies[i], amt, false, 0.0, false);
}

static void folnic_on_heal(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !sv_valid_slot(b, hc->target_slot)) return;
    double hs = sh_kit_trait_bb(&b->units[slot], "heal_scale", 1.0);
    if (hs == 1.0) return;
    const ShGrid *g = sh_battle_grid_ro(b);
    const ShUnit *tg = &b->units[hc->target_slot];
    const ShTile *t = g ? sv_tile(g, tg->tile_r, tg->tile_c) : NULL;
    if (t && t->height != SH_HEIGHT_HIGH) hc->amount *= hs;
}

static bool kit_char_345_folnic(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_folnic_1", "skchr_folnic_2", NULL, 2);
    ctx->st->i[0] = sel;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) { p->is_heal = true; p->dmg_type = SH_DMG_HEAL; }

    double rv = sh_kit_resist_value(sh_kit_talent_bb(u, 0, "one_minus_status_resistance", -0.5));
    if (rv > 0.0 && sh_kit_unit_up(u)) sh_kit_apply_status(b, u->slot, u->slot, SH_STATUS_RESIST, 9999.0, rv);

    sv_hook(ctx, SH_HOOK_HEAL, folnic_on_heal, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.50);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
            sv_sp_cost(u, 30.0), sv_init_sp(u, 15.0), sv_dur(u, 25.0), &sb,
            folnic_s1_start, folnic_s1_end, NULL, NULL);
    } else {
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 35.0), sv_init_sp(u, 20.0), sv_dur(u, 25.0), NULL,
            folnic_s2_start, folnic_s2_end, NULL, NULL);
        if (sk) sk->on_attack = folnic_s2_atk;
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 29/65. Click (char_328_cammou) — ver-cammou.js
 * T0: +aspd.
 * S1: +atk. S2: +atk, releases funnel drone locking onto enemy (ramping dmg + stun chance); own hits stun chance.
 * ------------------------------------------------------------------------- */
static void cammou_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) {
        st->i[1] = -1; /* lock slot */
        st->i[2] = 0;  /* done */
        st->f[0] = sh_unit_stats_fast(b, u)->interval;
        st->f[1] = 0.0; /* drone scale */
    }
}

static void cammou_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || st->i[2] || !sh_kit_unit_up(u)) return;
    st->f[0] -= dt;
    if (st->i[1] >= 0 && (!sv_valid_slot(b, st->i[1]) || !b->units[st->i[1]].alive)) {
        st->i[2] = 1;
        st->i[1] = -1;
        return;
    }
    if (st->i[1] < 0) {
        int32_t tgt = -1;
        if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, &tgt) > 0) {
            st->i[1] = tgt;
            st->f[1] = 0.0;
        }
    }
    if (st->i[1] < 0 || st->f[0] > 1e-9) return;
    st->f[0] = sh_unit_stats_fast(b, u)->interval;
    if (st->f[1] <= 0.0) st->f[1] = SH_FUNNEL_INIT_DEFAULT;
    else {
        st->f[1] += SH_FUNNEL_DELTA_DEFAULT;
        if (st->f[1] > SH_FUNNEL_MAX_DEFAULT) st->f[1] = SH_FUNNEL_MAX_DEFAULT;
    }
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, st->f[1]);
    o.is_skill = true;
    sh_kit_deal_damage(b, u->slot, st->i[1], &o);
    double prob = sh_kit_bb(u, "attack@prob", 0.15);
    double stun = sh_kit_bb(u, "attack@stun", 0.5);
    if (prob > 0.0 && stun > 0.0 && b->units[st->i[1]].alive && sh_rng_chance(&b->rng, prob)) {
        sh_kit_apply_status(b, st->i[1], u->slot, SH_STATUS_STUN, stun, 0.0);
    }
}

static void cammou_s2_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    double prob = sh_kit_bb(u, "attack@prob", 0.15);
    double stun = sh_kit_bb(u, "attack@stun", 0.5);
    if (!(prob > 0.0) || !(stun > 0.0)) return;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, &tgt) > 0 &&
        sh_rng_chance(&b->rng, prob)) {
        sh_kit_apply_status(b, tgt, u->slot, SH_STATUS_STUN, stun, 0.0);
    }
}

static bool kit_char_328_cammou(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skcom_atk_up[2]", "skchr_cammou_2", NULL, 2);
    ctx->st->i[0] = sel;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) p->dmg_type = SH_DMG_ARTS;

    ShKitBuffSpec t0 = {0};
    t0.aspd = sh_kit_talent_bb(u, 0, "attack_speed", 12.0);
    t0.persist = true;
    if (t0.aspd != 0.0) sh_kit_add_buff(b, u->slot, u->slot, "cammou:sync", &t0);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.60);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 30.0), sv_init_sp(u, 15.0), sv_dur(u, 25.0), &sb, NULL, NULL, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.55);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 35.0), sv_init_sp(u, 20.0), sv_dur(u, 25.0), &sb,
            cammou_s2_start, NULL, cammou_s2_tick, NULL);
        if (sk) sk->on_attack = cammou_s2_atk;
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 30/65. Leto (char_194_leto) — ver-leto.js
 * T0: while skill active, all Ursus Student ops gain +aspd.
 * S1: +atk, +aspd. S2: +atk, multi-target, no ranged penalty, triggers ready skills on other Ursus Students.
 * ------------------------------------------------------------------------- */
static bool leto_student_filter(const ShBattle *b, const ShUnit *src, const ShUnit *target, void *ud) {
    (void)b; (void)src; (void)ud;
    return sv_is_student(target);
}

static void leto_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) {
        int32_t mt = (int32_t)floor(sh_kit_bb(u, "attack@max_target", 2.0));
        p->max_targets = mt > 1 ? mt : 2;
        p->dmg_mul = 1.0;
    }
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t as = b->ally_slots[i];
        if (as == u->slot) continue;
        ShUnit *a = &b->units[as];
        if (!sh_kit_unit_up(a) || !sv_is_student(a)) continue;
        ShSkillRuntime *ask = sh_kit_skill_rt(rt, as);
        if (ask && ask->charges >= 1 && !ask->active && !(sh_unit_stats_fast(b, a)->flags & SH_FLAG_SILENCE)) {
            sh_skill_rt_cast(ask, b, a);
        }
    }
}

static void leto_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_profile(b, u);
}

static bool kit_char_194_leto(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    int32_t sel = sv_sel_skill(ctx, "skcom_quickattack[3]", "skchr_leto_2", NULL, 2);
    ctx->st->i[0] = sel;

    double aspd = sh_kit_talent_bb(u, 0, "attack_speed", 16.0);
    if (aspd > 0.0) {
        ShKitAuraCfg ac = {0};
        ac.key = "leto:rush";
        ac.target_side = SH_SIDE_ALLY;
        ac.area = SH_AURA_AREA_GLOBAL;
        ac.include_self = true;
        ac.ops_only = true;
        ac.only_while_skill = true;
        ac.spec.aspd = aspd;
        ac.filter_fn = leto_student_filter;
        sh_kit_register_aura(ctx->rt, u->slot, &ac);
    }

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.50);
        sb.aspd = sh_kit_bb(u, "attack_speed", 35.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 30.0), sv_init_sp(u, 15.0), sv_dur(u, 25.0), &sb, NULL, NULL, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.70);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 35.0), sv_init_sp(u, 20.0), sv_dur(u, 25.0), &sb,
            leto_s2_start, leto_s2_end, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 31/65. Diamante (char_499_kaitou) — ver-kaitou.js
 * T0: enemy in apoptosis burst in range -> +atk. Trait: enemy in any burst -> * damage_scale.
 * S1/S2: attacks apply apoptosis elem injury (ratio of dealt) + extra elemental dmg vs apoptosis burst target.
 * ------------------------------------------------------------------------- */
static void kaitou_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) p->max_targets = 2;
}

static void kaitou_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_profile(b, u);
}

static void kaitou_skill_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    int32_t mt = (st && st->i[0] == 2) ? 2 : 1;
    int32_t foes[4];
    int32_t fn = sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, mt, true, false, foes);
    double ep_ratio = sh_kit_bb(u, "attack@ep_damage_ratio", 0.35);
    double ex_scale = sh_kit_bb(u, "attack@extra_ep_damage_scale", 0.60);
    double atk = sh_unit_stats_fast(b, u)->atk;
    for (int32_t i = 0; i < fn; i++) {
        ShUnit *e = &b->units[foes[i]];
        if (!e->alive) continue;
        if (ep_ratio > 0.0) sh_kit_deal_elem(b, u->slot, foes[i], SH_ELEM_APOPTOSIS, atk * ep_ratio, 0.0, SH_DMG_ELEMENTAL, NULL);
        if (ex_scale > 0.0 && e->alive && sv_has_status(b, e, SH_STATUS_APOPTOSIS_BURST)) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ELEMENTAL, ex_scale);
            o.is_skill = true;
            sh_kit_deal_damage(b, u->slot, foes[i], &o);
        }
    }
}

static void kaitou_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !sv_valid_slot(b, hc->target_slot)) return;
    double sc = sh_kit_trait_bb(&b->units[slot], "damage_scale", 1.0);
    if (sc > 1.0 && sv_in_any_burst(b, &b->units[hc->target_slot])) hc->mul *= sc;
}

static void kaitou_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    double warn = sh_kit_talent_bb(u, 0, "atk", 0.15);
    if (!(warn > 0.0)) return;
    bool found = false;
    if (sh_kit_unit_up(u)) {
        int32_t foes[SH_MAX_ENEMIES];
        int32_t fn = sh_kit_enemies_in_range(b, slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
        for (int32_t i = 0; i < fn; i++) {
            if (sv_has_status(b, &b->units[foes[i]], SH_STATUS_APOPTOSIS_BURST)) { found = true; break; }
        }
    }
    ShKitBuffSpec wb = {0};
    wb.atk_pct = warn;
    sh_kit_hold_buff(b, slot, slot, "kaitou:warn", found, &wb);
}

static bool kit_char_499_kaitou(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_kaitou_1", "skchr_kaitou_2", NULL, 2);
    ctx->st->i[0] = sel;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) p->dmg_type = SH_DMG_ARTS;

    sv_hook(ctx, SH_HOOK_HIT, kaitou_on_hit, (void *)(intptr_t)u->slot, 0, false);
    sv_hook(ctx, SH_HOOK_TICK, kaitou_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.50);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 25.0), sv_init_sp(u, 10.0), sv_dur(u, 20.0), &sb, NULL, NULL, NULL, NULL);
        if (sk) sk->on_attack = kaitou_skill_atk;
    } else {
        ShKitBuffSpec sb = {0};
        sb.aspd = sh_kit_bb(u, "attack_speed", 30.0);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 35.0), sv_init_sp(u, 15.0), sv_dur(u, 25.0), &sb,
            kaitou_s2_start, kaitou_s2_end, NULL, NULL);
        if (sk) sk->on_attack = kaitou_skill_atk;
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 32/65. Blue Poison (char_129_bluep) — ver-bluep.js
 * T0: every attack inflicts arts poison DoT (poison_damage/s for duration).
 * MAR-Y module: >= 1 ground enemy in range -> +aspd.
 * S1: instant next-attack atk_scale hitting 2 targets. S2: +atk, hits 3 targets.
 * ------------------------------------------------------------------------- */
static void bluep_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t foes[4];
    int32_t fn = sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_FLYING_FIRST, 2, true, false, foes);
    double sc = sh_kit_bb(u, "atk_scale", 1.80);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
    o.is_skill = true;
    for (int32_t i = 0; i < fn; i++) {
        if (i == 0 && sc > 1.0) {
            o.atk_scale = sc - 1.0;
            sh_kit_deal_damage(b, u->slot, foes[i], &o);
            o.atk_scale = sc;
        } else if (i > 0) {
            sh_kit_deal_damage(b, u->slot, foes[i], &o);
        }
    }
}

static void bluep_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) p->max_targets = 3;
}

static void bluep_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_profile(b, u);
}

static void bluep_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return;
    double dt = (hc && hc->dt > 0.0) ? hc->dt : SH_TICK;

    /* Poison DoT tick every 1s */
    double pdmg = sh_kit_talent_bb(u, 0, "poison_damage", 75.0);
    double pdur = sh_kit_talent_bb(u, 0, "duration", 3.0);
    st->f[0] += dt;
    if (st->f[0] + 1e-9 >= 1.0 && pdmg > 0.0) {
        st->f[0] -= 1.0;
        ShKitDmgOpts po;
        sh_kit_dmg_opts_default(&po, SH_DMG_ARTS, 0.0);
        po.flat_amount = pdmg;
        po.is_dot = true;
        for (int32_t i = 0; i < b->enemy_count; i++) {
            int32_t es = b->enemy_slots[i];
            if (sh_kit_has_buff(b, es, "bluep:poison")) sh_kit_deal_damage(b, slot, es, &po);
        }
    }

    /* Apply poison tag on attacks */
    if (sh_kit_unit_up(u) && u->stat_attacks > st->i[1]) {
        st->i[1] = u->stat_attacks;
        if (pdmg > 0.0 && pdur > 0.0) {
            int32_t mt = (st->i[0] == 2 && sh_kit_skill_active(sh_kit_runtime_for_battle(b), slot)) ? 3 : 1;
            int32_t foes[4];
            int32_t fn = sh_kit_pick_n_targets(b, slot, NULL, 0, SH_SORT_FLYING_FIRST, mt, true, false, foes);
            ShKitBuffSpec pb = {0};
            pb.refresh = SH_REFRESH_EXTEND;
            for (int32_t i = 0; i < fn; i++) sh_kit_add_timed_buff(b, foes[i], slot, "bluep:poison", pdur, &pb);
        }
    }
}

static bool kit_char_129_bluep(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_bluep_1", "skchr_bluep_2", NULL, 2);
    ctx->st->i[0] = sel;
    ctx->st->i[1] = u->stat_attacks;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) { p->can_hit_fly = true; p->priority = SH_PRIO_FLY; }

    double ground_aspd = sh_kit_module_bb(u, "attack_speed", 0.0);
    if (ground_aspd > 0.0) {
        ShTraitModSpec tm = { .kind = SH_TRAIT_MOD_GROUND_ASPD, .value = ground_aspd, .count = 1 };
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }

    sv_hook(ctx, SH_HOOK_TICK, bluep_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            sv_sp_cost(u, 3.0), sv_init_sp(u, 0.0), true, NULL, bluep_s1_atk, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.30);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 40.0), sv_init_sp(u, 20.0), sv_dur(u, 30.0), &sb,
            bluep_s2_start, bluep_s2_end, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 33/65. Greyy the Lightningbearer (char_1027_greyy2) — ver-greyy2.js
 * T0: on hit prob sluggish.
 * S1: +atk, +aspd. S2: charges, launches lightning ball pulsing AoE arts + prob sluggish.
 * ------------------------------------------------------------------------- */
static void greyy2_ball_pulse(ShBattle *b, int32_t caster_slot, double x, double y,
                              double radius, int32_t pulse_idx, void *ud) {
    (void)pulse_idx; (void)ud;
    if (!b || !sv_valid_slot(b, caster_slot)) return;
    ShUnit *u = &b->units[caster_slot];
    double scale = sh_kit_bb(u, "atk_scale", 1.10);
    double prob = sh_kit_bb(u, "prob", 0.45);
    double slow = sh_kit_bb(u, "sluggish", 1.2);
    double atk = sh_unit_stats_fast(b, u)->atk;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_radius(b, caster_slot, x, y, radius, true, false, false, foes, SH_MAX_ENEMIES);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 0.0);
    o.flat_amount = atk * scale;
    o.is_skill = true;
    for (int32_t i = 0; i < fn; i++) {
        sh_kit_deal_damage(b, caster_slot, foes[i], &o);
        if (b->units[foes[i]].alive && slow > 0.0 && sh_rng_chance(&b->rng, prob)) {
            sh_kit_apply_status(b, foes[i], caster_slot, SH_STATUS_SLUGGISH, slow, 0.0);
        }
    }
}

static void greyy2_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    int32_t aim = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, &aim) <= 0) return;
    double x = b->units[aim].x, y = b->units[aim].y;
    double iv = sh_kit_bb(u, "interval", 1.5);
    double dur = sh_kit_bb(u, "projectile_delay_time", 8.0);
    /* Immediate pulse + zone */
    greyy2_ball_pulse(b, u->slot, x, y, 1.0, 0, NULL);
    if (dur > 0.0) {
        ShKitZoneCfg zc = {0};
        zc.x = x;
        zc.y = y;
        zc.radius = 1.0;
        zc.duration = dur;
        zc.interval = iv > 0.05 ? iv : 1.5;
        zc.stop_on_caster_death = false;
        zc.on_pulse = greyy2_ball_pulse;
        sh_kit_register_zone(sh_kit_runtime_for_battle(b), u->slot, &zc);
    }
}

static void greyy2_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || !sh_kit_unit_up(u) || u->stat_attacks <= st->i[1]) return;
    st->i[1] = u->stat_attacks;
    double p = sh_kit_talent_bb(u, 0, "attack@prob", 0.35);
    double d = sh_kit_talent_bb(u, 0, "attack@sluggish", 1.0);
    if (p > 0.0 && d > 0.0 && sh_rng_chance(&b->rng, p)) {
        int32_t tgt = -1;
        if (sh_kit_pick_n_targets(b, slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, &tgt) > 0) {
            sh_kit_apply_status(b, tgt, slot, SH_STATUS_SLUGGISH, d, 0.0);
        }
    }
}

static bool kit_char_1027_greyy2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skcom_quickattack[3]", "skchr_greyy2_2", NULL, 2);
    ctx->st->i[0] = sel;
    ctx->st->i[1] = u->stat_attacks;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) { p->ground_only = true; p->can_hit_fly = false; if (!(p->splash_radius > 0.0)) p->splash_radius = 0.9; }

    sv_hook(ctx, SH_HOOK_TICK, greyy2_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.50);
        sb.aspd = sh_kit_bb(u, "attack_speed", 35.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 30.0), sv_init_sp(u, 15.0), sv_dur(u, 25.0), &sb, NULL, NULL, NULL, NULL);
    } else {
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 18.0), sv_init_sp(u, 9.0), sv_max_charges(u, 2), false,
            greyy2_s2_start, NULL, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 34/65. Taraxa (char_4222_taraxa) — ver-taraxa.js
 * T0: airborne allies in range gain Protect (damage_resistance) & +block_cnt.
 * S1: liftoff+blockFly, shorter BAT, random injured heal.
 * S2: liftoff+blockFly, +atk, heals primary + airborne ally, splash heals neighbors.
 * ------------------------------------------------------------------------- */
static void taraxa_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    ShUnitBase *ub = sv_base_mut(b, u);
    SvUnitAux *aux = sv_aux_get(b, u, true);
    if (ub && aux) {
        aux->saved_bat = ub->bat;
        aux->has_saved_bat = true;
        double nb = sh_kit_bb(u, "attack@base_attack_time", 0.8);
        if (nb > 0.0) { ub->bat = nb; sh_unit_mark_dirty(u); }
    }
    sv_release_blocked(b, u);
}

static void taraxa_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    ShUnitBase *ub = sv_base_mut(b, u);
    SvUnitAux *aux = sv_aux_get(b, u, false);
    if (ub && aux && aux->has_saved_bat) {
        ub->bat = aux->saved_bat;
        aux->has_saved_bat = false;
        sh_unit_mark_dirty(u);
    }
    sv_release_blocked(b, u);
}

static void taraxa_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_release_blocked(b, u);
}

static void taraxa_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_release_blocked(b, u);
}

static void taraxa_s2_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    double scale2 = sh_kit_bb(u, "attack@heal_scale_2", 0.50);
    int32_t sp_n = (int32_t)floor(sh_kit_bb(u, "attack@splash_num", 2.0));
    if (!(scale2 > 0.0) || sp_n <= 0) return;
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, false, allies, SH_MAX_ALLIES);
    if (an <= 0) return;
    sh_kit_sort_targets(b, u->slot, allies, an, SH_SORT_LOWEST_HP_RATIO);
    int32_t primary = allies[0];
    double amt = sh_unit_stats_fast(b, u)->atk * scale2;
    int32_t near[SH_MAX_ALLIES];
    int32_t nn = 0;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t as = b->ally_slots[i];
        if (as == primary || !sh_kit_unit_up(&b->units[as]) || b->units[as].kind == SH_KIND_DEVICE) continue;
        if (sh_kit_cheb_dist(&b->units[primary], &b->units[as]) <= 1) near[nn++] = as;
    }
    sh_kit_sort_targets(b, u->slot, near, nn, SH_SORT_LOWEST_HP_RATIO);
    for (int32_t i = 0; i < nn && i < sp_n; i++) {
        sh_kit_heal(b, u->slot, near[i], amt, false, 0.0, false);
    }
}

static void taraxa_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return;
    double dt = (hc && hc->dt > 0.0) ? hc->dt : SH_TICK;
    st->f[0] += dt;
    if (st->f[0] + 1e-9 < 0.25) return;
    st->f[0] = 0.0;
    if (!sh_kit_unit_up(u)) return;
    double res = sh_kit_talent_bb(u, 0, "damage_resistance", 0.15);
    double blk = sh_kit_talent_bb(u, 0, "block_cnt", 1.0);
    if (!(res > 0.0) && !(blk > 0.0)) return;
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, slot, NULL, 0, false, false, allies, SH_MAX_ALLIES);
    for (int32_t i = 0; i < an; i++) {
        if (!sv_is_airborne(b, &b->units[allies[i]])) continue;
        if (res > 0.0) sh_kit_apply_protect(b, allies[i], res, 0.5, slot);
        if (blk > 0.0) {
            ShKitBuffSpec bb = {0};
            bb.block_cnt = blk;
            sh_kit_add_timed_buff(b, allies[i], slot, "taraxa:block", 0.5, &bb);
        }
    }
}

static bool kit_char_4222_taraxa(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_taraxa_1", "skchr_taraxa_2", NULL, 2);
    ctx->st->i[0] = sel;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) { p->is_heal = true; p->dmg_type = SH_DMG_HEAL; }

    sv_hook(ctx, SH_HOOK_TICK, taraxa_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.flags = SH_FLAG_LIFTOFF | SH_FLAG_BLOCK_FLY;
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
            sv_sp_cost(u, 25.0), sv_init_sp(u, 10.0), sv_dur(u, 18.0), &sb,
            taraxa_s1_start, taraxa_s1_end, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.flags = SH_FLAG_LIFTOFF | SH_FLAG_BLOCK_FLY;
        sb.atk_pct = sh_kit_bb(u, "attack@atk", 0.45);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
            sv_sp_cost(u, 35.0), sv_init_sp(u, 15.0), sv_dur(u, 25.0), &sb,
            taraxa_s2_start, taraxa_s2_end, NULL, NULL);
        if (sk) sk->on_attack = taraxa_s2_atk;
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 35/65. Roberta (char_484_robrta) — ver-robrta.js
 * T0: deploys Stylers (stock cap = cnt + trait cnt) giving +def and 2-hit barrier to melee ally ahead.
 * S1: +atk, +def. S2: +block, +def, noAttack, recharges and deploys device on end.
 * ------------------------------------------------------------------------- */
static void robrta_place_device(ShBattle *b, ShUnit *u) {
    if (!b || !u || !sh_kit_unit_up(u)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShOpKitState *st = sh_kit_state(rt, u->slot);
    if (!st || st->i[1] <= 0) return; /* stock */
    if (sh_kit_count_tokens(rt, u->slot, SH_TOK_INERT_MARKER) >= 3) return;
    int32_t tr = -1, tc = -1;
    if (!sh_kit_free_tile_around(b, u, false, false, &tr, &tc)) return;
    ShTokenSpec spec;
    sh_token_spec_init(&spec, SH_TOK_INERT_MARKER);
    spec.untargetable = true;
    spec.leaves_with_owner = true;
    spec.life_sec = 25.0;
    int32_t dslot = sh_kit_spawn_token(rt, u->slot, "token_10018_robrta_mach", tr, tc, (ShDir)u->dir, &spec);
    if (dslot >= 0) {
        st->i[1]--;
        /* Buff Roberta herself (or melee ally facing device) with +DEF and 2-hit barrier */
        ShKitBuffSpec db = {0};
        db.def_pct = 0.25;
        sh_kit_add_timed_buff(b, u->slot, dslot, "robrta:def", 25.0, &db);
        sh_kit_add_barrier(b, u->slot, dslot, "robrta:shield", 2, 25.0, 0);
    }
}

static void robrta_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) p->no_attack = true;
}

static void robrta_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_profile(b, u);
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st && sh_kit_unit_up(u)) {
        int32_t add = (int32_t)floor(sh_kit_bb(u, "robrta_s_2[recharge].cnt", 1.0));
        st->i[1] += (add > 0 ? add : 1);
        if (st->i[1] > st->i[2]) st->i[1] = st->i[2];
        robrta_place_device(b, u);
    }
}

static void robrta_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !sv_valid_slot(b, slot)) return;
    ShOpKitState *st = sh_kit_state(sh_kit_runtime_for_battle(b), slot);
    if (st) st->i[1] = st->i[2];
    robrta_place_device(b, &b->units[slot]);
}

static bool kit_char_484_robrta(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_robrta_1", "skchr_robrta_2", NULL, 2);
    int32_t cap = (int32_t)floor(sh_kit_talent_bb(u, 0, "cnt", 3.0) + sh_kit_trait_bb(u, "cnt", 0.0));
    if (cap < 1) cap = 1;
    ctx->st->i[0] = sel;
    ctx->st->i[1] = cap;
    ctx->st->i[2] = cap;

    sv_hook(ctx, SH_HOOK_DEPLOY, robrta_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    if (sh_kit_unit_up(u)) robrta_place_device(b, u);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.45);
        sb.def_pct = sh_kit_bb(u, "def", 0.65);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 30.0), sv_init_sp(u, 15.0), sv_dur(u, 25.0), &sb, NULL, NULL, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.block_cnt = sh_kit_bb(u, "block_cnt", 1.0);
        sb.def_pct = sh_kit_bb(u, "def", 1.00);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 25.0), sv_init_sp(u, 12.0), sv_dur(u, 15.0), &sb,
            robrta_s2_start, robrta_s2_end, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 36/65. Mr. Nothing (char_455_nothin) — ver-nothin.js
 * T0: no attack for delay -> next attack atk_scale + stun.
 * S1: passive +block_cnt; auto-casts when HP < max_hp_ratio (noAttack, noBlock, taunt, hpRegenRatio).
 * S2: toggle +atk + random branch (0=ASPD slow on hit, 1=+aspd, 2=+dodgePhys & +block).
 * ------------------------------------------------------------------------- */
static void nothin_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) p->no_attack = true;
    sv_release_blocked(b, u);
}

static void nothin_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_profile(b, u);
}

static void nothin_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    int32_t roll = sh_rng_int(&b->rng, 3);
    if (st) st->i[1] = roll;
    if (roll == 1) {
        ShKitBuffSpec rb = {0};
        rb.aspd = sh_kit_bb(u, "attack_speed", 40.0);
        sh_kit_add_buff(b, u->slot, u->slot, "nothin:branch", &rb);
    } else if (roll == 2) {
        ShKitBuffSpec rb = {0};
        rb.dodge_phys = sh_kit_bb(u, "prob", 0.40);
        rb.block_cnt = sh_kit_bb(u, "block_cnt", 1.0);
        sh_kit_add_buff(b, u->slot, u->slot, "nothin:branch", &rb);
    }
}

static void nothin_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) st->i[1] = -1;
    sh_kit_remove_buff_tag(b, u->slot, "nothin:branch");
}

static void nothin_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShOpKitState *st = sh_kit_state(rt, slot);
    if (!st || !sh_kit_unit_up(u)) return;

    /* S1 low-HP auto trigger */
    if (st->i[0] == 1) {
        ShSkillRuntime *sk = sh_kit_skill_rt(rt, slot);
        double ratio = sh_kit_bb(u, "max_hp_ratio", 0.50);
        if (sk && !sk->active && sk->charges >= 1 && ratio > 0.0 && sv_hp_ratio(b, u) < ratio - 1e-9) {
            sh_skill_rt_cast(sk, b, u);
        }
    }

    /* Ambush & S2 branch 0 slow on attack */
    if (u->stat_attacks > st->i[2]) {
        st->i[2] = u->stat_attacks;
        double delay = sh_kit_talent_bb(u, 0, "delay", 5.0);
        int32_t tgt = -1;
        if (sh_kit_pick_n_targets(b, slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, &tgt) > 0) {
            if (delay > 0.0 && (b->time - st->f[0] >= delay - 1e-9)) {
                double sc = sh_kit_talent_bb(u, 0, "atk_scale", 1.80);
                double stun = sh_kit_talent_bb(u, 0, "stun", 2.0);
                if (sc > 1.0) {
                    ShKitDmgOpts o;
                    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc - 1.0);
                    o.is_talent = true;
                    sh_kit_deal_damage(b, slot, tgt, &o);
                }
                if (stun > 0.0 && b->units[tgt].alive) sh_kit_apply_status(b, tgt, slot, SH_STATUS_STUN, stun, 0.0);
            }
            if (st->i[0] == 2 && st->i[1] == 0 && sh_kit_skill_active(rt, slot) && b->units[tgt].alive) {
                double sd = sh_kit_bb(u, "nothin_s_2[a][attack_speed_down].attack_speed", -40.0);
                double dur = sh_kit_bb(u, "nothin_s_2[a][attack_speed_down].duration", 3.0);
                if (sd != 0.0 && dur > 0.0) {
                    ShKitBuffSpec sb = {0};
                    sb.aspd = sd;
                    sh_kit_add_timed_buff(b, tgt, slot, "nothin:slow", dur, &sb);
                }
            }
        }
        st->f[0] = b->time;
    }
}

static bool kit_char_455_nothin(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_nothin_1", "skchr_nothin_2", NULL, 2);
    ctx->st->i[0] = sel;
    ctx->st->i[1] = -1;
    ctx->st->i[2] = u->stat_attacks;
    ctx->st->f[0] = b->time;

    sv_hook(ctx, SH_HOOK_TICK, nothin_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        double blk = sh_kit_bb(u, "block_cnt", 1.0);
        if (blk != 0.0) {
            ShKitBuffSpec pb = {0};
            pb.block_cnt = blk;
            pb.persist = true;
            sh_kit_add_buff(b, u->slot, u->slot, "nothin:block", &pb);
        }
        ShKitBuffSpec sb = {0};
        sb.flags = SH_FLAG_NO_BLOCK;
        sb.taunt = sh_kit_bb(u, "taunt_level", -1.0);
        sb.hp_regen_ratio = sh_kit_bb(u, "hp_recovery_per_sec_by_max_hp_ratio", 0.08);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_NEVER, SH_SP_TIME,
            sv_sp_cost(u, 20.0), sv_init_sp(u, 10.0), sv_dur(u, 10.0), &sb,
            nothin_s1_start, nothin_s1_end, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.65);
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 12.0), sv_init_sp(u, 6.0), 0.0, &sb,
            nothin_s2_start, nothin_s2_end, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 37/65. Poncirus (char_488_buildr) — ver-buildr.js
 * T0: after `interval` s deployed -> +max_hp. Module trait: blocking -> +atk/+def.
 * S1: instant SP_FULL +cost DP.
 * S2: 1st cast timed duration +atk/+def + DP; 2nd+ cast infinite toggle + enhanced atk/def + periodic DP.
 * ------------------------------------------------------------------------- */
static void buildr_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sh_kit_add_dp(b, u->slot, sh_kit_bb(u, "cost", 12.0));
}

static void buildr_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    sh_kit_add_dp(b, u->slot, sh_kit_bb(u, "cost", 9.0));
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return;
    st->i[1]++; /* cast count */
    bool second = (st->i[1] >= 2);
    ShKitBuffSpec sb = {0};
    sb.atk_pct = second ? sh_kit_bb(u, "buildr_s_2[b].atk", 0.55) : sh_kit_bb(u, "atk", 0.35);
    sb.def_pct = second ? sh_kit_bb(u, "buildr_s_2[b].def", 0.55) : sh_kit_bb(u, "def", 0.35);
    sh_kit_add_buff(b, u->slot, u->slot, "buildr:s2", &sb);
    st->f[0] = second ? INFINITY : sv_dur(u, 15.0);
    st->f[1] = 0.0;
    if (sk) sk->time_left = st->f[0];
}

static void buildr_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return;
    if (isfinite(st->f[0])) {
        st->f[0] -= dt;
        if (st->f[0] <= 1e-9 && sk) {
            sh_skill_rt_end(sk, b, u, SH_SK_END_DURATION);
            return;
        }
    }
    if (st->i[1] >= 2) {
        double iv = sh_kit_bb(u, "buildr_s_2[b].interval", 6.0);
        double per = sh_kit_bb(u, "buildr_s_2[b].cost", 3.0);
        if (iv > 0.0 && per > 0.0) {
            st->f[1] += dt;
            int32_t guard = 0;
            while (st->f[1] + 1e-9 >= iv && guard++ < 8) {
                st->f[1] -= iv;
                sh_kit_add_dp(b, u->slot, per);
            }
        }
    }
}

static void buildr_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sh_kit_remove_buff_tag(b, u->slot, "buildr:s2");
}

static void buildr_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot) return;
    ShOpKitState *st = sh_kit_state(sh_kit_runtime_for_battle(b), slot);
    if (st) { st->i[1] = 0; st->i[2] = 0; }
    sh_kit_remove_buff_tag(b, slot, "buildr:hp");
}

static void buildr_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return;
    bool up = sh_kit_unit_up(u);

    double ta = sh_kit_trait_bb(u, "atk", 0.0), td = sh_kit_trait_bb(u, "def", 0.0);
    if (ta != 0.0 || td != 0.0) {
        ShKitBuffSpec bb = {0};
        bb.atk_pct = ta;
        bb.def_pct = td;
        sh_kit_hold_buff(b, slot, slot, "buildr:block", up && u->blocking_count > 0, &bb);
    }

    double hp = sh_kit_talent_bb(u, 0, "max_hp", 0.16);
    double wait = sh_kit_talent_bb(u, 0, "interval", 30.0);
    if (up && hp > 0.0 && wait > 0.0 && !st->i[2] && (b->time - u->deployed_at >= wait - 1e-9)) {
        st->i[2] = 1;
        ShKitBuffSpec hb = {0};
        hb.hp_pct = hp;
        sh_kit_add_buff(b, slot, slot, "buildr:hp", &hb);
    }
}

static bool kit_char_488_buildr(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    int32_t sel = sv_sel_skill(ctx, "skcom_charge_cost[3]", "skchr_buildr_2", NULL, 2);
    ctx->st->i[0] = sel;
    ctx->st->i[1] = 0;
    ctx->st->i[2] = 0;

    sv_hook(ctx, SH_HOOK_DEPLOY, buildr_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    sv_hook(ctx, SH_HOOK_TICK, buildr_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            sv_sp_cost(u, 35.0), sv_init_sp(u, 15.0), false, buildr_s1_start, NULL, NULL);
    } else {
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            sv_sp_cost(u, 35.0), sv_init_sp(u, 20.0), 0.0, NULL,
            buildr_s2_start, buildr_s2_end, buildr_s2_tick, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 38/65. Jackie (char_347_jaksel) — ver-jaksel.js
 * T0: +dodgePhys (separate from module dodgePhys), on phys dodge +aspd for duration.
 * S1: charges atk_scale. S2: noAttack, +dodgePhys, on phys dodge counter-attack (interval-gated).
 * ------------------------------------------------------------------------- */
static void jaksel_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    double ex = sh_kit_bb(u, "atk_scale", 2.00) - 1.0;
    if (!(ex > 0.0)) return;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, &tgt) > 0) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, ex);
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, tgt, &o);
    }
}

static void jaksel_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) p->no_attack = true;
}

static void jaksel_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_profile(b, u);
}

static void jaksel_on_dodge(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->target_slot != slot || !hc->cancelled || hc->dmg_type != SH_DMG_PHYS) return;
    ShUnit *u = &b->units[slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShOpKitState *st = sh_kit_state(rt, slot);
    if (!st) return;

    double aspd = sh_kit_talent_bb(u, 0, "charge_atk_speed_on_evade.attack_speed", 25.0);
    double dur = sh_kit_talent_bb(u, 0, "charge_atk_speed_on_evade.duration", 6.0);
    if (aspd > 0.0 && dur > 0.0) {
        ShKitBuffSpec ab = {0};
        ab.aspd = aspd;
        sh_kit_add_timed_buff(b, slot, slot, "jaksel:evadeAspd", dur, &ab);
    }

    if (st->i[0] == 2 && sh_kit_skill_active(rt, slot) && sv_unit_can_act(b, u)) {
        if (b->time + 1e-9 < st->f[0]) return;
        double ratio = sh_kit_bb(u, "base_attack_time", 0.5);
        st->f[0] = b->time + (ratio > 0.0 ? ratio * sh_unit_stats_fast(b, u)->interval : 0.0);
        int32_t tgt = -1;
        if (sv_valid_slot(b, hc->source_slot) && b->units[hc->source_slot].side == SH_SIDE_ENEMY &&
            b->units[hc->source_slot].alive) {
            tgt = hc->source_slot;
        } else {
            int32_t best = -1;
            int32_t best_d = 999999;
            for (int32_t i = 0; i < b->enemy_count; i++) {
                int32_t es = b->enemy_slots[i];
                if (!b->units[es].alive) continue;
                int32_t d = sh_kit_cheb_dist(u, &b->units[es]);
                if (d < best_d || (d == best_d && best >= 0 && b->units[es].id < b->units[best].id)) {
                    best_d = d;
                    best = es;
                }
            }
            tgt = best;
        }
        double sc = sh_kit_bb(u, "attack@atk_scale", 2.00);
        if (tgt >= 0 && sc > 0.0) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
            o.is_skill = true;
            sh_kit_deal_damage(b, slot, tgt, &o);
        }
    }
}

static bool kit_char_347_jaksel(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_jaksel_1", "skchr_jaksel_2", NULL, 2);
    ctx->st->i[0] = sel;
    ctx->st->f[0] = 0.0;

    double tp = sh_kit_talent_bb(u, 0, "prob", 0.25);
    if (tp > 0.0) {
        ShKitBuffSpec tb = {0};
        tb.dodge_phys = tp;
        tb.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "jaksel:talentDodge", &tb);
    }
    double mp = sh_kit_trait_bb(u, "prob", 0.0);
    if (mp > 0.0) {
        ShKitBuffSpec mb = {0};
        mb.dodge_phys = mp;
        mb.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "jaksel:moduleDodge", &mb);
    }
    sv_hook(ctx, SH_HOOK_DODGE, jaksel_on_dodge, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            sv_sp_cost(u, 4.0), sv_init_sp(u, 0.0), sv_max_charges(u, 2), true,
            NULL, NULL, jaksel_s1_atk, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.dodge_phys = sh_kit_bb(u, "jaksel_skill_2[evade].prob", 0.50);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 25.0), sv_init_sp(u, 15.0), sv_dur(u, 20.0), &sb,
            jaksel_s2_start, jaksel_s2_end, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 39/65. Frostleaf (char_193_frostl) — ver-frostl.js
 * T0: wider range + slightly longer BAT. LOR-X trait: bonus arts hit (atk_scale_m).
 * S1: charges atk_scale + slow. S2: +aspd, onHit slow + prob bind.
 * ------------------------------------------------------------------------- */
static void frostl_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, &tgt) <= 0) return;
    double ex = sh_kit_bb(u, "atk_scale", 1.70) - 1.0;
    if (ex > 0.0) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, ex);
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, tgt, &o);
    }
    double ms = fabs(sh_kit_bb(u, "move_speed", -0.45));
    double dur = sh_kit_bb(u, "duration", 3.0);
    if (b->units[tgt].alive && ms > 0.0 && dur > 0.0) sh_kit_apply_status(b, tgt, u->slot, SH_STATUS_SLOW, dur, ms);
}

static void frostl_s2_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, &tgt) <= 0) return;
    if (!b->units[tgt].alive) return;
    double ms = fabs(sh_kit_bb(u, "move_speed", -0.50));
    double bdur = sh_kit_bb(u, "debuff", 3.0);
    if (ms > 0.0 && bdur > 0.0) sh_kit_apply_status(b, tgt, u->slot, SH_STATUS_SLOW, bdur, ms);
    double prob = sh_kit_bb(u, "prob", 0.35);
    if (bdur > 0.0 && prob > 0.0 && sh_rng_chance(&b->rng, prob)) {
        sh_kit_apply_status(b, tgt, u->slot, SH_STATUS_BIND, bdur, 0.0);
    }
}

static bool kit_char_193_frostl(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_frostl_1", "skchr_frostl_2", NULL, 2);
    ctx->st->i[0] = sel;

    const ShUnitBase *ub = sh_unit_base_ro(b, u);
    double d_bat = sh_kit_talent_bb(u, 0, "base_attack_time", 0.15);
    if (d_bat != 0.0) {
        ShKitBuffSpec bb = {0};
        bb.bat_pct = sh_kit_bat_mod(d_bat, ub ? ub->bat : 1.3, false);
        bb.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "frostl:bat", &bb);
    }
    double lor_m = sh_kit_trait_bb(u, "atk_scale_m", 0.0);
    if (lor_m > 0.0) sh_kit_install_lord_arts_addition(ctx->rt, u->slot, lor_m);

    if (sel == 1) {
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            sv_sp_cost(u, 4.0), sv_init_sp(u, 0.0), sv_max_charges(u, 2), true,
            NULL, NULL, frostl_s1_atk, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.aspd = sh_kit_bb(u, "attack_speed", 45.0);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 32.0), sv_init_sp(u, 16.0), sv_dur(u, 25.0), &sb, NULL, NULL, NULL, NULL);
        if (sk) sk->on_attack = frostl_s2_atk;
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 40/65. Bison (char_325_bison) — ver-bison.js
 * T0: self +defFlat and Pioneer/Guard op directly behind +defFlat.
 * Module: blocking -> +defPct.
 * S1: +def. S2: noAttack, +def, +taunt, nearby allies +defPct aura.
 * ------------------------------------------------------------------------- */
static bool bison_behind_filter(const ShBattle *b, const ShUnit *src, const ShUnit *target, void *ud) {
    (void)b; (void)ud;
    if (!src || !target || target == src || !sv_is_pioneer_or_guard(target)) return false;
    int32_t rr = 0, rc = 0;
    sh_rotate_offset(0, -1, (ShDir)src->dir, &rr, &rc);
    return target->tile_r == src->tile_r + rr && target->tile_c == src->tile_c + rc;
}

static bool bison_s2_ally_filter(const ShBattle *b, const ShUnit *src, const ShUnit *target, void *ud) {
    (void)b; (void)ud;
    return target && target != src && target->kind != SH_KIND_DEVICE &&
           sh_kit_cheb_dist(src, target) <= 1;
}

static void bison_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) p->no_attack = true;
}

static void bison_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_profile(b, u);
}

static void bison_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    double mp = sh_kit_trait_bb(u, "def", 0.0);
    if (mp != 0.0) {
        ShKitBuffSpec mb = {0};
        mb.def_pct = mp;
        sh_kit_hold_buff(b, slot, slot, "bison:module", sh_kit_unit_up(u) && u->blocking_count > 0, &mb);
    }
}

static bool kit_char_325_bison(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skcom_def_up[3]", "skchr_bison_2", NULL, 2);
    ctx->st->i[0] = sel;

    double flat = sh_kit_talent_bb(u, 0, "def", 70.0);
    if (flat != 0.0) {
        ShKitBuffSpec sb = {0};
        sb.def_flat = flat;
        sh_kit_add_buff(b, u->slot, u->slot, "bison:self", &sb);

        ShKitAuraCfg ac = {0};
        ac.key = "bison:behind";
        ac.target_side = SH_SIDE_ALLY;
        ac.area = SH_AURA_AREA_GLOBAL;
        ac.include_self = false;
        ac.ops_only = true;
        ac.strongest_only = true;
        ac.spec.def_flat = flat;
        ac.spec.value = fabs(flat) + 1.0;
        ac.filter_fn = bison_behind_filter;
        sh_kit_register_aura(ctx->rt, u->slot, &ac);
    }

    sv_hook(ctx, SH_HOOK_TICK, bison_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.def_pct = sh_kit_bb(u, "def", 0.80);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 30.0), sv_init_sp(u, 15.0), sv_dur(u, 30.0), &sb, NULL, NULL, NULL, NULL);
    } else {
        double ap = sh_kit_bb(u, "bison_s_2[ally].def", 0.50);
        if (ap != 0.0) {
            ShKitAuraCfg ac = {0};
            ac.key = "bison:s2";
            ac.target_side = SH_SIDE_ALLY;
            ac.area = SH_AURA_AREA_GLOBAL;
            ac.include_self = false;
            ac.only_while_skill = true;
            ac.strongest_only = true;
            ac.spec.def_pct = ap;
            ac.spec.value = fabs(ap) + 1.0;
            ac.filter_fn = bison_s2_ally_filter;
            sh_kit_register_aura(ctx->rt, u->slot, &ac);
        }
        ShKitBuffSpec sb = {0};
        sb.def_pct = sh_kit_bb(u, "bison_s_2[self].def", 1.00);
        sb.taunt = sh_kit_bb(u, "bison_s_2[self].taunt_level", 1.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 35.0), sv_init_sp(u, 20.0), sv_dur(u, 30.0), &sb,
            bison_s2_start, bison_s2_end, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 41/65. Liesel (char_4031_liesel) — ver-liesel.js
 * T0: when splash hits >= min_target_cnt (3) enemies -> dmg * damage_scale.
 * S1: charges atk_scale with expanded splash (1.7).
 * S2: instant AoE strike on max_target_cnt targets with splash 1.7 + 1/s arts DoT.
 * ------------------------------------------------------------------------- */
static void liesel_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, &tgt) <= 0) return;
    double sc = sh_kit_bb(u, "atk_scale", 1.90);
    double boost = sh_kit_talent_bb(u, 0, "damage_scale", 1.15);
    int32_t min_n = (int32_t)floor(sh_kit_talent_bb(u, 0, "min_target_cnt", 3.0));
    int32_t cl[SH_MAX_ENEMIES];
    int32_t cn = sh_kit_enemies_in_radius(b, u->slot, b->units[tgt].x, b->units[tgt].y, 1.7, true, false, false, cl, SH_MAX_ENEMIES);
    double mul = (cn >= min_n && boost > 1.0) ? boost : 1.0;
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc * mul);
    o.is_skill = true;
    for (int32_t i = 0; i < cn; i++) sh_kit_deal_damage(b, u->slot, cl[i], &o);
}

static void liesel_s2_dot_cb(ShBattle *b, uint32_t sched_id, int32_t fire_count, void *ud) {
    (void)sched_id; (void)fire_count;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!sh_kit_unit_up(u)) return;
    SvUnitAux *aux = sv_aux_get(b, u, false);
    if (!aux || aux->af[0] <= 0.0) return;
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 0.0);
    o.flat_amount = aux->af[0];
    o.is_skill = true;
    o.is_dot = true;
    for (int32_t i = 0; i < aux->id_count; i++) {
        for (int32_t j = 0; j < b->enemy_count; j++) {
            int32_t es = b->enemy_slots[j];
            if (b->units[es].id == aux->ids[i] && b->units[es].alive) {
                sh_kit_deal_damage(b, slot, es, &o);
                break;
            }
        }
    }
}

static void liesel_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    double scale = sh_kit_bb(u, "atk_scale", 2.10);
    int32_t mt = (int32_t)floor(sh_kit_bb(u, "max_target_cnt", 2.0));
    if (mt < 1) mt = 1;
    if (mt > 8) mt = 8;
    double boost = sh_kit_talent_bb(u, 0, "damage_scale", 1.15);
    int32_t min_n = (int32_t)floor(sh_kit_talent_bb(u, 0, "min_target_cnt", 3.0));
    int32_t targets[8];
    int32_t tn = sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, mt, true, false, targets);
    SvUnitAux *aux = sv_aux_get(b, u, true);
    if (aux) aux->id_count = 0;

    for (int32_t i = 0; i < tn; i++) {
        ShUnit *e = &b->units[targets[i]];
        if (!e->alive) continue;
        int32_t cl[SH_MAX_ENEMIES];
        int32_t cn = sh_kit_enemies_in_radius(b, u->slot, e->x, e->y, 1.7, true, false, false, cl, SH_MAX_ENEMIES);
        double mul = (cn >= min_n && boost > 1.0) ? boost : 1.0;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, scale * mul);
        o.is_skill = true;
        for (int32_t k = 0; k < cn; k++) {
            sh_kit_deal_damage(b, u->slot, cl[k], &o);
            if (aux && aux->id_count < SV_SEEN_CAP) {
                int32_t eid = b->units[cl[k]].id;
                bool dup = false;
                for (int32_t m = 0; m < aux->id_count; m++) if (aux->ids[m] == eid) { dup = true; break; }
                if (!dup) aux->ids[aux->id_count++] = eid;
            }
        }
    }

    double dot_scale = sh_kit_bb(u, "liesel_s_2[dot].atk_scale", 0.40);
    int32_t dot_dur = (int32_t)lround(sh_kit_bb(u, "liesel_s_2[dot].duration", 4.0));
    if (aux && b->hooks && dot_scale > 0.0 && dot_dur > 0 && aux->id_count > 0) {
        aux->af[0] = sh_unit_stats_fast(b, u)->atk * dot_scale;
        for (int32_t t = 1; t <= dot_dur && t <= 12; t++) {
            sh_sched_after(b->hooks, b->time, (double)t, liesel_s2_dot_cb,
                           (void *)(intptr_t)u->slot, u->slot, false);
        }
    }
}

static bool kit_char_4031_liesel(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_liesel_1", "skchr_liesel_2", NULL, 2);
    ctx->st->i[0] = sel;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) { p->dmg_type = SH_DMG_ARTS; if (!(p->splash_radius > 0.0)) p->splash_radius = 1.1; }

    if (sel == 1) {
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 8.0), sv_init_sp(u, 0.0), sv_max_charges(u, 2), true,
            NULL, NULL, liesel_s1_atk, NULL);
    } else {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 22.0), sv_init_sp(u, 10.0), false, liesel_s2_start, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 42/65. Contrail (char_4165_ctrail) — ver-ctrail.js
 * T0: grounded -> +def; airborne -> atk_scale multiplier.
 * S1: ON_DEPLOY liftoff+blockFly, +atk, +dodgePhys.
 * S2: liftoff+blockFly, +atk, up to 3 targets (ground capped), slows flying targets.
 * ------------------------------------------------------------------------- */
static void ctrail_lift_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_release_blocked(b, u);
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st && st->i[0] == 2) {
        sv_save_profile(b, u);
        ShAttackProfile *p = sv_profile_mut(b, u);
        if (p) {
            int32_t mt = (int32_t)floor(sh_kit_bb(u, "attack@max_target", 3.0));
            p->max_targets = mt > 1 ? mt : 3;
            p->can_hit_fly = true;
        }
    }
}

static void ctrail_lift_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_release_blocked(b, u);
    sv_restore_profile(b, u);
}

static void ctrail_s2_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    double dur = sh_kit_bb(u, "attack@sluggish", 1.5);
    if (!(dur > 0.0)) return;
    int32_t foes[8];
    int32_t fn = sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_FLYING_FIRST, 3, true, false, foes);
    for (int32_t i = 0; i < fn; i++) {
        if (sh_unit_is_flying_fast(b, &b->units[foes[i]])) {
            sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_SLUGGISH, dur, 0.0);
        }
    }
}

static void ctrail_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot) return;
    ShUnit *u = &b->units[slot];
    double sc = sh_kit_talent_bb(u, 0, "atk_scale", 1.15);
    if (sc != 1.0 && sc > 0.0 && (sh_unit_stats_fast(b, u)->flags & SH_FLAG_LIFTOFF)) {
        hc->amount *= sc;
    }
}

static void ctrail_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    double gd = sh_kit_talent_bb(u, 0, "def", 0.15);
    if (gd != 0.0) {
        ShKitBuffSpec db = {0};
        db.def_pct = gd;
        bool grounded = sh_kit_unit_up(u) && !(sh_unit_stats_fast(b, u)->flags & SH_FLAG_LIFTOFF);
        sh_kit_hold_buff(b, slot, slot, "ctrail:ground", grounded, &db);
    }
}

static bool kit_char_4165_ctrail(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_ctrail_1", "skchr_ctrail_2", NULL, 2);
    ctx->st->i[0] = sel;

    sv_hook(ctx, SH_HOOK_HIT, ctrail_on_hit, (void *)(intptr_t)u->slot, 0, false);
    sv_hook(ctx, SH_HOOK_TICK, ctrail_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.flags = SH_FLAG_LIFTOFF | SH_FLAG_BLOCK_FLY;
        sb.atk_pct = sh_kit_bb(u, "atk", 0.55);
        sb.dodge_phys = sh_kit_bb(u, "prob", 0.40);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_NEVER, SH_SP_NONE,
            0.0, 0.0, sv_dur(u, 15.0), &sb, ctrail_lift_start, ctrail_lift_end, NULL, NULL);
        sv_hook(ctx, SH_HOOK_DEPLOY, sv_on_deploy_activate_cb, (void *)(intptr_t)u->slot, 0, false);
        sv_activate_deploy_skill(sk, b, u);
    } else {
        ShKitBuffSpec sb = {0};
        sb.flags = SH_FLAG_LIFTOFF | SH_FLAG_BLOCK_FLY;
        sb.atk_pct = sh_kit_bb(u, "atk", 0.65);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 28.0), sv_init_sp(u, 15.0), sv_dur(u, 20.0), &sb,
            ctrail_lift_start, ctrail_lift_end, NULL, NULL);
        if (sk) sk->on_attack = ctrail_s2_atk;
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 43/65. Mitm (char_4147_mitm) — ver-mitm.js
 * Tactician: spawns Junk Car token (respawns on interval; leaves ortho wrecks on death).
 * S1: instant +cost DP, AoE phys around car, self-destructs car.
 * S2: +atk, multi-target, gradual DP, buffs car (+def, +block, noAttack), self-destructs car on end.
 * ------------------------------------------------------------------------- */
static void mitm_spawn_car(ShBattle *b, ShUnit *u) {
    if (!b || !u || !sh_kit_unit_up(u)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShOpKitState *st = sh_kit_state(rt, u->slot);
    if (!st) return;
    if (st->i[1] >= 0 && sv_valid_slot(b, st->i[1]) && sh_kit_unit_up(&b->units[st->i[1]])) return;
    ShTokenSpec spec;
    sh_token_spec_init(&spec, SH_TOK_SUMMON_MELEE);
    spec.copy_owner_stats = true;
    spec.owner_hp_scale = 1.4;
    spec.owner_atk_scale = 0.8;
    spec.owner_def_scale = 1.5;
    spec.base.block_cnt = 2.0;
    spec.leaves_with_owner = true;
    int32_t cslot = sh_kit_spawn_token(rt, u->slot, "token_10037_mitm_trshrb", -1, -1, (ShDir)u->dir, &spec);
    st->i[1] = cslot;
}

static void mitm_spawn_wrecks(ShBattle *b, ShUnit *u, int32_t car_r, int32_t car_c) {
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    static const int32_t k_o[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g) return;
    for (int32_t i = 0; i < 4; i++) {
        int32_t r = car_r + k_o[i][0], c = car_c + k_o[i][1];
        if (!sh_grid_in_rect(g, r, c) || !sh_grid_can_stand(g, r, c, false)) continue;
        if (b->occ[r * SH_COLS + c] >= 0) continue;
        ShTokenSpec ws;
        sh_token_spec_init(&ws, SH_TOK_SUMMON_MELEE);
        ws.copy_owner_stats = true;
        ws.owner_hp_scale = 0.6;
        ws.base.block_cnt = 1.0;
        ws.profile.no_attack = true;
        ws.life_sec = 15.0;
        ws.leaves_with_owner = true;
        sh_kit_spawn_token(rt, u->slot, "token_mitm_wreck", r, c, (ShDir)u->dir, &ws);
    }
}

static void mitm_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sh_kit_add_dp(b, u->slot, sh_kit_bb(u, "cost", 10.0));
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShOpKitState *st = sh_kit_state(rt, u->slot);
    if (!st || st->i[1] < 0 || !sv_valid_slot(b, st->i[1]) || !sh_kit_unit_up(&b->units[st->i[1]])) return;
    ShUnit *car = &b->units[st->i[1]];
    int32_t cr = car->tile_r, cc = car->tile_c;
    double sc = sh_kit_bb(u, "aoe_damage_scale", 2.0);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
    o.is_skill = true;
    sh_kit_deal_splash(b, u->slot, car->x, car->y, 1.2, &o, true, false, 0, NULL);
    sh_token_retreat(&rt->tokens, b, st->i[1], true);
    st->i[1] = -1;
    st->f[0] = b->time + 15.0;
    mitm_spawn_wrecks(b, u, cr, cc);
}

static void mitm_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) {
        int32_t mt = (int32_t)floor(sh_kit_bb(u, "attack@max_target", 2.0));
        p->max_targets = mt > 1 ? mt : 2;
    }
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    sh_kit_begin_dp_gen(rt, u->slot,
        sh_kit_bb(u, "mitm_s_2[cost].interval", 1.25),
        (int32_t)floor(sh_kit_bb(u, "mitm_s_2[cost].display", 12.0)),
        sh_kit_bb(u, "mitm_s_2[cost].cost", 1.0));
    ShOpKitState *st = sh_kit_state(rt, u->slot);
    if (st && st->i[1] >= 0 && sv_valid_slot(b, st->i[1]) && sh_kit_unit_up(&b->units[st->i[1]])) {
        ShKitBuffSpec cb = {0};
        cb.def_pct = sh_kit_bb(u, "mitm_s_2[to_token].def", 1.0);
        cb.block_cnt = 1.0;
        cb.flags = SH_FLAG_DISARM;
        sh_kit_add_buff(b, st->i[1], u->slot, "mitm:s2", &cb);
    }
}

static void mitm_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    sh_kit_tick_dp_gen(sh_kit_runtime_for_battle(b), b, u->slot, dt);
}

static void mitm_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)ud;
    sv_restore_profile(b, u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    sh_kit_end_dp_gen(rt, b, u->slot, reason);
    ShOpKitState *st = sh_kit_state(rt, u->slot);
    if (st && st->i[1] >= 0 && sv_valid_slot(b, st->i[1]) && sh_kit_unit_up(&b->units[st->i[1]])) {
        int32_t cr = b->units[st->i[1]].tile_r, cc = b->units[st->i[1]].tile_c;
        sh_kit_remove_buff_tag(b, st->i[1], "mitm:s2");
        sh_token_retreat(&rt->tokens, b, st->i[1], true);
        st->i[1] = -1;
        st->f[0] = b->time + 15.0;
        mitm_spawn_wrecks(b, u, cr, cc);
    }
}

static void mitm_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || !sh_kit_unit_up(u)) return;
    if (st->i[1] >= 0 && (!sv_valid_slot(b, st->i[1]) || !b->units[st->i[1]].alive)) {
        st->i[1] = -1;
        st->f[0] = b->time + 15.0;
    }
    if (st->i[1] < 0 && b->time >= st->f[0] - 1e-9) {
        mitm_spawn_car(b, u);
    }
}

static bool kit_char_4147_mitm(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_mitm_1", "skchr_mitm_2", NULL, 2);
    ctx->st->i[0] = sel;
    ctx->st->i[1] = -1;
    ctx->st->f[0] = 0.0;

    sv_hook(ctx, SH_HOOK_TICK, mitm_on_tick, (void *)(intptr_t)u->slot, 0, false);
    if (sh_kit_unit_up(u)) mitm_spawn_car(b, u);

    if (sel == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            sv_sp_cost(u, 22.0), sv_init_sp(u, 10.0), false, mitm_s1_start, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.50);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            sv_sp_cost(u, 32.0), sv_init_sp(u, 15.0), sv_dur(u, 15.0), &sb,
            mitm_s2_start, mitm_s2_end, mitm_s2_tick, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 44/65. Sideroca (char_333_sidero) — ver-sidero.js
 * T0: after `times` kills per deploy -> +aspd & resist.
 * Module AFT-Y: blocked enemies take artsFragile.
 * S1: instant self-heal maxHp * heal_scale. S2: +atk, +hpRegenRatio.
 * ------------------------------------------------------------------------- */
static void sidero_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    double amt = sh_unit_stats_fast(b, u)->max_hp * sh_kit_bb(u, "heal_scale", 0.50);
    if (amt > 0.0) sh_kit_heal(b, u->slot, u->slot, amt, false, 0.0, false);
}

static void sidero_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot) return;
    ShOpKitState *st = sh_kit_state(sh_kit_runtime_for_battle(b), slot);
    if (st) { st->i[1] = 0; st->i[2] = 0; st->i[3] = b->units[slot].stat_kills; }
    sh_kit_remove_buff_tag(b, slot, "sidero:kills");
}

static void sidero_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || !sh_kit_unit_up(u)) return;
    if (u->stat_kills > st->i[3]) {
        st->i[1] += (u->stat_kills - st->i[3]);
        st->i[3] = u->stat_kills;
        int32_t need = (int32_t)floor(sh_kit_talent_bb(u, 0, "times", 5.0));
        if (!st->i[2] && need > 0 && st->i[1] >= need) {
            st->i[2] = 1;
            double aspd = sh_kit_talent_bb(u, 0, "attack_speed", 15.0);
            if (aspd != 0.0) {
                ShKitBuffSpec kb = {0};
                kb.aspd = aspd;
                sh_kit_add_buff(b, slot, slot, "sidero:kills", &kb);
            }
            double rv = sh_kit_resist_value(sh_kit_talent_bb(u, 0, "one_minus_status_resistance", -0.5));
            if (rv > 0.0) sh_kit_apply_status(b, slot, slot, SH_STATUS_RESIST, 9999.0, rv);
        }
    }
}

static bool kit_char_333_sidero(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skcom_heal_self[3]", "skchr_sidero_2", NULL, 2);
    ctx->st->i[0] = sel;
    ctx->st->i[1] = 0;
    ctx->st->i[2] = 0;
    ctx->st->i[3] = u->stat_kills;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) p->dmg_type = SH_DMG_ARTS;

    double frag = sh_kit_trait_bb(u, "damage_scale", 1.0) - 1.0;
    if (frag > 0.0) {
        ShTraitModSpec tm = { .kind = SH_TRAIT_MOD_BLOCK_FRAGILE, .value = frag, .status_id = SH_STATUS_ARTS_FRAGILE };
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }

    sv_hook(ctx, SH_HOOK_DEPLOY, sidero_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    sv_hook(ctx, SH_HOOK_TICK, sidero_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 20.0), sv_init_sp(u, 10.0), false, sidero_s1_start, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.70);
        sb.hp_regen_ratio = sh_kit_bb(u, "hp_recovery_per_sec_by_max_hp_ratio", 0.05);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 30.0), sv_init_sp(u, 15.0), sv_dur(u, 25.0), &sb, NULL, NULL, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 45/65. Turdus (char_4224_turdus) — ver-turdus.js
 * Chain Healer: heals chain across allies; when chain reaches self, scales by tScale and adds +1 hop.
 * S1: +aspd, extra chain bounce. S2: loses hp_ratio HP, immediate chain heal granting camou + HoT.
 * ------------------------------------------------------------------------- */
static void turdus_hot_cb(ShBattle *b, uint32_t sched_id, int32_t fire_count, void *ud) {
    (void)sched_id; (void)fire_count;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!sh_kit_unit_up(u)) return;
    SvUnitAux *aux = sv_aux_get(b, u, false);
    if (!aux) return;
    double amt = sh_unit_stats_fast(b, u)->atk * sh_kit_bb(u, "turdus_s2[continues_heal].heal_scale", 0.45);
    for (int32_t i = 0; i < aux->id_count; i++) {
        for (int32_t j = 0; j < b->ally_count; j++) {
            int32_t as = b->ally_slots[j];
            if (b->units[as].id == aux->ids[i] && sh_kit_unit_up(&b->units[as])) {
                sh_kit_heal(b, slot, as, amt, false, 0.0, false);
                break;
            }
        }
    }
}

static void turdus_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    double ratio = sh_kit_bb(u, "turdus_s2[self_damage].hp_ratio", 0.30);
    if (ratio > 0.0) sh_deal_hp_lose(b, u->slot, u->slot, u->hp * ratio);
    if (!u->alive) return;
    double dur = sh_kit_bb(u, "bonus_duration", 6.0);
    int32_t healed[8];
    int32_t hn = 0;
    sh_prof_chain_heal(b, u->slot, u->slot, sh_unit_stats_fast(b, u)->atk, 4, 0.75, NULL, NULL, healed, &hn);
    SvUnitAux *aux = sv_aux_get(b, u, true);
    if (aux) aux->id_count = 0;
    for (int32_t i = 0; i < hn; i++) {
        if (dur > 0.0) sh_kit_apply_status(b, healed[i], u->slot, SH_STATUS_CAMOU, dur, 0.0);
        if (aux && aux->id_count < SV_SEEN_CAP) aux->ids[aux->id_count++] = b->units[healed[i]].id;
    }
    int32_t ticks = (int32_t)lround(dur);
    if (b->hooks && ticks > 0 && hn > 0) {
        for (int32_t t = 1; t <= ticks && t <= 12; t++) {
            sh_sched_after(b->hooks, b->time, (double)t, turdus_hot_cb, (void *)(intptr_t)u->slot, u->slot, false);
        }
    }
}

static void turdus_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShOpKitState *st = sh_kit_state(rt, slot);
    if (!st || !sh_kit_unit_up(u) || u->stat_attacks <= st->i[1]) return;
    st->i[1] = u->stat_attacks;

    int32_t cnt = 3;
    if (st->i[0] == 1 && sh_kit_skill_active(rt, slot)) {
        cnt += (int32_t)floor(sh_kit_bb(u, "attack@chain.extra_value", 1.0));
    }
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, slot, NULL, 0, false, false, allies, SH_MAX_ALLIES);
    if (an > 0) {
        sh_kit_sort_targets(b, slot, allies, an, SH_SORT_LOWEST_HP_RATIO);
        sh_prof_chain_heal(b, slot, allies[0], sh_unit_stats_fast(b, u)->atk * 0.75, cnt, 0.75, NULL, NULL, NULL, NULL);
    }
}

static bool kit_char_4224_turdus(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_turdus_1", "skchr_turdus_2", NULL, 2);
    ctx->st->i[0] = sel;
    ctx->st->i[1] = u->stat_attacks;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) { p->is_heal = true; p->dmg_type = SH_DMG_HEAL; }

    sv_hook(ctx, SH_HOOK_TICK, turdus_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.aspd = sh_kit_bb(u, "attack_speed", 45.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
            sv_sp_cost(u, 28.0), sv_init_sp(u, 12.0), sv_dur(u, 20.0), &sb, NULL, NULL, NULL, NULL);
    } else {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
            sv_sp_cost(u, 22.0), sv_init_sp(u, 10.0), false, turdus_s2_start, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 46/65. Alga (char_4245_alga) — ver-alga.js
 * T0: surrounding 8-tile op aura +atk (+extra if elite/boss in range, * talent_scale in S2);
 *     prioritizes elite/boss with highest ATK.
 * S1: charges 2-hit atk_scale. S2: +atk, attacks inflict sluggish + taunt.
 * ------------------------------------------------------------------------- */
static bool alga_aura_mods(const ShBattle *b, const ShUnit *src, const ShUnit *target,
                           ShKitBuffSpec *out, void *ud) {
    (void)ud;
    if (!target || target->kind != SH_KIND_OP || sh_kit_cheb_dist(src, target) > 1) return false;
    double base_up = sh_kit_talent_bb(src, 0, "alga[atk_up].atk", 0.08);
    double check = sh_kit_talent_bb(src, 0, "alga[check_enemy].atk", 0.08);
    double pct = base_up;
    if (check != 0.0) {
        int32_t foes[SH_MAX_ENEMIES];
        int32_t fn = sh_kit_enemies_in_range(b, src->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
        for (int32_t i = 0; i < fn; i++) {
            if (sh_kit_is_elite_or_boss(b, &b->units[foes[i]])) { pct += check; break; }
        }
    }
    const ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    const ShOpKitState *st = sh_kit_state_unit(src);
    if (st && st->i[0] == 2 && sh_kit_skill_active(rt, src->slot)) {
        pct *= sh_kit_bb(src, "talent_scale", 2.0);
    }
    if (pct == 0.0) return false;
    out->atk_pct = pct;
    out->value = fabs(pct) + 1.0;
    return true;
}

static void alga_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_ELITE_FIRST, 1, false, true, &tgt) <= 0) return;
    double sc = sh_kit_bb(u, "atk_scale", 1.50);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
    o.is_skill = true;
    sh_kit_deal_damage(b, u->slot, tgt, &o);
    if (sc > 1.0 && b->units[tgt].alive) {
        o.atk_scale = sc - 1.0;
        sh_kit_deal_damage(b, u->slot, tgt, &o);
    }
}

static void alga_s2_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_ELITE_FIRST, 1, false, true, &tgt) <= 0) return;
    double dur = sh_kit_bb(u, "attack@debuff_duration", 2.5);
    double taunt = sh_kit_bb(u, "attack@taunt_level", 1.0);
    if (dur > 0.0) sh_kit_apply_status(b, tgt, u->slot, SH_STATUS_SLUGGISH, dur, 0.0);
    if (taunt != 0.0 && b->units[tgt].alive) sh_kit_apply_status(b, tgt, u->slot, SH_STATUS_TAUNT, dur > 0.0 ? dur : 3.0, taunt);
}

static bool kit_char_4245_alga(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_alga_1", "skchr_alga_2", NULL, 2);
    ctx->st->i[0] = sel;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) p->priority = SH_PRIO_ELITE;

    ShKitAuraCfg ac = {0};
    ac.key = "alga:aura";
    ac.target_side = SH_SIDE_ALLY;
    ac.area = SH_AURA_AREA_GLOBAL;
    ac.include_self = true;
    ac.ops_only = true;
    ac.strongest_only = true;
    ac.mods_fn = alga_aura_mods;
    sh_kit_register_aura(ctx->rt, u->slot, &ac);

    if (sel == 1) {
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            sv_sp_cost(u, 4.0), sv_init_sp(u, 0.0), sv_max_charges(u, 2), true,
            NULL, NULL, alga_s1_atk, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.50);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 32.0), sv_init_sp(u, 15.0), sv_dur(u, 25.0), &sb, NULL, NULL, NULL, NULL);
        if (sk) sk->on_attack = alga_s2_atk;
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 47/65. Mousse (char_185_frncat) — ver-frncat.js
 * T0: double-hit prob. AFT-X module: unblocked -> +aspd.
 * S1: instant next-attack +atk + target ATK debuff. S2: +atk, +def.
 * ------------------------------------------------------------------------- */
static void frncat_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, &tgt) <= 0) return;
    double deb = sh_kit_bb(u, "frncat_s_1[debuff].atk", -0.35);
    double dur = sh_kit_bb(u, "frncat_s_1[debuff].duration", 5.0);
    if (deb != 0.0 && dur > 0.0 && b->units[tgt].alive) {
        ShKitBuffSpec db = {0};
        db.atk_pct = deb;
        sh_kit_add_timed_buff(b, tgt, u->slot, "frncat:s1", dur, &db);
    }
}

static void frncat_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || !sh_kit_unit_up(u) || u->stat_attacks <= st->i[1]) return;
    st->i[1] = u->stat_attacks;
    double prob = sh_kit_talent_bb(u, 0, "prob", 0.20);
    if (prob > 0.0 && sh_rng_chance(&b->rng, prob)) {
        int32_t tgt = -1;
        if (sh_kit_pick_n_targets(b, slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, &tgt) > 0) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 1.0);
            o.is_attack = true;
            sh_kit_deal_damage(b, slot, tgt, &o);
        }
    }
}

static bool kit_char_185_frncat(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_frncat_1", "skchr_frncat_2", NULL, 1);
    ctx->st->i[0] = sel;
    ctx->st->i[1] = u->stat_attacks;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) p->dmg_type = SH_DMG_ARTS;

    double unblk_aspd = sh_kit_trait_bb(u, "attack_speed", 0.0);
    if (unblk_aspd > 0.0) {
        ShTraitModSpec tm = { .kind = SH_TRAIT_MOD_UNBLOCKED_ASPD, .value = unblk_aspd };
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }

    sv_hook(ctx, SH_HOOK_TICK, frncat_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            sv_sp_cost(u, 5.0), sv_init_sp(u, 0.0), true, NULL, frncat_s1_atk, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.65);
        sb.def_pct = sh_kit_bb(u, "def", 0.65);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 35.0), sv_init_sp(u, 15.0), sv_dur(u, 30.0), &sb, NULL, NULL, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 48/65. GreyThroat (char_367_swllow) — ver-swllow.js
 * T0: +aspd, prob crit (atk_scale 1.50). MAR-Y module: ground enemy in range -> +aspd.
 * S1: charges 2-hit atk_scale. S2: +atk, 3-hit bursts.
 * ------------------------------------------------------------------------- */
static void swllow_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_FLYING_FIRST, 1, true, false, &tgt) <= 0) return;
    double sc = sh_kit_bb(u, "atk_scale", 1.35);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
    o.is_skill = true;
    sh_kit_deal_damage(b, u->slot, tgt, &o);
    if (sc > 1.0 && b->units[tgt].alive) {
        o.atk_scale = sc - 1.0;
        sh_kit_deal_damage(b, u->slot, tgt, &o);
    }
}

static void swllow_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) p->multi_hit = 3;
}

static void swllow_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_profile(b, u);
}

static void swllow_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot) return;
    ShUnit *u = &b->units[slot];
    double p = sh_kit_talent_bb(u, 0, "prob", 0.15);
    double crit = sh_kit_talent_bb(u, 0, "atk_scale", 1.50);
    if (p > 0.0 && crit > 1.0 && sh_rng_chance(&b->rng, p)) hc->mul *= crit;
}

static bool kit_char_367_swllow(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_swllow_1", "skchr_swllow_2", NULL, 2);
    ctx->st->i[0] = sel;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) { p->can_hit_fly = true; p->priority = SH_PRIO_FLY; }

    ShKitBuffSpec t0 = {0};
    t0.aspd = sh_kit_talent_bb(u, 0, "attack_speed", 10.0);
    t0.persist = true;
    if (t0.aspd != 0.0) sh_kit_add_buff(b, u->slot, u->slot, "swllow:wind", &t0);

    double ground_aspd = sh_kit_module_bb(u, "attack_speed", 0.0);
    if (ground_aspd > 0.0) {
        ShTraitModSpec tm = { .kind = SH_TRAIT_MOD_GROUND_ASPD, .value = ground_aspd, .count = 1 };
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }

    sv_hook(ctx, SH_HOOK_HIT, swllow_on_hit, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            sv_sp_cost(u, 4.0), sv_init_sp(u, 0.0), sv_max_charges(u, 3), true,
            NULL, NULL, swllow_s1_atk, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.30);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            sv_sp_cost(u, 22.0), sv_init_sp(u, 10.0), sv_dur(u, 15.0), &sb,
            swllow_s2_start, swllow_s2_end, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 49/65. Aosta (char_346_aosta) — ver-aosta.js
 * T0: hitting unblocked enemy applies arts bleed DoT (1/s, skipped when blocked, * talent_scale during S2).
 * S1: +atk, +aspd. S2: +atk, +bat, attacks bind enemies.
 * ------------------------------------------------------------------------- */
static void aosta_s2_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    double dur = sh_kit_bb(u, "attack@frozen_duration", 2.0);
    if (!(dur > 0.0)) return;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
    for (int32_t i = 0; i < fn; i++) sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_BIND, dur, 0.0);
}

static void aosta_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShOpKitState *st = sh_kit_state(rt, slot);
    if (!st) return;
    double dt = (hc && hc->dt > 0.0) ? hc->dt : SH_TICK;

    double scale = sh_kit_talent_bb(u, 0, "atk_scale", 0.30);
    double dur = sh_kit_talent_bb(u, 0, "duration", 3.0);
    st->f[0] += dt;
    if (st->f[0] + 1e-9 >= 1.0 && scale > 0.0 && sh_kit_unit_up(u)) {
        st->f[0] -= 1.0;
        double mul = (st->i[0] == 2 && sh_kit_skill_active(rt, slot)) ? sh_kit_bb(u, "talent_scale", 2.5) : 1.0;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, scale * mul);
        o.is_skill = true;
        o.is_dot = true;
        for (int32_t i = 0; i < b->enemy_count; i++) {
            int32_t es = b->enemy_slots[i];
            if (b->units[es].blocked_by < 0 && sh_kit_has_buff(b, es, "aosta:bleed")) {
                sh_kit_deal_damage(b, slot, es, &o);
            }
        }
    }

    if (sh_kit_unit_up(u) && u->stat_attacks > st->i[1]) {
        st->i[1] = u->stat_attacks;
        if (scale > 0.0 && dur > 0.0) {
            int32_t foes[SH_MAX_ENEMIES];
            int32_t fn = sh_kit_enemies_in_range(b, slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
            ShKitBuffSpec bb = {0};
            for (int32_t i = 0; i < fn; i++) {
                if (b->units[foes[i]].blocked_by < 0) {
                    sh_kit_add_timed_buff(b, foes[i], slot, "aosta:bleed", dur, &bb);
                }
            }
        }
    }
}

static bool kit_char_346_aosta(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skcom_quickattack[3]", "skchr_aosta_2", NULL, 2);
    ctx->st->i[0] = sel;
    ctx->st->i[1] = u->stat_attacks;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) p->all_in_range = true;

    sv_hook(ctx, SH_HOOK_TICK, aosta_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.50);
        sb.aspd = sh_kit_bb(u, "attack_speed", 35.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 30.0), sv_init_sp(u, 15.0), sv_dur(u, 25.0), &sb, NULL, NULL, NULL, NULL);
    } else {
        const ShUnitBase *ub = sh_unit_base_ro(b, u);
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.70);
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", 0.4), ub ? ub->bat : 2.3, false);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 35.0), sv_init_sp(u, 18.0), sv_dur(u, 20.0), &sb, NULL, NULL, NULL, NULL);
        if (sk) sk->on_attack = aosta_s2_atk;
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 50/65. Miss.Christine (char_4198_christ) — ver-christ.js
 * T0: enemy in range enters palsy -> elemental dmg = atk * atk_scale.
 * Module trait: enemy in burst lock -> dmg * damage_scale.
 * S1: +atk, multi-target, attacks inflict neural elem injury.
 * S2: noAttack, launches pulsing arts zone (bonus elemental dmg vs neuralBurst).
 * ------------------------------------------------------------------------- */
static void christ_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) {
        int32_t mt = (int32_t)floor(sh_kit_bb(u, "attack@max_target", 2.0));
        p->max_targets = mt > 1 ? mt : 2;
    }
}

static void christ_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_profile(b, u);
}

static void christ_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    double ratio = sh_kit_bb(u, "attack@ep_damage_ratio", 0.35);
    if (!(ratio > 0.0)) return;
    int32_t mt = (int32_t)floor(sh_kit_bb(u, "attack@max_target", 2.0));
    if (mt < 1) mt = 1;
    if (mt > 4) mt = 4;
    int32_t foes[4];
    int32_t fn = sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, mt, true, false, foes);
    double amt = sh_unit_stats_fast(b, u)->atk * ratio;
    for (int32_t i = 0; i < fn; i++) {
        sh_kit_deal_elem(b, u->slot, foes[i], SH_ELEM_NEURAL, amt, 0.0, SH_DMG_ELEMENTAL, NULL);
    }
}

static void christ_s2_pulse(ShBattle *b, int32_t caster_slot, double x, double y,
                            double radius, int32_t pulse_idx, void *ud) {
    (void)pulse_idx; (void)ud;
    if (!b || !sv_valid_slot(b, caster_slot)) return;
    ShUnit *u = &b->units[caster_slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!sh_kit_unit_up(u) || !sh_kit_skill_active(rt, caster_slot)) return;
    double arts_sc = sh_kit_bb(u, "atk_scale", 0.90);
    double ep_sc = sh_kit_bb(u, "atk_scale_ep", 0.60);
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_radius(b, caster_slot, x, y, radius, true, false, false, foes, SH_MAX_ENEMIES);
    for (int32_t i = 0; i < fn; i++) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, arts_sc);
        o.is_skill = true;
        sh_kit_deal_damage(b, caster_slot, foes[i], &o);
        if (ep_sc > 0.0 && b->units[foes[i]].alive && sv_has_status(b, &b->units[foes[i]], SH_STATUS_NEURAL_BURST)) {
            ShKitDmgOpts eo;
            sh_kit_dmg_opts_default(&eo, SH_DMG_ELEMENTAL, ep_sc);
            eo.is_skill = true;
            sh_kit_deal_damage(b, caster_slot, foes[i], &eo);
        }
    }
}

static void christ_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) p->no_attack = true;
    int32_t aim = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, &aim) <= 0) return;
    ShKitZoneCfg zc = {0};
    zc.x = b->units[aim].x;
    zc.y = b->units[aim].y;
    zc.radius = sh_kit_bb(u, "projectile_range", 1.5);
    zc.interval = sh_kit_bb(u, "interval", 1.0);
    zc.duration = sh_kit_bb(u, "projectile_delay_time", sv_dur(u, 15.0));
    zc.stop_on_caster_death = true;
    zc.on_pulse = christ_s2_pulse;
    sh_kit_register_zone(sh_kit_runtime_for_battle(b), u->slot, &zc);
}

static void christ_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_profile(b, u);
}

static void christ_on_status(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->status != SH_STATUS_PALSY || !sv_valid_slot(b, slot) || !sv_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (!sh_kit_unit_up(u) || e->side != SH_SIDE_ENEMY || !e->alive) return;
    double feast = sh_kit_talent_bb(u, 0, "atk_scale", 1.50);
    if (feast > 0.0) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ELEMENTAL, feast);
        o.is_skill = true;
        sh_kit_deal_damage(b, slot, hc->target_slot, &o);
    }
}

static void christ_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !sv_valid_slot(b, hc->target_slot)) return;
    double amp = sh_kit_trait_bb(&b->units[slot], "damage_scale", 1.0);
    if (amp > 1.0 && sv_in_any_burst(b, &b->units[hc->target_slot])) hc->amount *= amp;
}

static bool kit_char_4198_christ(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_christ_1", "skchr_christ_2", NULL, 2);
    ctx->st->i[0] = sel;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) p->dmg_type = SH_DMG_ARTS;

    sv_hook(ctx, SH_HOOK_STATUS_APPLIED, christ_on_status, (void *)(intptr_t)u->slot, 0, false);
    sv_hook(ctx, SH_HOOK_HIT, christ_on_hit, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.50);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 25.0), sv_init_sp(u, 10.0), sv_dur(u, 20.0), &sb,
            christ_s1_start, christ_s1_end, NULL, NULL);
        if (sk) sk->on_attack = christ_s1_atk;
    } else {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 32.0), sv_init_sp(u, 15.0), sv_dur(u, 15.0), NULL,
            christ_s2_start, christ_s2_end, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 51/65. Astesia (char_274_astesi) — ver-astesi.js
 * T0: every interval deployed gain +aspd stack up to max_stack_cnt.
 * AFT-Y module: blocked enemies take artsFragile.
 * S1: +atk, +def. S2: +atk, +def, +blockCnt, hitAllBlocked.
 * ------------------------------------------------------------------------- */
static void astesi_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) {
        int32_t bc = sh_unit_stats_fast(b, u)->block_cnt;
        p->max_targets = bc > 1 ? bc : 2;
    }
}

static void astesi_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_profile(b, u);
}

static void astesi_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot) return;
    ShOpKitState *st = sh_kit_state(sh_kit_runtime_for_battle(b), slot);
    if (st) { st->f[0] = 0.0; st->i[1] = 0; }
    sh_kit_remove_buff_tag(b, slot, "astesi:sky");
}

static void astesi_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || !sh_kit_unit_up(u)) return;
    int32_t max_s = (int32_t)floor(sh_kit_talent_bb(u, 0, "max_stack_cnt", 5.0));
    double iv = sh_kit_talent_bb(u, 0, "interval", 20.0);
    double aspd = sh_kit_talent_bb(u, 0, "attack_speed", 5.0);
    if (max_s <= 0 || !(iv > 0.0) || aspd == 0.0 || st->i[1] >= max_s) return;
    double dt = (hc && hc->dt > 0.0) ? hc->dt : SH_TICK;
    st->f[0] += dt;
    int32_t guard = 0;
    while (st->f[0] + 1e-9 >= iv && st->i[1] < max_s && guard++ < 8) {
        st->f[0] -= iv;
        st->i[1]++;
        ShKitBuffSpec sb = {0};
        sb.aspd = aspd * (double)st->i[1];
        sb.persist = true;
        sh_kit_add_buff(b, slot, slot, "astesi:sky", &sb);
    }
}

static bool kit_char_274_astesi(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_astesi_1", "skchr_astesi_2", NULL, 2);
    ctx->st->i[0] = sel;
    ctx->st->i[1] = 0;
    ctx->st->f[0] = 0.0;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) p->dmg_type = SH_DMG_ARTS;

    double frag = sh_kit_trait_bb(u, "damage_scale", 1.0) - 1.0;
    if (frag > 0.0) {
        ShTraitModSpec tm = { .kind = SH_TRAIT_MOD_BLOCK_FRAGILE, .value = frag, .status_id = SH_STATUS_ARTS_FRAGILE };
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }

    sv_hook(ctx, SH_HOOK_DEPLOY, astesi_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    sv_hook(ctx, SH_HOOK_TICK, astesi_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.50);
        sb.def_pct = sh_kit_bb(u, "def", 0.65);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 30.0), sv_init_sp(u, 15.0), sv_dur(u, 30.0), &sb, NULL, NULL, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.80);
        sb.def_pct = sh_kit_bb(u, "def", 0.80);
        sb.block_cnt = sh_kit_bb(u, "block_cnt", 1.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 25.0), sv_init_sp(u, 15.0), sv_dur(u, 15.0), &sb,
            astesi_s2_start, astesi_s2_end, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 52/65. Highmore (char_4066_highmo) — ver-highmo.js
 * Reaper: self-heal on AoE hit; T0: recovers `value` elem injury per enemy hit (capped by blockCnt per 0.05s window).
 * S1: instant next-attack 2-hit atk_scale. S2: +atk, +dodgePhys, heals maxHp*hp_ratio on enemy death in range.
 * ------------------------------------------------------------------------- */
static void highmo_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    double sc = sh_kit_bb(u, "atk_scale", 1.50);
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, false, true, false, foes, SH_MAX_ENEMIES);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
    o.is_skill = true;
    for (int32_t i = 0; i < fn; i++) sh_kit_deal_damage(b, u->slot, foes[i], &o);
}

static void highmo_on_kill(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !sv_valid_slot(b, slot) || !sv_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShOpKitState *st = sh_kit_state(rt, slot);
    if (!st || st->i[0] != 2 || !sh_kit_unit_up(u) || !sh_kit_skill_active(rt, slot)) return;
    double ratio = sh_kit_bb(u, "hp_ratio", 0.06);
    if (ratio > 0.0) {
        sh_kit_heal(b, slot, slot, sh_unit_stats_fast(b, u)->max_hp * ratio, false, 0.0, true);
    }
}

static void highmo_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || !sh_kit_unit_up(u) || u->stat_attacks <= st->i[1]) return;
    st->i[1] = u->stat_attacks;

    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, slot, NULL, 0, false, true, false, foes, SH_MAX_ENEMIES);
    int32_t lim = sh_unit_stats_fast(b, u)->block_cnt;
    if (lim < 0) lim = 0;
    int32_t hits = fn < lim ? fn : lim;
    if (hits > 0) {
        /* Reaper trait self-heal + T0 element injury heal */
        sh_prof_reaper_on_aoe_hit(b, slot, hits, 50.0);
        double ep = sh_kit_talent_bb(u, 0, "value", 25.0);
        if (ep > 0.0) sh_kit_heal_elem(b, slot, SH_ELEM_COUNT, ep * (double)hits);
    }
}

static bool kit_char_4066_highmo(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_highmo_1", "skchr_highmo_2", NULL, 2);
    ctx->st->i[0] = sel;
    ctx->st->i[1] = u->stat_attacks;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) { p->all_in_range = true; p->ground_only = true; p->can_hit_fly = false; }

    /* Reaper unhealable-by-allies flag */
    ShKitBuffSpec nh = {0};
    nh.flags = SH_FLAG_NO_HEAL;
    nh.persist = true;
    sh_kit_add_buff(b, u->slot, u->slot, "highmo:reaper", &nh);

    sv_hook(ctx, SH_HOOK_TICK, highmo_on_tick, (void *)(intptr_t)u->slot, 0, false);
    sv_hook(ctx, SH_HOOK_KILL, highmo_on_kill, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            sv_sp_cost(u, 4.0), sv_init_sp(u, 0.0), true, NULL, highmo_s1_atk, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.65);
        sb.dodge_phys = sh_kit_bb(u, "prob", 0.35);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 30.0), sv_init_sp(u, 15.0), sv_dur(u, 20.0), &sb, NULL, NULL, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 53/65. Brigid (char_4177_brigid) — ver-brigid.js
 * T0: after `trigger_damage_count` damage instances per deploy -> permanent +dodgePhys.
 * LPS-X trait: enemy within Chebyshev <= 1 -> dmg * atk_scale.
 * S1: instant next-attack atk_scale + `times` boomerang bounces (ring 1.5).
 * S2: +atk, sluggish on hit, lingering cut ticks on struck target.
 * ------------------------------------------------------------------------- */
static void brigid_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, &tgt) <= 0) return;
    double sc = sh_kit_bb(u, "atk_scale", 1.60);
    int32_t times = (int32_t)floor(sh_kit_bb(u, "times", 3.0));
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
    o.is_attack = true;
    o.is_skill = true;
    sh_kit_deal_chain(b, u->slot, tgt, &o, times + 1, 1.0, SH_KIT_RING1_RADIUS, 0.0, true, NULL, NULL);
}

static void brigid_s2_cut_cb(ShBattle *b, uint32_t sched_id, int32_t fire_count, void *ud) {
    (void)sched_id; (void)fire_count;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || !sh_kit_unit_up(u) || !sv_valid_slot(b, st->i[2])) return;
    if (!b->units[st->i[2]].alive) return;
    double csc = sh_kit_bb(u, "attack@cut_scale", 0.55);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, csc);
    o.is_attack = true;
    o.is_skill = true;
    sh_kit_deal_damage(b, slot, st->i[2], &o);
}

static void brigid_s2_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, &tgt) <= 0) return;
    double sl = sh_kit_bb(u, "attack@sluggish", 1.0);
    if (sl > 0.0 && b->units[tgt].alive) sh_kit_apply_status(b, tgt, u->slot, SH_STATUS_SLUGGISH, sl, 0.0);
    double iv = sh_kit_bb(u, "attack@interval", 0.4);
    double cdur = sh_kit_bb(u, "attack@cut_duration", 1.2);
    int32_t n = (iv > 0.0) ? (int32_t)lround(cdur / iv) : 0;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) st->i[2] = tgt;
    if (b->hooks && n > 0) {
        for (int32_t k = 1; k <= n && k <= 8; k++) {
            sh_sched_after(b->hooks, b->time, iv * (double)k, brigid_s2_cut_cb,
                           (void *)(intptr_t)u->slot, u->slot, false);
        }
    }
}

static void brigid_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot) return;
    ShOpKitState *st = sh_kit_state(sh_kit_runtime_for_battle(b), slot);
    if (st) st->i[1] = 0;
    sh_kit_remove_buff_tag(b, slot, "brigid:dodge");
}

static void brigid_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !sv_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    double near = sh_kit_trait_bb(u, "atk_scale", 1.0);
    if (near > 1.0 && sh_kit_cheb_dist(u, &b->units[hc->target_slot]) <= 1) {
        hc->amount *= near;
    }
}

static void brigid_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !(hc->amount > 0.0)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || !sh_kit_unit_up(u) || sh_kit_has_buff(b, slot, "brigid:dodge")) return;
    int32_t need = (int32_t)floor(sh_kit_talent_bb(u, 0, "trigger_damage_count", 10.0));
    double prob = sh_kit_talent_bb(u, 0, "prob", 0.25);
    st->i[1]++;
    if (prob > 0.0 && need > 0 && st->i[1] >= need) {
        ShKitBuffSpec db = {0};
        db.dodge_phys = prob;
        db.persist = true;
        sh_kit_add_buff(b, slot, slot, "brigid:dodge", &db);
    }
}

static bool kit_char_4177_brigid(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    int32_t sel = sv_sel_skill(ctx, "skchr_brigid_1", "skchr_brigid_2", NULL, 2);
    ctx->st->i[0] = sel;
    ctx->st->i[1] = 0;
    ctx->st->i[2] = -1;

    sv_hook(ctx, SH_HOOK_DEPLOY, brigid_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    sv_hook(ctx, SH_HOOK_HIT, brigid_on_hit, (void *)(intptr_t)u->slot, 0, false);
    sv_hook(ctx, SH_HOOK_DAMAGED, brigid_on_damaged, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            sv_sp_cost(u, 5.0), sv_init_sp(u, 0.0), true, NULL, brigid_s1_atk, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.55);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 30.0), sv_init_sp(u, 15.0), sv_dur(u, 20.0), &sb, NULL, NULL, NULL, NULL);
        if (sk) sk->on_attack = brigid_s2_atk;
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 54/65. Kichi (char_4203_kichi) — ver-kichi.js
 * T0: each distinct enemy def_id killed grants permanent dmgDealtMul stack (1 + scale * n, cap max_stack_cnt).
 * S1: -bat, +atk stack per attack up to max_stack_cnt.
 * S2: +atk, -bat, cycles sluggish -> bind -> stun on each attack.
 * ------------------------------------------------------------------------- */
static void kichi_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) st->i[1] = 0;
    sh_kit_remove_buff_tag(b, u->slot, "kichi:s1atk");
}

static void kichi_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return;
    int32_t cap = (int32_t)floor(sh_kit_bb(u, "max_stack_cnt", 6.0));
    if (cap < 1) cap = 1;
    if (st->i[1] < cap) st->i[1]++;
    double atk = sh_kit_bb(u, "atk", 0.15);
    if (atk != 0.0) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = atk * (double)st->i[1];
        sh_kit_add_buff(b, u->slot, u->slot, "kichi:s1atk", &sb);
    }
}

static void kichi_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) st->i[1] = 0;
    sh_kit_remove_buff_tag(b, u->slot, "kichi:s1atk");
}

static void kichi_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)b; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) st->i[2] = 0;
}

static void kichi_s2_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return;
    int32_t cyc = st->i[2] % 3;
    st->i[2]++;
    ShStatusId sid = (cyc == 0) ? SH_STATUS_SLUGGISH : (cyc == 1) ? SH_STATUS_BIND : SH_STATUS_STUN;
    double dur = (cyc == 0) ? sh_kit_bb(u, "attack@sluggish", 1.5)
               : (cyc == 1) ? sh_kit_bb(u, "attack@unmoveable", 1.5)
                            : sh_kit_bb(u, "attack@stun", 1.0);
    if (!(dur > 0.0)) return;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
    for (int32_t i = 0; i < fn; i++) sh_kit_apply_status(b, foes[i], u->slot, sid, dur, 0.0);
}

static void kichi_on_kill(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !sv_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *v = &b->units[hc->target_slot];
    if (v->side != SH_SIDE_ENEMY) return;
    double sc = sh_kit_talent_bb(u, 0, "damage_scale", 0.05);
    int32_t max_s = (int32_t)floor(sh_kit_talent_bb(u, 0, "max_stack_cnt", 5.0));
    if (!(sc > 0.0) || max_s <= 0) return;
    SvUnitAux *aux = sv_aux_get(b, u, true);
    if (!aux || aux->id_count >= max_s || aux->id_count >= SV_SEEN_CAP) return;
    int32_t did = v->def_id != 0 ? v->def_id : v->id;
    for (int32_t i = 0; i < aux->id_count; i++) if (aux->ids[i] == did) return;
    aux->ids[aux->id_count++] = did;
    ShKitBuffSpec lb = {0};
    lb.dmg_dealt_mul = 1.0 + sc * (double)aux->id_count;
    lb.persist = true;
    sh_kit_add_buff(b, slot, slot, "kichi:luck", &lb);
}

static bool kit_char_4203_kichi(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_kichi_1", "skchr_kichi_2", NULL, 2);
    ctx->st->i[0] = sel;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) p->all_in_range = true;

    sv_hook(ctx, SH_HOOK_KILL, kichi_on_kill, (void *)(intptr_t)u->slot, 0, false);

    const ShUnitBase *ub = sh_unit_base_ro(b, u);
    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", -0.5), ub ? ub->bat : 2.3, false);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 25.0), sv_init_sp(u, 12.0), sv_dur(u, 20.0), &sb,
            kichi_s1_start, kichi_s1_end, NULL, NULL);
        if (sk) sk->on_attack = kichi_s1_atk;
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.50);
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", -0.3), ub ? ub->bat : 2.3, false);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 32.0), sv_init_sp(u, 15.0), sv_dur(u, 22.0), &sb,
            kichi_s2_start, NULL, NULL, NULL);
        if (sk) sk->on_attack = kichi_s2_atk;
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 55/65. Amiya (Medic) (char_1037_amiya3) — ver-amiya3.js
 * Incantation Medic. T0: global aura +max_hp (and +hpRegenRatio while skill active).
 * S1: +aspd, every attack heals all nearby allies by atk * heal_scale.
 * S2: once-per-battle cast! Opening arts AoE debuffing ASPD/slow + ATK stacks per hit, then 2-target TRUE dmg.
 * ------------------------------------------------------------------------- */
static bool amiya3_hope_mods(const ShBattle *b, const ShUnit *src, const ShUnit *target,
                             ShKitBuffSpec *out, void *ud) {
    (void)target; (void)ud;
    double hp = sh_kit_talent_bb(src, 0, "max_hp", 0.08);
    double rg = sh_kit_talent_bb(src, 0, "hp_recovery_per_sec_by_max_hp_ratio", 0.015);
    const ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    out->hp_pct = hp;
    out->value = hp;
    if (rg > 0.0 && sh_kit_skill_active(rt, src->slot)) out->hp_regen_ratio = rg;
    return hp != 0.0 || out->hp_regen_ratio != 0.0;
}

static void amiya3_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    double hsc = sh_kit_bb(u, "heal_scale", 0.40);
    if (!(hsc > 0.0)) return;
    double amt = sh_unit_stats_fast(b, u)->atk * hsc;
    sh_kit_heal_in_range(b, u->slot, NULL, 0, amt, false, 0.0, false, 0, NULL);
}

static void amiya3_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) { p->dmg_type = SH_DMG_TRUE; p->max_targets = 2; }

    double sc = sh_kit_bb(u, "atk_scale", 2.00);
    double deb_dur = sh_kit_bb(u, "amiya3_s_2[debuff].duration", 5.0);
    double deb_aspd = sh_kit_bb(u, "amiya3_s_2[debuff].attack_speed", -30.0);
    double deb_slow = fabs(sh_kit_bb(u, "amiya3_s_2[debuff].move_speed", -0.30));
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
    int32_t hit = 0;
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
    o.is_attack = true;
    o.is_skill = true;
    for (int32_t i = 0; i < fn; i++) {
        double d = sh_kit_deal_damage(b, u->slot, foes[i], &o);
        if (d > 0.0) hit++;
        if (b->units[foes[i]].alive && deb_dur > 0.0) {
            if (deb_aspd != 0.0) {
                ShKitBuffSpec db = {0};
                db.aspd = deb_aspd;
                sh_kit_add_timed_buff(b, foes[i], u->slot, "amiya3:s2", deb_dur, &db);
            }
            if (deb_slow > 0.0) sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_SLOW, deb_dur, deb_slow);
        }
    }
    int32_t cap = (int32_t)floor(sh_kit_bb(u, "max_stack_cnt", 5.0));
    int32_t stacks = hit < cap ? hit : cap;
    double atk_step = sh_kit_bb(u, "atk", 0.25);
    if (stacks > 0 && atk_step != 0.0) {
        ShKitBuffSpec ab = {0};
        ab.atk_pct = atk_step * (double)stacks;
        sh_kit_add_buff(b, u->slot, u->slot, "amiya3:s2atk", &ab);
    }
}

static void amiya3_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)reason; (void)ud;
    sv_restore_profile(b, u);
    sh_kit_remove_buff_tag(b, u->slot, "amiya3:s2atk");
    /* Lock out further activations (once per battle) */
    int32_t uses = (int32_t)floor(sh_kit_bb(u, "skill_max_trigger_time", 1.0));
    if (sk && (int32_t)sk->activations >= (uses > 0 ? uses : 1)) {
        sk->sp_type = SH_SP_NONE;
        sk->trigger = SH_TRIG_NEVER;
    }
}

static bool kit_char_1037_amiya3(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_amiya3_1", "skchr_amiya3_2", NULL, 2);
    ctx->st->i[0] = sel;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) p->dmg_type = SH_DMG_ARTS;

    /* Incantation Medic heal-on-hit trait */
    ShTraitModSpec hh = { .kind = SH_TRAIT_MOD_HEAL_ON_HIT, .value = 0.50, .flag_a = false };
    sh_kit_install_trait_mod(ctx->rt, u->slot, &hh);

    /* T0 global aura */
    ShKitAuraCfg ac = {0};
    ac.key = "amiya3:hope";
    ac.target_side = SH_SIDE_ALLY;
    ac.area = SH_AURA_AREA_GLOBAL;
    ac.include_self = true;
    ac.mods_fn = amiya3_hope_mods;
    sh_kit_register_aura(ctx->rt, u->slot, &ac);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.aspd = sh_kit_bb(u, "attack_speed", 35.0);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 30.0), sv_init_sp(u, 15.0), sv_dur(u, 25.0), &sb, NULL, NULL, NULL, NULL);
        if (sk) sk->on_attack = amiya3_s1_atk;
    } else {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 40.0), sv_init_sp(u, 25.0), sv_dur(u, 35.0), NULL,
            amiya3_s2_start, amiya3_s2_end, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 56/65. Varkis (char_4166_varkis) — ver-varkis.js
 * T0: Minos ops attacking enemy with hpRatio <= attacker hpRatio gain * talent_atk_scale.
 * Trait: HP > hp_ratio -> physTakenMul = 1 - damage_resistance.
 * S1: charges 3-hit atk_scale.
 * S2: atk_scale, self-heals on hit & pours overheal into barrier (decays after skill ends).
 * ------------------------------------------------------------------------- */
static void varkis_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, &tgt) <= 0) return;
    double sc = sh_kit_bb(u, "atk_scale", 1.15);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
    o.is_skill = true;
    sh_kit_deal_damage(b, u->slot, tgt, &o);
    if (b->units[tgt].alive) sh_kit_deal_damage(b, u->slot, tgt, &o);
}

static void varkis_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) {
        double sc = sh_kit_bb(u, "attack@s2_atk_scale", 1.35);
        if (sc > 0.0) p->dmg_mul = sc;
    }
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) st->i[1] = 0; /* decay off */
}

static void varkis_s2_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    double amt = us->max_hp * sh_kit_bb(u, "attack@hp_ratio", 0.08);
    if (!(amt > 0.0)) return;
    double room = us->max_hp - u->hp;
    if (room < 0.0) room = 0.0;
    sh_kit_heal(b, u->slot, u->slot, amt, false, 0.0, false);
    double over = amt - room;
    if (over > 0.0) {
        double cap = us->max_hp * sh_kit_bb(u, "max_hp_ratio", 1.0);
        ShOpKitState *st = sh_kit_state_unit(u);
        double cur = st ? st->f[0] : 0.0;
        double next = cur + over;
        if (next > cap) next = cap;
        if (st) st->f[0] = next;
        sh_kit_add_shield(b, u->slot, u->slot, "varkis:barrier", next, INFINITY, 0);
    }
}

static void varkis_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_profile(b, u);
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) st->i[1] = 1; /* decay on */
}

static void varkis_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !sv_valid_slot(b, slot) || !sv_valid_slot(b, hc->source_slot) || !sv_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    if (!sh_kit_unit_up(u)) return;
    ShUnit *atk = &b->units[hc->source_slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY || !sv_is_minos(atk)) return;
    double scale = sh_kit_talent_bb(u, 0, "talent_atk_scale", 1.12);
    if (scale > 1.0 && sv_hp_ratio(b, e) <= sv_hp_ratio(b, atk) + 1e-9) {
        hc->amount *= scale;
    }
}

static void varkis_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return;

    double gate = sh_kit_trait_bb(u, "hp_ratio", 0.50);
    double cut = sh_kit_trait_bb(u, "damage_resistance", 0.0);
    if (cut > 0.0 && cut < 1.0) {
        ShKitBuffSpec gb = {0};
        gb.phys_taken_mul = 1.0 - cut;
        sh_kit_hold_buff(b, slot, slot, "varkis:guard", sh_kit_unit_up(u) && sv_hp_ratio(b, u) > gate, &gb);
    }

    if (st->i[1] && st->f[0] > 0.0) {
        double dt = (hc && hc->dt > 0.0) ? hc->dt : SH_TICK;
        double rate = sh_kit_bb(u, "dynamic_dec_per_sec", 80.0);
        st->f[0] -= rate * dt;
        if (st->f[0] <= 1e-6) {
            st->f[0] = 0.0;
            sh_kit_remove_buff_tag(b, slot, "varkis:barrier");
        } else {
            sh_kit_add_shield(b, slot, slot, "varkis:barrier", st->f[0], INFINITY, 0);
        }
    }
}

static bool kit_char_4166_varkis(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    int32_t sel = sv_sel_skill(ctx, "skchr_varkis_1", "skchr_varkis_2", NULL, 2);
    ctx->st->i[0] = sel;
    ctx->st->i[1] = 0;
    ctx->st->f[0] = 0.0;

    sv_hook(ctx, SH_HOOK_HIT, varkis_on_hit, (void *)(intptr_t)u->slot, 0, false);
    sv_hook(ctx, SH_HOOK_TICK, varkis_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            sv_sp_cost(u, 4.0), sv_init_sp(u, 0.0), sv_max_charges(u, 2), true,
            NULL, NULL, varkis_s1_atk, NULL);
    } else {
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 32.0), sv_init_sp(u, 15.0), sv_dur(u, 25.0), NULL,
            varkis_s2_start, varkis_s2_end, NULL, NULL);
        if (sk) sk->on_attack = varkis_s2_atk;
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 57/65. Quercus (char_492_quercu) — ver-quercu.js
 * Abjurer: arts attack idle; heals (heal_scale * ATK) while skill active.
 * T0: allies in range with HP > hp_ratio gain Protect (damage_resistance).
 * S1: toggle +atk, heal mode. S2: +aspd, heal mode, grants +sp to healed target.
 * ------------------------------------------------------------------------- */
static void quercu_heal_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) {
        p->is_heal = true;
        p->dmg_type = SH_DMG_HEAL;
        p->dmg_mul = sh_kit_trait_bb(u, "heal_scale", 0.75);
    }
}

static void quercu_heal_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_profile(b, u);
}

static void quercu_s2_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    double sp = sh_kit_bb(u, "sp", 1.0);
    if (!(sp > 0.0)) return;
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, false, allies, SH_MAX_ALLIES);
    if (an > 0) {
        sh_kit_sort_targets(b, u->slot, allies, an, SH_SORT_LOWEST_HP_RATIO);
        sh_kit_grant_sp(sh_kit_runtime_for_battle(b), allies[0], sp, SH_SP_REASON_GRANT);
    }
}

static void quercu_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return;
    double dt = (hc && hc->dt > 0.0) ? hc->dt : SH_TICK;
    st->f[0] += dt;
    if (st->f[0] + 1e-9 < 0.5) return;
    st->f[0] = 0.0;
    if (!sh_kit_unit_up(u)) return;
    double gate = sh_kit_talent_bb(u, 0, "hp_ratio", 0.70);
    double cut = sh_kit_talent_bb(u, 0, "damage_resistance", 0.14);
    if (!(cut > 0.0)) return;
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, slot, NULL, 0, false, false, allies, SH_MAX_ALLIES);
    for (int32_t i = 0; i < an; i++) {
        if (sv_hp_ratio(b, &b->units[allies[i]]) > gate) {
            sh_kit_apply_protect(b, allies[i], cut, 0.75, slot);
        }
    }
}

static bool kit_char_492_quercu(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_quercu_1", "skchr_quercu_2", NULL, 2);
    ctx->st->i[0] = sel;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) { p->is_heal = false; p->dmg_type = SH_DMG_ARTS; }

    sv_hook(ctx, SH_HOOK_TICK, quercu_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.50);
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            sv_sp_cost(u, 25.0), sv_init_sp(u, 10.0), 0.0, &sb,
            quercu_heal_start, quercu_heal_end, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.aspd = sh_kit_bb(u, "attack_speed", 45.0);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
            sv_sp_cost(u, 22.0), sv_init_sp(u, 10.0), sv_dur(u, 15.0), &sb,
            quercu_heal_start, quercu_heal_end, NULL, NULL);
        if (sk) sk->on_attack = quercu_s2_atk;
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 58/65. Chestnut (char_4041_chnut) — ver-chnut.js
 * Wandering Medic. T0: ground allies receive * ep_heal_scale elem recovery.
 * S1: charges instant heal + boosted elem recovery on lowest-HP ally in range.
 * S2: +aspd, consecutive heals on same target multiplied by heal_continuously_scale.
 * ------------------------------------------------------------------------- */
static void chnut_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, true, false, allies, SH_MAX_ALLIES);
    if (an <= 0) an = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, false, allies, SH_MAX_ALLIES);
    if (an <= 0) return;
    sh_kit_sort_targets(b, u->slot, allies, an, SH_SORT_LOWEST_HP_RATIO);
    int32_t pt = allies[0];
    double atk = sh_unit_stats_fast(b, u)->atk;
    double ratio = sh_kit_trait_bb(u, "ep_heal_ratio", 0.50);
    double gscale = sh_unit_is_flying_fast(b, &b->units[pt]) ? 1.0 : sh_kit_talent_bb(u, 0, "ep_heal_scale", 1.25);
    double tscale = sh_kit_bb(u, "trait_scale", 1.80);
    sh_kit_heal(b, u->slot, pt, atk, false, 0.0, false);
    sh_kit_heal_elem(b, pt, SH_ELEM_COUNT, atk * ratio * tscale * gscale);
}

static void chnut_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)b; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) st->i[1] = -1;
}

static void chnut_on_heal(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !sv_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShOpKitState *st = sh_kit_state(rt, slot);
    bool s2on = (st && st->i[0] == 2 && sh_kit_skill_active(rt, slot));
    bool repeat = s2on && (b->units[hc->target_slot].id == st->i[1]);
    double cont = sh_kit_bb(u, "attack@heal_continuously_scale", 1.40);
    if (repeat && cont != 1.0) hc->amount *= cont;
    double ratio = sh_kit_trait_bb(u, "ep_heal_ratio", 0.50);
    double gscale = sh_unit_is_flying_fast(b, &b->units[hc->target_slot]) ? 1.0 : sh_kit_talent_bb(u, 0, "ep_heal_scale", 1.25);
    double ep_amt = sh_unit_stats_fast(b, u)->atk * ratio * gscale * (repeat ? cont : 1.0);
    if (ep_amt > 0.0) sh_kit_heal_elem(b, hc->target_slot, SH_ELEM_COUNT, ep_amt);
    if (s2on && st) st->i[1] = b->units[hc->target_slot].id;
}

static bool kit_char_4041_chnut(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_chnut_1", "skchr_chnut_2", NULL, 2);
    ctx->st->i[0] = sel;
    ctx->st->i[1] = -1;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) { p->is_heal = true; p->dmg_type = SH_DMG_HEAL; }

    sv_hook(ctx, SH_HOOK_HEAL, chnut_on_heal, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
            sv_sp_cost(u, 7.0), sv_init_sp(u, 0.0), sv_max_charges(u, 2), false,
            chnut_s1_start, NULL, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.aspd = sh_kit_bb(u, "attack_speed", 45.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
            sv_sp_cost(u, 32.0), sv_init_sp(u, 15.0), sv_dur(u, 20.0), &sb,
            chnut_s2_start, NULL, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 59/65. Meteorite (char_219_meteo) — ver-meteo.js
 * T0: prob to boost attack ATK by (1+atk). Module trait: def_penetrate_fixed.
 * S1: charges atk_scale with splash radius 2.0.
 * S2: charges instant AoE phys burst (with T0 crit roll) + flat DEF debuff.
 * ------------------------------------------------------------------------- */
static void meteo_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, &tgt) <= 0) return;
    double sc = sh_kit_bb(u, "atk_scale", 2.00);
    double prob = sh_kit_talent_bb(u, 0, "prob", 0.30);
    double bonus = sh_kit_talent_bb(u, 0, "atk", 0.60);
    double mul = (prob > 0.0 && bonus > 0.0 && sh_rng_chance(&b->rng, prob)) ? (1.0 + bonus) : 1.0;
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc * mul);
    o.is_skill = true;
    sh_kit_deal_splash(b, u->slot, b->units[tgt].x, b->units[tgt].y, 2.0, &o, true, false, 0, NULL);
}

static void meteo_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, &tgt) <= 0) return;
    const ShAttackProfile *p = sh_unit_profile_ro(b, u);
    double rad = (p && p->splash_radius > 0.0) ? p->splash_radius : 1.1;
    double prob = sh_kit_talent_bb(u, 0, "prob", 0.30);
    double bonus = sh_kit_talent_bb(u, 0, "atk", 0.60);
    double mul = (prob > 0.0 && bonus > 0.0 && sh_rng_chance(&b->rng, prob)) ? (1.0 + bonus) : 1.0;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_radius(b, u->slot, b->units[tgt].x, b->units[tgt].y, rad, true, false, false, foes, SH_MAX_ENEMIES);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sh_kit_bb(u, "atk_scale", 2.80) * mul);
    o.is_skill = true;
    double def_cut = sh_kit_bb(u, "def", -330.0);
    double dur = sh_kit_bb(u, "duration", 10.0);
    for (int32_t i = 0; i < fn; i++) {
        sh_kit_deal_damage(b, u->slot, foes[i], &o);
        if (b->units[foes[i]].alive && def_cut != 0.0 && dur > 0.0) {
            ShKitBuffSpec db = {0};
            db.def_flat = def_cut;
            sh_kit_add_timed_buff(b, foes[i], u->slot, "meteo:def", dur, &db);
        }
    }
}

static void meteo_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot) return;
    ShUnit *u = &b->units[slot];
    double prob = sh_kit_talent_bb(u, 0, "prob", 0.30);
    double bonus = sh_kit_talent_bb(u, 0, "atk", 0.60);
    if (prob > 0.0 && bonus > 0.0 && sh_rng_chance(&b->rng, prob)) {
        hc->amount *= (1.0 + bonus);
    }
}

static bool kit_char_219_meteo(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_meteo_1", "skchr_meteo_2", NULL, 1);
    ctx->st->i[0] = sel;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p && !(p->splash_radius > 0.0)) p->splash_radius = 1.1;

    double pen = sh_kit_trait_bb(u, "def_penetrate_fixed", 0.0);
    if (pen > 0.0) {
        ShKitBuffSpec pb = {0};
        pb.def_ignore_flat = pen;
        pb.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "meteo:pierce", &pb);
    }
    sv_hook(ctx, SH_HOOK_HIT, meteo_on_hit, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            sv_sp_cost(u, 4.0), sv_init_sp(u, 0.0), sv_max_charges(u, 2), true,
            NULL, NULL, meteo_s1_atk, NULL);
    } else {
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 20.0), sv_init_sp(u, 10.0), sv_max_charges(u, 2), false,
            meteo_s2_start, NULL, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 60/65. Ju (char_4221_ju) — ver-ju.js
 * T0: fatal enemy hit puts enemy into DYING (slowed, unblockable, noHeal, dies after interval; killer gets +sp).
 *     Module: vs weight >= value -> dmg * atk_scale. Priority: heaviest.
 * S1: charges atk_scale vs enemies <= 50% HP.
 * S2: +atk, 2 targets, delayed extra phys hit (0.5s) on enemies in range < hp_ratio.
 * ------------------------------------------------------------------------- */
static void ju_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    double ex = sh_kit_bb(u, "atk_scale_s1", 2.20) - 1.0;
    if (!(ex > 0.0)) return;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
    for (int32_t i = 0; i < fn; i++) {
        if (sv_hp_ratio(b, &b->units[foes[i]]) <= 0.50 + 1e-9) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, ex);
            o.is_skill = true;
            sh_kit_deal_damage(b, u->slot, foes[i], &o);
            break;
        }
    }
}

static void ju_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) {
        int32_t mt = (int32_t)floor(sh_kit_bb(u, "attack@max_target_s2", 2.0));
        p->max_targets = mt > 1 ? mt : 2;
    }
    SvUnitAux *aux = sv_aux_get(b, u, true);
    if (aux) { aux->id_count = 0; aux->queue_count = 0; }
}

static void ju_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)dt; (void)ud;
    SvUnitAux *aux = sv_aux_get(b, u, true);
    if (!aux || !sh_kit_unit_up(u)) return;
    double gate = sh_kit_bb(u, "hp_ratio", 0.50);
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
    for (int32_t i = 0; i < fn; i++) {
        ShUnit *e = &b->units[foes[i]];
        if (!e->alive || !(sv_hp_ratio(b, e) < gate)) continue;
        bool seen = false;
        for (int32_t m = 0; m < aux->id_count; m++) if (aux->ids[m] == e->id) { seen = true; break; }
        if (!seen && aux->id_count < SV_SEEN_CAP && aux->queue_count < SV_QUEUE_CAP) {
            aux->ids[aux->id_count++] = e->id;
            aux->queue[aux->queue_count].target_id = e->id;
            aux->queue[aux->queue_count].until = b->time + 0.5;
            aux->queue_count++;
        }
    }
    int32_t w = 0;
    double ex_sc = sh_kit_bb(u, "atk_scale_s2_extra", 1.80);
    for (int32_t i = 0; i < aux->queue_count; i++) {
        if (b->time + 1e-9 < aux->queue[i].until) {
            aux->queue[w++] = aux->queue[i];
            continue;
        }
        for (int32_t j = 0; j < fn; j++) {
            ShUnit *e = &b->units[foes[j]];
            if (e->id == aux->queue[i].target_id && e->alive && sv_hp_ratio(b, e) < gate) {
                ShKitDmgOpts o;
                sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, ex_sc);
                o.is_skill = true;
                sh_kit_deal_damage(b, u->slot, foes[j], &o);
                break;
            }
        }
    }
    aux->queue_count = w;
}

static void ju_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_profile(b, u);
}

static void ju_on_fatal(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !sv_valid_slot(b, hc->unit_slot)) return;
    ShUnit *e = &b->units[hc->unit_slot];
    if (e->side != SH_SIDE_ENEMY || e->is_boss) return;
    if (hc->source_slot != slot && hc->credit_slot != slot) return;
    if (sh_kit_has_buff(b, hc->unit_slot, "saga:dying")) return;
    hc->prevented = true;
    ShUnit *u = &b->units[slot];
    double life = sh_kit_talent_bb(u, 0, "interval", 10.0);
    double ms = sh_kit_talent_bb(u, 0, "move_speed", -0.80);
    ShKitBuffSpec db = {0};
    db.move_mul = (1.0 + ms > 0.0) ? (1.0 + ms) : 0.05;
    db.flags = SH_FLAG_UNBLOCKABLE | SH_FLAG_HEAL_FREE | SH_FLAG_NO_HEAL;
    sh_kit_add_timed_buff(b, hc->unit_slot, slot, "saga:dying", life, &db);
}

static void ju_on_kill(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !sv_valid_slot(b, slot) || !sv_valid_slot(b, hc->target_slot)) return;
    if (!sh_kit_has_buff(b, hc->target_slot, "saga:dying")) return;
    double sp = sh_kit_talent_bb(&b->units[slot], 0, "sp", 2.0);
    if (sp > 0.0 && sv_valid_slot(b, hc->source_slot)) {
        sh_kit_grant_sp(sh_kit_runtime_for_battle(b), hc->source_slot, sp, SH_SP_REASON_GRANT);
    }
}

static void ju_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !sv_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    double sc = sh_kit_talent_bb(u, 0, "atk_scale", 1.0);
    double w_gate = sh_kit_talent_bb(u, 0, "value", 3.0);
    if (sc > 1.0 && sh_unit_stats_fast(b, &b->units[hc->target_slot])->mass_level >= w_gate) {
        hc->amount *= sc;
    }
}

static bool kit_char_4221_ju(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_ju_1", "skchr_ju_2", NULL, 2);
    ctx->st->i[0] = sel;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) p->priority = SH_PRIO_HEAVIEST;

    sv_hook(ctx, SH_HOOK_FATAL, ju_on_fatal, (void *)(intptr_t)u->slot, 0, false);
    sv_hook(ctx, SH_HOOK_KILL, ju_on_kill, (void *)(intptr_t)u->slot, 0, false);
    sv_hook(ctx, SH_HOOK_HIT, ju_on_hit, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 8.0), sv_init_sp(u, 0.0), sv_max_charges(u, 2), true,
            NULL, NULL, ju_s1_atk, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.70);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 32.0), sv_init_sp(u, 15.0), sv_dur(u, 25.0), &sb,
            ju_s2_start, ju_s2_end, ju_s2_tick, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 61/65. Istina (char_195_glassb) — ver-glassb.js
 * T0: -def, +aspd. S1: -bat. S2: +atk, 3 targets, wide range.
 * ------------------------------------------------------------------------- */
static void glassb_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    sv_apply_range(b, u, SV_GRID_CASTER_WIDE, 13);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) {
        int32_t mt = (int32_t)floor(sh_kit_bb(u, "attack@max_target", 3.0));
        p->max_targets = mt > 1 ? mt : 3;
    }
}

static void glassb_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_range(b, u);
    sv_restore_profile(b, u);
}

static bool kit_char_195_glassb(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_glassb_1", "skchr_glassb_2", NULL, 2);
    ctx->st->i[0] = sel;

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) p->dmg_type = SH_DMG_ARTS;

    ShKitBuffSpec t0 = {0};
    t0.def_pct = sh_kit_talent_bb(u, 0, "def", -0.35);
    t0.aspd = sh_kit_talent_bb(u, 0, "attack_speed", 18.0);
    t0.persist = true;
    sh_kit_add_buff(b, u->slot, u->slot, "glassb:talent", &t0);

    if (sel == 1) {
        const ShUnitBase *ub = sh_unit_base_ro(b, u);
        ShKitBuffSpec sb = {0};
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", -0.7), ub ? ub->bat : 1.9, false);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 30.0), sv_init_sp(u, 15.0), sv_dur(u, 25.0), &sb, NULL, NULL, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.55);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            sv_sp_cost(u, 50.0), sv_init_sp(u, 30.0), sv_dur(u, 25.0), &sb,
            glassb_s2_start, glassb_s2_end, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 62/65. Czerny (char_4047_pianst) — ver-pianst.js
 * T0: +resFlat; taking arts damage reflects arts = atk * atk_scale.
 * Trait (while skill active): attack/hit triggers bonus arts = atk * trait.atk_scale.
 * S1: arts attacks, +atk, resMul = 1 + magic_resistance.
 * S2: arts attacks, +max_hp, +taunt, stacks +atk when damaged, 3x3 arts burst on end.
 * ------------------------------------------------------------------------- */
static void pianst_arts_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) p->dmg_type = SH_DMG_ARTS;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) st->i[1] = 0;
}

static void pianst_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_profile(b, u);
}

static void pianst_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_profile(b, u);
    double sc = sh_kit_bb(u, "atk_scale", 2.50);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
    o.is_skill = true;
    sh_kit_deal_in_range(b, u->slot, SV_GRID_3X3, 9, &o, true, false, 0, NULL);
    sh_kit_remove_buff_tag(b, u->slot, "pianst:stack");
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) st->i[1] = 0;
}

static void pianst_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShOpKitState *st = sh_kit_state(rt, slot);
    if (!st || st->i[2]) return; /* recursion guard */

    if (hc->target_slot == slot && hc->dmg_type == SH_DMG_ARTS &&
        sv_valid_slot(b, hc->source_slot) && b->units[hc->source_slot].side == SH_SIDE_ENEMY &&
        b->units[hc->source_slot].alive) {
        double echo = sh_kit_talent_bb(u, 0, "atk_scale", 0.50);
        if (echo > 0.0) {
            st->i[2] = 1;
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, echo);
            o.is_skill = true;
            sh_kit_deal_damage(b, slot, hc->source_slot, &o);
            st->i[2] = 0;
        }
    }

    double tsc = sh_kit_trait_bb(u, "atk_scale", 0.0);
    if (tsc > 0.0 && sh_kit_skill_active(rt, slot)) {
        int32_t other = -1;
        if (hc->source_slot == slot && sv_valid_slot(b, hc->target_slot) && b->units[hc->target_slot].side == SH_SIDE_ENEMY) {
            other = hc->target_slot;
        } else if (hc->target_slot == slot && sv_valid_slot(b, hc->source_slot) && b->units[hc->source_slot].side == SH_SIDE_ENEMY) {
            other = hc->source_slot;
        }
        if (other >= 0 && b->units[other].alive) {
            st->i[2] = 1;
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, tsc);
            o.is_skill = true;
            sh_kit_deal_damage(b, slot, other, &o);
            st->i[2] = 0;
        }
    }
}

static void pianst_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->target_slot != slot || !(hc->amount > 0.0)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShOpKitState *st = sh_kit_state(rt, slot);
    if (!st || st->i[0] != 2 || !sh_kit_skill_active(rt, slot)) return;
    if (!sv_valid_slot(b, hc->source_slot) || b->units[hc->source_slot].side != SH_SIDE_ENEMY) return;
    ShUnit *u = &b->units[slot];
    int32_t cap = (int32_t)floor(sh_kit_bb(u, "max_stack_cnt", 10.0));
    double per = sh_kit_bb(u, "atk", 0.15);
    if (per > 0.0 && st->i[1] < cap) {
        st->i[1]++;
        ShKitBuffSpec sb = {0};
        sb.atk_pct = per * (double)st->i[1];
        sh_kit_add_buff(b, slot, slot, "pianst:stack", &sb);
    }
}

static bool kit_char_4047_pianst(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_pianst_1", "skchr_pianst_2", NULL, 2);
    ctx->st->i[0] = sel;
    ctx->st->i[1] = 0;
    ctx->st->i[2] = 0;

    ShKitBuffSpec t0 = {0};
    t0.res_flat = sh_kit_talent_bb(u, 0, "magic_resistance", 15.0);
    t0.persist = true;
    if (t0.res_flat != 0.0) sh_kit_add_buff(b, u->slot, u->slot, "pianst:echo", &t0);

    sv_hook(ctx, SH_HOOK_HIT, pianst_on_hit, (void *)(intptr_t)u->slot, 0, false);
    sv_hook(ctx, SH_HOOK_DAMAGED, pianst_on_damaged, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.55);
        sb.res_mul = 1.0 + sh_kit_bb(u, "magic_resistance", 0.65);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 30.0), sv_init_sp(u, 15.0), sv_dur(u, 25.0), &sb,
            pianst_arts_start, pianst_s1_end, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.hp_pct = sh_kit_bb(u, "max_hp", 0.60);
        sb.taunt = sh_kit_bb(u, "taunt_level", 1.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 35.0), sv_init_sp(u, 20.0), sv_dur(u, 20.0), &sb,
            pianst_arts_start, pianst_s2_end, NULL, NULL);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 63/65. Hbound (char_4232_hbound) — ver-hbound.js
 * Alchemist: S1/S2 throw alchemy zones (pulsing ground arts DoT + slow; S2 bonus vs heavy weight >= value).
 * T0: ground enemies inside active zone suffer hit-rate cut (hitrate / heavy_hitrate).
 * Module: active zone > 0 -> +sp_recovery_per_sec.
 * ------------------------------------------------------------------------- */
static void hbound_zone_hit_cut(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)ud;
    if (!b || !hc || !sv_valid_slot(b, hc->source_slot)) return;
    ShUnit *src = &b->units[hc->source_slot];
    if (src->side != SH_SIDE_ENEMY || sh_unit_is_flying_fast(b, src)) return;
    if (hc->dmg_type != SH_DMG_PHYS && hc->dmg_type != SH_DMG_ARTS) return;
    double cut = 0.0;
    double w = sh_unit_stats_fast(b, src)->mass_level;
    for (int32_t i = 0; i < SV_ZONE_CAP; i++) {
        SvHboundZone *z = &g_sv_hbound_zones[i];
        if (!z->active || z->battle != b) continue;
        if (b->tick_count < z->last_tick || b->time > z->until + 1e-9) { z->active = false; continue; }
        z->last_tick = b->tick_count;
        double dx = src->x - z->x, dy = src->y - z->y;
        if (dx * dx + dy * dy <= z->radius * z->radius + 1e-9) {
            double c = (w >= z->heavy_at) ? z->heavy_cut : z->cut;
            if (c > cut) cut = c;
        }
    }
    if (cut > 0.0 && sh_rng_chance(&b->rng, cut > 1.0 ? 1.0 : cut)) {
        hc->cancel = true;
        hc->stop_propagation = true;
    }
}

static void hbound_zone_pulse(ShBattle *b, int32_t caster_slot, double x, double y,
                              double radius, int32_t pulse_idx, void *ud) {
    (void)pulse_idx; (void)ud;
    if (!b || !sv_valid_slot(b, caster_slot)) return;
    ShUnit *u = &b->units[caster_slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    bool heavy_skill = (st && st->i[0] == 2);
    double scale = sh_kit_bb(u, "atk_scale", 0.65);
    double hscale = heavy_skill ? sh_kit_bb(u, "heavy_atk_scale", 0.50) : 0.0;
    double hat = sh_kit_bb(u, "value", 3.0);
    double slow = fabs(sh_kit_bb(u, "move_speed", -0.35));
    double iv = sh_kit_bb(u, "interval", 1.0);
    double atk = sh_unit_stats_fast(b, u)->atk;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_radius(b, caster_slot, x, y, radius, false, true, false, foes, SH_MAX_ENEMIES);
    for (int32_t i = 0; i < fn; i++) {
        ShUnit *e = &b->units[foes[i]];
        bool heavy = heavy_skill && (sh_unit_stats_fast(b, e)->mass_level >= hat);
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 0.0);
        o.flat_amount = atk * (scale + (heavy ? hscale : 0.0));
        o.is_skill = true;
        o.is_dot = true;
        sh_kit_deal_damage(b, caster_slot, foes[i], &o);
        if (e->alive && slow > 0.0 && (!heavy_skill || heavy)) {
            sh_kit_apply_status(b, foes[i], caster_slot, SH_STATUS_SLOW, iv + 0.25, slow);
        }
    }
}

static void hbound_zone_end(ShBattle *b, int32_t caster_slot, double x, double y, double radius, void *ud) {
    (void)x; (void)y; (void)radius; (void)ud;
    if (!b || !sv_valid_slot(b, caster_slot)) return;
    ShOpKitState *st = sh_kit_state(sh_kit_runtime_for_battle(b), caster_slot);
    if (st && st->i[1] > 0) st->i[1]--;
}

static void hbound_throw_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    int32_t tgt = -1;
    double x = u->x, y = u->y;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, &tgt) > 0) {
        x = b->units[tgt].x;
        y = b->units[tgt].y;
    } else {
        int32_t dr = 0, dc = 0;
        sh_dir_vec((ShDir)u->dir, &dr, &dc);
        x += (double)dc;
        y += (double)dr;
    }
    double dur = sh_kit_bb(u, "projectile_delay_time", 8.0);
    double iv = sh_kit_bb(u, "interval", 1.0);
    double rad = sh_kit_bb(u, "projectile_range", 1.5);
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) st->i[1]++;

    for (int32_t i = 0; i < SV_ZONE_CAP; i++) {
        if (!g_sv_hbound_zones[i].active || g_sv_hbound_zones[i].battle != b ||
            b->time > g_sv_hbound_zones[i].until + 1e-9) {
            g_sv_hbound_zones[i].active = true;
            g_sv_hbound_zones[i].battle = b;
            g_sv_hbound_zones[i].owner_slot = u->slot;
            g_sv_hbound_zones[i].owner_id = u->id;
            g_sv_hbound_zones[i].last_tick = b->tick_count;
            g_sv_hbound_zones[i].x = x;
            g_sv_hbound_zones[i].y = y;
            g_sv_hbound_zones[i].radius = rad;
            g_sv_hbound_zones[i].until = b->time + dur;
            g_sv_hbound_zones[i].cut = fabs(sh_kit_talent_bb(u, 0, "hitrate", -0.15));
            g_sv_hbound_zones[i].heavy_cut = fabs(sh_kit_talent_bb(u, 0, "heavy_hitrate", -0.30));
            g_sv_hbound_zones[i].heavy_at = sh_kit_talent_bb(u, 0, "value", 3.0);
            break;
        }
    }

    ShKitZoneCfg zc = {0};
    zc.x = x;
    zc.y = y;
    zc.radius = rad;
    zc.duration = dur;
    zc.interval = iv > 0.05 ? iv : 1.0;
    zc.stop_on_caster_death = false;
    zc.on_pulse = hbound_zone_pulse;
    zc.on_end = hbound_zone_end;
    sh_kit_register_zone(sh_kit_runtime_for_battle(b), u->slot, &zc);
}

static void hbound_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    double sp_per = sh_kit_talent_bb(u, 2, "sp_recovery_per_sec",
                                     sh_kit_module_bb(u, "sp_recovery_per_sec", 0.0));
    if (st && sp_per > 0.0) {
        ShKitBuffSpec sb = {0};
        sb.sp_recovery_flat = sp_per;
        sh_kit_hold_buff(b, slot, slot, "hbound:sp", sh_kit_unit_up(u) && st->i[1] > 0, &sb);
    }
}

static bool kit_char_4232_hbound(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    int32_t sel = sv_sel_skill(ctx, "skchr_hbound_1", "skchr_hbound_2", NULL, 2);
    ctx->st->i[0] = sel;
    ctx->st->i[1] = 0;

    if (sh_kit_once(ctx->rt, "hbound:zones")) {
        sv_hook(ctx, SH_HOOK_HIT, hbound_zone_hit_cut, NULL, 300, false);
    }
    sv_hook(ctx, SH_HOOK_TICK, hbound_on_tick, (void *)(intptr_t)u->slot, 0, false);

    sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
        sv_sp_cost(u, 15.0), sv_init_sp(u, 8.0), sv_max_charges(u, 2), false,
        hbound_throw_start, NULL, NULL, NULL);
    return true;
}

/* -------------------------------------------------------------------------
 * 64/65. Fang the Fire-sharpened (char_1036_fang2) — ver-fang2.js
 * Charger Vanguard (+1 DP on kill). S1: charges 2-hit atk_scale, bonus DP on kill.
 * S2: ON_DEPLOY duration (14-18s), +atk, +def, +blockCnt, hitAllBlocked.
 * ------------------------------------------------------------------------- */
static void fang2_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, &tgt) <= 0) return;
    double sc = sh_kit_bb(u, "atk_scale", 1.50);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
    o.is_skill = true;
    sh_kit_deal_damage(b, u->slot, tgt, &o);
    if (!b->units[tgt].alive) {
        double extra = sh_kit_bb(u, "cost", 2.0);
        if (extra > 0.0) sh_kit_add_dp(b, u->slot, extra);
    }
}

static void fang2_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sv_save_profile(b, u);
    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) {
        int32_t bc = sh_unit_stats_fast(b, u)->block_cnt;
        p->max_targets = bc > 1 ? bc : 2;
    }
}

static void fang2_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sv_restore_profile(b, u);
}

static bool kit_char_1036_fang2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = sv_sel_skill(ctx, "skchr_fang2_1", "skchr_fang2_2", NULL, 2);
    ctx->st->i[0] = sel;

    /* Charger trait: +1 DP on kill */
    ShTraitModSpec dk = { .kind = SH_TRAIT_MOD_DP_ON_KILL, .value = sh_kit_trait_bb(u, "cost", 1.0) };
    sh_kit_install_trait_mod(ctx->rt, u->slot, &dk);

    if (sel == 1) {
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 6.0), sv_init_sp(u, 0.0), sv_max_charges(u, 2), true,
            NULL, NULL, fang2_s1_atk, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.70);
        sb.def_pct = sh_kit_bb(u, "def", 0.70);
        sb.block_cnt = sh_kit_bb(u, "block_cnt", 1.0);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_NEVER, SH_SP_NONE,
            0.0, 0.0, sv_dur(u, 18.0), &sb, fang2_s2_start, fang2_s2_end, NULL, NULL);
        sv_hook(ctx, SH_HOOK_DEPLOY, sv_on_deploy_activate_cb, (void *)(intptr_t)u->slot, 0, false);
        sv_activate_deploy_skill(sk, b, u);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * 65/65. "Big Ugly Thing" / Cranky Ironhide (char_618_acrbot) — ver-acrbot.js
 * Juggernaut (noHeal), hitAllBlocked. T0: death arts explosion + stun (radius 1.7).
 * T1: +rangeExtend, +blockCnt. Module: damage_scale reduction vs blocked enemies.
 * S1: cleanses & immune to abnormal statuses, -bat, +atk, +max_hp, attacks hit enemies + nearby allies.
 * ------------------------------------------------------------------------- */
static void acrbot_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sh_kit_cleanse_abnormal(b, u->slot);
}

static void acrbot_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    /* During S1, also strikes nearby allies in range if fewer enemies than swing count */
    int32_t blk = sh_unit_stats_fast(b, u)->block_cnt;
    if (blk < 1) blk = 1;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, false, true, false, foes, SH_MAX_ENEMIES);
    int32_t rem = blk - fn;
    if (rem <= 0) return;
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, true, false, allies, SH_MAX_ALLIES);
    if (an <= 0) return;
    sh_kit_sort_targets(b, u->slot, allies, an, SH_SORT_NEAREST_SRC);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 1.0);
    o.is_attack = true;
    o.is_skill = true;
    for (int32_t i = 0; i < an && i < rem; i++) {
        sh_kit_deal_damage(b, u->slot, allies[i], &o);
    }
}

static void acrbot_before_status(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->target_slot != slot) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (sh_kit_skill_active(rt, slot) && sv_is_abnormal(hc->status)) {
        hc->cancel = true;
    }
}

static void acrbot_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->target_slot != slot || !sv_valid_slot(b, hc->source_slot)) return;
    ShUnit *u = &b->units[slot];
    double cut = sh_kit_trait_bb(u, "damage_scale", 1.0);
    if (cut > 0.0 && cut < 1.0 && b->units[hc->source_slot].blocked_by == slot) {
        hc->mul *= cut;
    }
}

static void acrbot_on_death(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !sv_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    double sc = sh_kit_talent_bb(u, 0, "atk_scale", 3.0);
    double stun = sh_kit_talent_bb(u, 0, "stun", 4.0);
    double rad = sh_kit_talent_bb(u, 0, "projectile_range", 1.7);
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_radius(b, slot, u->x, u->y, rad, true, false, false, foes, SH_MAX_ENEMIES);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
    o.is_skill = true;
    for (int32_t i = 0; i < fn; i++) {
        sh_kit_deal_damage(b, slot, foes[i], &o);
        if (b->units[foes[i]].alive && stun > 0.0) sh_kit_apply_status(b, foes[i], slot, SH_STATUS_STUN, stun, 0.0);
    }
}

static bool kit_char_618_acrbot(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ctx->st->i[0] = 1;

    /* Juggernaut unhealable + T1 rangeExtend & blockCnt */
    ShKitBuffSpec ch = {0};
    ch.flags = SH_FLAG_NO_HEAL;
    ch.range_extend = sh_kit_talent_bb(u, 1, "ability_range_forward_extend", 1.0);
    ch.block_cnt = sh_kit_talent_bb(u, 1, "block_cnt", 1.0);
    ch.persist = true;
    sh_kit_add_buff(b, u->slot, u->slot, "acrbot:chief", &ch);

    ShAttackProfile *p = sv_profile_mut(b, u);
    if (p) {
        int32_t bc = sh_unit_stats_fast(b, u)->block_cnt;
        p->max_targets = bc > 1 ? bc : 3;
    }

    sv_hook(ctx, SH_HOOK_BEFORE_STATUS, acrbot_before_status, (void *)(intptr_t)u->slot, 0, false);
    sv_hook(ctx, SH_HOOK_HIT, acrbot_on_hit, (void *)(intptr_t)u->slot, 0, false);
    sv_hook(ctx, SH_HOOK_DEATH, acrbot_on_death, (void *)(intptr_t)u->slot, 0, false);

    const ShUnitBase *ub = sh_unit_base_ro(b, u);
    ShKitBuffSpec sb = {0};
    sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", -0.5), ub ? ub->bat : 1.6, false);
    sb.atk_pct = sh_kit_bb(u, "atk", 1.20);
    sb.hp_pct = sh_kit_bb(u, "max_hp", 0.50);
    ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
        sv_sp_cost(u, 30.0), sv_init_sp(u, 15.0), sv_dur(u, 20.0), &sb,
        acrbot_s1_start, NULL, NULL, NULL);
    if (sk) sk->on_attack = acrbot_s1_atk;
    return true;
}

/* -------------------------------------------------------------------------
 * Generic Reserve Stand-Ins (char_600_cpione .. char_607_cspec)
 * Covers skcom_charge_cost, skcom_atk_up, skcom_def_up, skcom_magic_rage,
 * skcom_heal_up, skcom_born_up + unconditional stat talent 0.
 * ------------------------------------------------------------------------- */
static void reserve_dp_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    double cost = sh_kit_bb(u, "cost", 12.0);
    if (cost > 0.0) sh_kit_add_dp(b, u->slot, cost);
}

static bool kit_char_60x_generic(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShKitBuffSpec t0 = {0};
    t0.atk_pct = sh_kit_talent_bb(u, 0, "atk", 0.0);
    t0.def_pct = sh_kit_talent_bb(u, 0, "def", 0.0);
    t0.hp_pct  = sh_kit_talent_bb(u, 0, "max_hp", 0.0);
    t0.aspd    = sh_kit_talent_bb(u, 0, "attack_speed", 0.0);
    t0.persist = true;
    if (t0.atk_pct != 0.0 || t0.def_pct != 0.0 || t0.hp_pct != 0.0 || t0.aspd != 0.0) {
        sh_kit_add_buff(b, u->slot, u->slot, "talent:generic:0", &t0);
    }

    const char *sid = (ctx && ctx->skill_id) ? ctx->skill_id : "";
    if (strncmp(sid, "skcom_charge_cost", 17) == 0) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            sv_sp_cost(u, 41.0), sv_init_sp(u, 12.0), false, reserve_dp_start, NULL, NULL);
    } else if (strncmp(sid, "skcom_born_up", 13) == 0) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.30);
        sb.def_pct = sh_kit_bb(u, "def", 0.25);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_NEVER, SH_SP_NONE,
            0.0, 0.0, sv_dur(u, 10.0), &sb, NULL, NULL, NULL, NULL);
        sv_hook(ctx, SH_HOOK_DEPLOY, sv_on_deploy_activate_cb, (void *)(intptr_t)u->slot, 0, false);
        sv_activate_deploy_skill(sk, b, u);
    } else if (strncmp(sid, "skcom_heal_up", 13) == 0) {
        ShAttackProfile *p = sv_profile_mut(b, u);
        if (p) { p->is_heal = true; p->dmg_type = SH_DMG_HEAL; }
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.55);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
            sv_sp_cost(u, 35.0), sv_init_sp(u, 20.0), sv_dur(u, 30.0), &sb, NULL, NULL, NULL, NULL);
    } else if (strncmp(sid, "skcom_def_up", 12) == 0) {
        ShKitBuffSpec sb = {0};
        sb.def_pct = sh_kit_bb(u, "def", 0.35);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 40.0), sv_init_sp(u, 5.0), sv_dur(u, 35.0), &sb, NULL, NULL, NULL, NULL);
    } else if (strncmp(sid, "skcom_magic_rage", 16) == 0) {
        ShKitBuffSpec sb = {0};
        sb.aspd = sh_kit_bb(u, "attack_speed", 30.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 35.0), sv_init_sp(u, 5.0), sv_dur(u, 30.0), &sb, NULL, NULL, NULL, NULL);
    } else {
        /* skcom_atk_up[2/3] or fallback stat skill */
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.35);
        sb.def_pct = sh_kit_bb(u, "def", 0.0);
        sb.aspd    = sh_kit_bb(u, "attack_speed", 0.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sv_sp_cost(u, 37.0), sv_init_sp(u, 5.0), sv_dur(u, 30.0), &sb, NULL, NULL, NULL, NULL);
    }
    return true;
}

/* =========================================================================
 * PART 3: REGISTRATION OF ALL 65 OPERATORS (9 Stand-In + 56 Version)
 * ========================================================================= */

static void sv_reset_battle(const ShBattle *b, const ShKitRuntime *rt) {
    (void)rt;
    if (!b) return;
    for (int32_t i = 0; i < SV_AUX_CAP; i++) {
        if (g_sv_aux[i].in_use && g_sv_aux[i].battle == b) g_sv_aux[i].in_use = false;
    }
    for (int32_t i = 0; i < SV_ZONE_CAP; i++) {
        if (g_sv_hbound_zones[i].active && g_sv_hbound_zones[i].battle == b) g_sv_hbound_zones[i].active = false;
    }
    for (int32_t i = 0; i < SV_LURE_CAP; i++) {
        if (g_sv_lures[i].active && g_sv_lures[i].battle == b) g_sv_lures[i].active = false;
    }
    for (int32_t i = 0; i < SH_MAX_UNITS; i++) {
        if (g_sv_lure_rolls[i].battle == b) g_sv_lure_rolls[i].battle = NULL;
    }
}

SH_API void sh_opkits_register_standin_ver(ShOpKitRegistry *reg) {
    sh_kit_register_reset_cb(sv_reset_battle);
    bool is_full_registry = (reg && sh_opkit_count(reg) > 0);
    static const ShOpKitEntry k_entries[65] = {
        /* --- 9 Stand-In Operators (standin-*.js) --- */
        { .char_id = "char_609_acguad",  .chess_id = NULL, .tier = 0, .fn = kit_char_609_acguad,  .default_skill_id = "skchr_acguad_3" },
        { .char_id = "char_617_sharp2",  .chess_id = NULL, .tier = 0, .fn = kit_char_617_sharp2,  .default_skill_id = "skchr_sharp2_1" },
        { .char_id = "char_615_acspec",  .chess_id = NULL, .tier = 0, .fn = kit_char_615_acspec,  .default_skill_id = "skchr_acspec_3" },
        { .char_id = "char_613_acmedc",  .chess_id = NULL, .tier = 0, .fn = kit_char_613_acmedc,  .default_skill_id = "skchr_acmedc_3" },
        { .char_id = "char_610_acfend",  .chess_id = NULL, .tier = 0, .fn = kit_char_610_acfend,  .default_skill_id = "skchr_acfend_3" },
        { .char_id = "char_608_acpion",  .chess_id = NULL, .tier = 0, .fn = kit_char_608_acpion,  .default_skill_id = "skchr_acpion_3" },
        { .char_id = "char_611_acnipe",  .chess_id = NULL, .tier = 0, .fn = kit_char_611_acnipe,  .default_skill_id = "skchr_acnipe_3" },
        { .char_id = "char_612_accast",  .chess_id = NULL, .tier = 0, .fn = kit_char_612_accast,  .default_skill_id = "skchr_accast_3" },
        { .char_id = "char_614_acsupo",  .chess_id = NULL, .tier = 0, .fn = kit_char_614_acsupo,  .default_skill_id = "skchr_acsupo_3" },

        /* --- 56 Version / 4-5 Star Operators (ver-*.js) --- */
        { .char_id = "char_198_blackd",  .chess_id = NULL, .tier = 0, .fn = kit_char_198_blackd,  .default_skill_id = "skchr_blackd_2" },
        { .char_id = "char_133_mm",      .chess_id = NULL, .tier = 0, .fn = kit_char_133_mm,      .default_skill_id = "skchr_mm_2" },
        { .char_id = "char_109_fmout",   .chess_id = NULL, .tier = 0, .fn = kit_char_109_fmout,   .default_skill_id = "skchr_fmout_2" },
        { .char_id = "char_215_mantic",  .chess_id = NULL, .tier = 0, .fn = kit_char_215_mantic,  .default_skill_id = "skchr_mantic_2" },
        { .char_id = "char_230_savage",  .chess_id = NULL, .tier = 0, .fn = kit_char_230_savage,  .default_skill_id = "skchr_savage_2" },
        { .char_id = "char_4004_pudd",   .chess_id = NULL, .tier = 0, .fn = kit_char_4004_pudd,   .default_skill_id = "skchr_pudd_2" },
        { .char_id = "char_4119_wanqin", .chess_id = NULL, .tier = 0, .fn = kit_char_4119_wanqin, .default_skill_id = "skchr_wanqin_2" },
        { .char_id = "char_304_zebra",   .chess_id = NULL, .tier = 0, .fn = kit_char_304_zebra,   .default_skill_id = "skchr_zebra_2" },
        { .char_id = "char_348_ceylon",  .chess_id = NULL, .tier = 0, .fn = kit_char_348_ceylon,  .default_skill_id = "skchr_ceylon_2" },
        { .char_id = "char_271_spikes",  .chess_id = NULL, .tier = 0, .fn = kit_char_271_spikes,  .default_skill_id = "skchr_spikes_2" },
        { .char_id = "char_422_aurora",  .chess_id = NULL, .tier = 0, .fn = kit_char_422_aurora,  .default_skill_id = "skchr_aurora_2" },
        { .char_id = "char_243_waaifu",  .chess_id = NULL, .tier = 0, .fn = kit_char_243_waaifu,  .default_skill_id = "skchr_waaifu_2" },
        { .char_id = "char_4045_heidi",  .chess_id = NULL, .tier = 0, .fn = kit_char_4045_heidi,  .default_skill_id = "skchr_heidi_2" },
        { .char_id = "char_449_glider",  .chess_id = NULL, .tier = 0, .fn = kit_char_449_glider,  .default_skill_id = "skchr_glider_2" },
        { .char_id = "char_218_cuttle",  .chess_id = NULL, .tier = 0, .fn = kit_char_218_cuttle,  .default_skill_id = "skchr_cuttle_2" },
        { .char_id = "char_355_ethan",   .chess_id = NULL, .tier = 0, .fn = kit_char_355_ethan,   .default_skill_id = "skchr_ethan_2" },
        { .char_id = "char_135_halo",    .chess_id = NULL, .tier = 0, .fn = kit_char_135_halo,    .default_skill_id = "skchr_halo_2" },
        { .char_id = "char_473_mberry",  .chess_id = NULL, .tier = 0, .fn = kit_char_473_mberry,  .default_skill_id = "skchr_mberry_2" },
        { .char_id = "char_345_folnic",  .chess_id = NULL, .tier = 0, .fn = kit_char_345_folnic,  .default_skill_id = "skchr_folnic_2" },
        { .char_id = "char_328_cammou",  .chess_id = NULL, .tier = 0, .fn = kit_char_328_cammou,  .default_skill_id = "skchr_cammou_2" },
        { .char_id = "char_194_leto",    .chess_id = NULL, .tier = 0, .fn = kit_char_194_leto,    .default_skill_id = "skchr_leto_2" },
        { .char_id = "char_499_kaitou",  .chess_id = NULL, .tier = 0, .fn = kit_char_499_kaitou,  .default_skill_id = "skchr_kaitou_2" },
        { .char_id = "char_129_bluep",   .chess_id = NULL, .tier = 0, .fn = kit_char_129_bluep,   .default_skill_id = "skchr_bluep_2" },
        { .char_id = "char_1027_greyy2", .chess_id = NULL, .tier = 0, .fn = kit_char_1027_greyy2, .default_skill_id = "skchr_greyy2_2" },
        { .char_id = "char_4222_taraxa", .chess_id = NULL, .tier = 0, .fn = kit_char_4222_taraxa, .default_skill_id = "skchr_taraxa_2" },
        { .char_id = "char_484_robrta",  .chess_id = NULL, .tier = 0, .fn = kit_char_484_robrta,  .default_skill_id = "skchr_robrta_2" },
        { .char_id = "char_455_nothin",  .chess_id = NULL, .tier = 0, .fn = kit_char_455_nothin,  .default_skill_id = "skchr_nothin_2" },
        { .char_id = "char_488_buildr",  .chess_id = NULL, .tier = 0, .fn = kit_char_488_buildr,  .default_skill_id = "skchr_buildr_2" },
        { .char_id = "char_347_jaksel",  .chess_id = NULL, .tier = 0, .fn = kit_char_347_jaksel,  .default_skill_id = "skchr_jaksel_2" },
        { .char_id = "char_193_frostl",  .chess_id = NULL, .tier = 0, .fn = kit_char_193_frostl,  .default_skill_id = "skchr_frostl_2" },
        { .char_id = "char_325_bison",   .chess_id = NULL, .tier = 0, .fn = kit_char_325_bison,   .default_skill_id = "skchr_bison_2" },
        { .char_id = "char_4031_liesel", .chess_id = NULL, .tier = 0, .fn = kit_char_4031_liesel, .default_skill_id = "skchr_liesel_2" },
        { .char_id = "char_4165_ctrail", .chess_id = NULL, .tier = 0, .fn = kit_char_4165_ctrail, .default_skill_id = "skchr_ctrail_2" },
        { .char_id = "char_4147_mitm",   .chess_id = NULL, .tier = 0, .fn = kit_char_4147_mitm,   .default_skill_id = "skchr_mitm_2" },
        { .char_id = "char_333_sidero",  .chess_id = NULL, .tier = 0, .fn = kit_char_333_sidero,  .default_skill_id = "skchr_sidero_2" },
        { .char_id = "char_4224_turdus", .chess_id = NULL, .tier = 0, .fn = kit_char_4224_turdus, .default_skill_id = "skchr_turdus_2" },
        { .char_id = "char_4245_alga",   .chess_id = NULL, .tier = 0, .fn = kit_char_4245_alga,   .default_skill_id = "skchr_alga_2" },
        { .char_id = "char_185_frncat",  .chess_id = NULL, .tier = 0, .fn = kit_char_185_frncat,  .default_skill_id = "skchr_frncat_1" },
        { .char_id = "char_367_swllow",  .chess_id = NULL, .tier = 0, .fn = kit_char_367_swllow,  .default_skill_id = "skchr_swllow_2" },
        { .char_id = "char_346_aosta",   .chess_id = NULL, .tier = 0, .fn = kit_char_346_aosta,   .default_skill_id = "skchr_aosta_2" },
        { .char_id = "char_4198_christ", .chess_id = NULL, .tier = 0, .fn = kit_char_4198_christ, .default_skill_id = "skchr_christ_2" },
        { .char_id = "char_274_astesi",  .chess_id = NULL, .tier = 0, .fn = kit_char_274_astesi,  .default_skill_id = "skchr_astesi_2" },
        { .char_id = "char_4066_highmo", .chess_id = NULL, .tier = 0, .fn = kit_char_4066_highmo, .default_skill_id = "skchr_highmo_2" },
        { .char_id = "char_4177_brigid", .chess_id = NULL, .tier = 0, .fn = kit_char_4177_brigid, .default_skill_id = "skchr_brigid_2" },
        { .char_id = "char_4203_kichi",  .chess_id = NULL, .tier = 0, .fn = kit_char_4203_kichi,  .default_skill_id = "skchr_kichi_2" },
        { .char_id = "char_1037_amiya3", .chess_id = NULL, .tier = 0, .fn = kit_char_1037_amiya3, .default_skill_id = "skchr_amiya3_2" },
        { .char_id = "char_4166_varkis", .chess_id = NULL, .tier = 0, .fn = kit_char_4166_varkis, .default_skill_id = "skchr_varkis_2" },
        { .char_id = "char_492_quercu",  .chess_id = NULL, .tier = 0, .fn = kit_char_492_quercu,  .default_skill_id = "skchr_quercu_2" },
        { .char_id = "char_4041_chnut",  .chess_id = NULL, .tier = 0, .fn = kit_char_4041_chnut,  .default_skill_id = "skchr_chnut_2" },
        { .char_id = "char_219_meteo",   .chess_id = NULL, .tier = 0, .fn = kit_char_219_meteo,   .default_skill_id = "skchr_meteo_1" },
        { .char_id = "char_4221_ju",     .chess_id = NULL, .tier = 0, .fn = kit_char_4221_ju,     .default_skill_id = "skchr_ju_2" },
        { .char_id = "char_195_glassb",  .chess_id = NULL, .tier = 0, .fn = kit_char_195_glassb,  .default_skill_id = "skchr_glassb_2" },
        { .char_id = "char_4047_pianst", .chess_id = NULL, .tier = 0, .fn = kit_char_4047_pianst, .default_skill_id = "skchr_pianst_2" },
        { .char_id = "char_4232_hbound", .chess_id = NULL, .tier = 0, .fn = kit_char_4232_hbound, .default_skill_id = "skchr_hbound_2" },
        { .char_id = "char_1036_fang2",  .chess_id = NULL, .tier = 0, .fn = kit_char_1036_fang2,  .default_skill_id = "skchr_fang2_2" },
        { .char_id = "char_618_acrbot",  .chess_id = NULL, .tier = 0, .fn = kit_char_618_acrbot,  .default_skill_id = "skchr_acrbot_1" }
    };
    sh_opkit_register_batch(reg, k_entries, 65);
    if (is_full_registry) {
        static const ShOpKitEntry k_reserves[8] = {
            { .char_id = "char_600_cpione", .chess_id = NULL, .tier = 0, .fn = kit_char_60x_generic, .default_skill_id = "skcom_charge_cost[3]" },
            { .char_id = "char_601_cguard", .chess_id = NULL, .tier = 0, .fn = kit_char_60x_generic, .default_skill_id = "skcom_atk_up[3]" },
            { .char_id = "char_602_cdfend", .chess_id = NULL, .tier = 0, .fn = kit_char_60x_generic, .default_skill_id = "skcom_def_up[3]" },
            { .char_id = "char_603_csnipe", .chess_id = NULL, .tier = 0, .fn = kit_char_60x_generic, .default_skill_id = "skcom_atk_up[3]" },
            { .char_id = "char_604_ccast",  .chess_id = NULL, .tier = 0, .fn = kit_char_60x_generic, .default_skill_id = "skcom_magic_rage[3]" },
            { .char_id = "char_605_cmedic", .chess_id = NULL, .tier = 0, .fn = kit_char_60x_generic, .default_skill_id = "skcom_heal_up[3]" },
            { .char_id = "char_606_csuppo", .chess_id = NULL, .tier = 0, .fn = kit_char_60x_generic, .default_skill_id = "skcom_magic_rage[3]" },
            { .char_id = "char_607_cspec",  .chess_id = NULL, .tier = 0, .fn = kit_char_60x_generic, .default_skill_id = "skcom_born_up[2]" }
        };
        sh_opkit_register_batch(reg, k_reserves, 8);
    }
}
