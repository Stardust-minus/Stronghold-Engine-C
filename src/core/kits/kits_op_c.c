/* src/core/kits/kits_op_c.c — Pure-C23 1:1 Port of 6-Star DIY Operator Kits
 * Batch 3 (op-pallas.js through op-zuole.js, 26 operators alphabetically).
 *
 * Zero-per-tick-malloc, deterministic IEEE-754 implementation using sh_kits_shared.h.
 * Registers all 26 operator kits via sh_opkits_register_op_c().
 */

#include "stronghold/sh_kits_shared.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void sh_battle_kill_unit(ShBattle *b, int32_t unit_slot, int32_t killer_slot);

/* =========================================================================
 * Section 0: Shared Internal Helpers & Zero-Malloc Auxiliary Pools
 * ========================================================================= */

#define OC_AUX_CAP        128
#define OC_LIST_CAP       32
#define OC_TILE_CAP       64
#define OC_STONE_CAP      32
#define OC_DOT_CAP        512
#define OC_RUPTURE_CAP    128
#define OC_BULLET_CAP     32
#define OC_TRIG_CAP       32
#define OC_STEAL_CAP      32
#define OC_MARK_CAP       128

typedef struct OcMarkEntry {
    int32_t enemy_id;
    int32_t count;
    int32_t r;
    int32_t c;
    int32_t last_key;
    double value;
    double until;
} OcMarkEntry;

typedef struct OcBullet {
    bool active;
    double x;
    double y;
    double vx;
    double vy;
    double life;
    double atk;
} OcBullet;

typedef struct OcStoneNode {
    bool active;
    bool is_follower;
    bool activated;
    bool h_conn;
    bool v_conn;
    int32_t r;
    int32_t c;
    int32_t token_slot;
    int32_t token_id;
    int32_t stacks;
    uint32_t seq;
} OcStoneNode;

typedef struct OcUnitAux {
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

    /* Attack/kill/heal/taken edge trackers */
    int32_t last_attacks;
    int32_t last_kills;
    double last_heal;
    double last_taken;
    int32_t last_deploy_seq;

    /* Scratch scalars & flags */
    double f[16];
    int32_t i[16];
    uint32_t bits;

    /* Per-unit mark / target / tile lists */
    OcMarkEntry marks[OC_MARK_CAP];
    int32_t mark_count;

    int32_t tile_keys[OC_TILE_CAP];
    int32_t tile_count;

    /* Sub-structures for projectile/stone/summon kits */
    OcBullet bullets[OC_BULLET_CAP];
    OcStoneNode stones[OC_STONE_CAP];
    int32_t stone_count;
    uint32_t stone_seq;
} OcUnitAux;

typedef struct OcDotEntry {
    bool active;
    const ShBattle *battle;
    int32_t src_slot;
    int32_t src_id;
    int32_t dst_slot;
    int32_t dst_id;
    uint32_t tag_hash;
    double amount;
    double elem_amount;
    ShDmgType dmg_type;
    ShElemId elem_id;
    double res_ign_flat;
    double res_ign_pct;
    double interval;
    double acc;
    double time_left;
    int32_t stacks;
    int32_t max_stacks;
    bool stop_on_burst;
    bool break_elem_mul;
    double break_mul;
    bool fixed_neural;
    bool sourceless;
} OcDotEntry;

typedef struct OcRuptureEntry {
    bool active;
    const ShBattle *battle;
    int32_t src_slot;
    int32_t src_id;
    int32_t dst_slot;
    int32_t dst_id;
    double last_x;
    double last_y;
    double moved;
    double acc;
    double interval;
    double per_tile;
    double time_left;
} OcRuptureEntry;

typedef struct OcTockaTrig {
    bool active;
    const ShBattle *battle;
    int32_t tocka_slot;
    int32_t tocka_id;
    int32_t holder_slot;
    int32_t holder_id;
    int32_t kind; /* 1=S1, 2=S2, 3=S3 */
    double poll_acc;
    double last_holder_taken;
} OcTockaTrig;

#define OC_CAGE_CAP 128

typedef struct OcPhatm2Cage {
    bool active;
    const ShBattle *battle;
    int32_t owner_slot;
    int32_t owner_id;
    int32_t cage_slot;
    int32_t cage_id;
    double until; /* 0.0 = no expiry while S3 runs */
} OcPhatm2Cage;

static OcUnitAux g_oc_aux[OC_AUX_CAP];
static OcDotEntry g_oc_dots[OC_DOT_CAP];
static OcRuptureEntry g_oc_ruptures[OC_RUPTURE_CAP];
static OcTockaTrig g_oc_tocka_trigs[OC_TRIG_CAP];
static OcPhatm2Cage g_oc_cages[OC_CAGE_CAP];

static inline bool oc_valid_slot(const ShBattle *b, int32_t slot) {
    return b != NULL && slot >= 0 && slot < b->unit_count;
}

static inline double oc_hp_ratio(const ShBattle *b, ShUnit *u) {
    if (!b || !u) return 0.0;
    const ShUnitStats *s = sh_unit_stats_fast(b, u);
    return (s->max_hp > 1e-9) ? (u->hp / s->max_hp) : 0.0;
}

static inline bool oc_can_act(const ShBattle *b, ShUnit *u) {
    if (!b || !sh_kit_unit_up(u)) return false;
    uint64_t fl = sh_unit_stats_fast(b, u)->flags;
    return (fl & (SH_FLAG_STUN | SH_FLAG_FREEZE | SH_FLAG_SLEEP)) == 0u;
}

static inline ShAttackProfile *oc_profile_mut(ShBattle *b, ShUnit *u) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges) return NULL;
    return &b->ally_ranges[u->ally_idx].profile;
}

static inline ShUnitBase *oc_base_mut(ShBattle *b, ShUnit *u) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges) return NULL;
    return &b->ally_ranges[u->ally_idx].base;
}

static inline bool oc_is_synthetic_arena(ShKitRuntime *rt, int32_t slot) {
    const ShOpKitState *st = sh_kit_state(rt, slot);
    return !st || st->chess_id[0] == '\0';
}

static inline double opc_hidden_bb(ShKitRuntime *rt, const ShUnit *u, const char *key, double fallback) {
    if (!u || !key) return fallback;
    double v = sh_kit_talent_bb(u, 2, key, NAN);
    if (!isnan(v)) return v;
    v = sh_kit_talent_bb(u, 3, key, NAN);
    if (!isnan(v)) return v;
    if (oc_is_synthetic_arena(rt, u->slot)) {
        return sh_kit_module_bb(u, key, fallback);
    }
    return fallback;
}

static ShSkillRuntime *oc_setup_charges(ShKitRuntime *rt, int32_t slot,
                                        ShSkillTrigger trigger, ShSkillSpType sp_type,
                                        double sp_cost, double init_sp, int32_t max_charges,
                                        bool has_atk_override, ShSkillStartFn on_start,
                                        ShSkillEndFn on_end, ShSkillAttackFn on_attack, void *ud) {
    if (max_charges <= 1) {
        ShSkillRuntime *sk = sh_kit_setup_skill_instant(rt, slot, trigger, sp_type,
                                                        sp_cost, init_sp, has_atk_override,
                                                        on_start, on_attack, ud);
        if (sk && on_end) sk->on_end = on_end;
        return sk;
    }
    return sh_kit_setup_skill_charges(rt, slot, trigger, sp_type,
                                      sp_cost, init_sp, max_charges,
                                      has_atk_override, on_start, on_end, on_attack, ud);
}

static void oc_set_trigger_grid(ShSkillRuntime *sk, const int32_t *rel_rc, int32_t count) {
    if (!sk || !rel_rc || count <= 0) return;
    int32_t cnt = count > SH_MAX_RANGE_CELLS ? SH_MAX_RANGE_CELLS : count;
    sk->has_range_override = true;
    sk->range_override_count = cnt;
    for (int32_t i = 0; i < cnt * 2; i++) {
        sk->range_override_rc[i] = (int8_t)rel_rc[i];
    }
}

static inline void oc_sync_hit_all_blocked(ShBattle *b, ShUnit *u) {
    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) {
        p->max_targets = (u->blocking_count > 1) ? u->blocking_count : 1;
    }
}

static OcUnitAux *oc_aux_get(const ShBattle *b, const ShUnit *u, bool create) {
    if (!b || !u) return NULL;
    int32_t free_idx = -1;
    for (int32_t i = 0; i < OC_AUX_CAP; i++) {
        if (g_oc_aux[i].in_use) {
            if (g_oc_aux[i].battle == b && g_oc_aux[i].unit_slot == u->slot) {
                if (g_oc_aux[i].unit_id != u->id) {
                    memset(&g_oc_aux[i], 0, sizeof(OcUnitAux));
                    g_oc_aux[i].in_use = true;
                    g_oc_aux[i].battle = b;
                    g_oc_aux[i].unit_slot = u->slot;
                    g_oc_aux[i].unit_id = u->id;
                }
                return &g_oc_aux[i];
            }
        } else if (free_idx < 0) {
            free_idx = i;
        }
    }
    if (!create) return NULL;
    if (free_idx < 0) {
        free_idx = (u->slot >= 0 ? u->slot : 0) % OC_AUX_CAP;
    }
    memset(&g_oc_aux[free_idx], 0, sizeof(OcUnitAux));
    g_oc_aux[free_idx].in_use = true;
    g_oc_aux[free_idx].battle = b;
    g_oc_aux[free_idx].unit_slot = u->slot;
    g_oc_aux[free_idx].unit_id = u->id;
    return &g_oc_aux[free_idx];
}

static void oc_save_profile(ShBattle *b, ShUnit *u) {
    OcUnitAux *aux = oc_aux_get(b, u, true);
    ShAttackProfile *p = oc_profile_mut(b, u);
    if (!aux || !p || aux->has_saved_prof) return;
    aux->saved_prof = *p;
    aux->has_saved_prof = true;
}

static void oc_restore_profile(ShBattle *b, ShUnit *u) {
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShAttackProfile *p = oc_profile_mut(b, u);
    if (!aux || !p || !aux->has_saved_prof) return;
    *p = aux->saved_prof;
    aux->has_saved_prof = false;
}

static void oc_save_range(ShBattle *b, ShUnit *u) {
    OcUnitAux *aux = oc_aux_get(b, u, true);
    if (!aux || !b || !u || u->ally_idx < 0 || !b->ally_ranges || aux->has_saved_range) return;
    const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    aux->saved_rel_count = ar->rel_range_count;
    if (ar->rel_range_count > 0) {
        int32_t cnt = ar->rel_range_count;
        if (cnt > SH_MAX_RANGE_CELLS) cnt = SH_MAX_RANGE_CELLS;
        memcpy(aux->saved_rel_rc, ar->rel_range_rc, (size_t)(cnt * 2));
    }
    aux->has_saved_range = true;
}

static void oc_set_range(ShBattle *b, ShUnit *u, const int32_t *rel_rc, int32_t rel_count) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges || !rel_rc || rel_count <= 0) return;
    oc_save_range(b, u);
    ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    int32_t cnt = rel_count > SH_MAX_RANGE_CELLS ? SH_MAX_RANGE_CELLS : rel_count;
    ar->rel_range_count = (int16_t)cnt;
    for (int32_t i = 0; i < cnt * 2; i++) {
        ar->rel_range_rc[i] = (int8_t)rel_rc[i];
    }
    sh_unit_refresh_range(b, u);
}

static void oc_restore_range(ShBattle *b, ShUnit *u) {
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux || !b || !u || u->ally_idx < 0 || !b->ally_ranges || !aux->has_saved_range) return;
    ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    ar->rel_range_count = aux->saved_rel_count;
    if (aux->saved_rel_count > 0) {
        int32_t cnt = aux->saved_rel_count;
        if (cnt > SH_MAX_RANGE_CELLS) cnt = SH_MAX_RANGE_CELLS;
        memcpy(ar->rel_range_rc, aux->saved_rel_rc, (size_t)(cnt * 2));
    }
    aux->has_saved_range = false;
    sh_unit_refresh_range(b, u);
}

static uint32_t oc_hook(ShOpKitCtx *ctx, ShHookEvent ev, ShHookFn fn,
                        void *ud, int32_t prio, bool once) {
    if (!ctx || !ctx->bus || !ctx->u) return 0u;
    uint32_t h = sh_hooks_on(ctx->bus, ev, fn, ud, prio, ctx->u->slot, once);
    ShAllyKitData *ad = sh_kit_ally_data(ctx->rt, ctx->u->slot);
    if (ad && h != 0u && ad->hook_count < SH_OPKIT_MAX_HOOKS) {
        ad->hook_handles[ad->hook_count++] = h;
    }
    return h;
}

static int32_t oc_sel_skill(const ShOpKitCtx *ctx, const char *s1,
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

static inline bool oc_has_mod(const ShOpKitCtx *ctx, const char *mod_id, int32_t min_stage) {
    if (!ctx || !ctx->module_id || !mod_id) return false;
    if (strcmp(ctx->module_id, mod_id) != 0) return false;
    return ctx->module_stage <= 0 ? (min_stage <= 1) : (ctx->module_stage >= min_stage);
}

static inline double oc_sp_cost(const ShUnit *u, double def_sp) {
    double v = sh_kit_bb(u, "sp_cost", def_sp);
    return v > 0.0 ? v : def_sp;
}

static inline double oc_init_sp(const ShUnit *u, double def_init) {
    return sh_kit_bb(u, "init_sp", def_init);
}

static inline double oc_dur(const ShUnit *u, double def_dur) {
    double v = sh_kit_bb(u, "duration", def_dur);
    return v > 0.0 ? v : def_dur;
}

static inline double oc_unit_bat(const ShBattle *b, const ShUnit *u, double def_bat) {
    const ShUnitBase *ub = sh_unit_base_ro(b, u);
    return (ub && ub->bat > 0.0) ? ub->bat : def_bat;
}

static inline int32_t oc_unit_at(const ShBattle *b, int32_t r, int32_t c) {
    if (!b || !sh_grid_in_bounds(r, c)) return -1;
    int32_t s = b->occ[r * SH_COLS + c];
    if (!oc_valid_slot(b, s) || !sh_kit_unit_up(&b->units[s])) return -1;
    return s;
}

static void oc_unblock_enemy(ShBattle *b, ShUnit *e) {
    if (!b || !e || e->blocked_by < 0) return;
    int32_t bs = e->blocked_by;
    e->blocked_by = -1;
    if (!oc_valid_slot(b, bs)) return;
    ShUnit *bl = &b->units[bs];
    if (bl->ally_idx >= 0 && b->ally_ranges) {
        ShAllyRange *ar = &b->ally_ranges[bl->ally_idx];
        for (int32_t i = 0; i < bl->blocking_count; i++) {
            if (ar->blocking[i] == e->slot) {
                for (int32_t j = i + 1; j < bl->blocking_count; j++) {
                    ar->blocking[j - 1] = ar->blocking[j];
                }
                bl->blocking_count--;
                bl->block_used -= e->block_weight;
                if (bl->block_used < 0) bl->block_used = 0;
                break;
            }
        }
    }
}

static void oc_release_all_blocked(ShBattle *b, ShUnit *bl) {
    if (!b || !bl || bl->ally_idx < 0 || !b->ally_ranges) return;
    ShAllyRange *ar = &b->ally_ranges[bl->ally_idx];
    for (int32_t i = 0; i < bl->blocking_count; i++) {
        int32_t es = ar->blocking[i];
        if (oc_valid_slot(b, es) && b->units[es].blocked_by == bl->slot) {
            b->units[es].blocked_by = -1;
        }
    }
    bl->blocking_count = 0;
    bl->block_used = 0;
}

static bool oc_no_operator_beside(const ShBattle *b, const ShUnit *u) {
    static const int32_t k_dirs[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    if (!b || !u) return true;
    for (int32_t i = 0; i < 4; i++) {
        int32_t r = u->tile_r + k_dirs[i][0];
        int32_t c = u->tile_c + k_dirs[i][1];
        int32_t s = oc_unit_at(b, r, c);
        if (s >= 0 && s != u->slot && b->units[s].side == SH_SIDE_ALLY &&
            b->units[s].kind == SH_KIND_OP) {
            return false;
        }
    }
    return true;
}

static int32_t oc_primary_enemy(const ShBattle *b, const ShUnit *u,
                                bool can_hit_fly, bool ground_only) {
    if (!b || !u) return -1;
    if (u->blocking_count > 0 && u->ally_idx >= 0 && b->ally_ranges) {
        int32_t bs = b->ally_ranges[u->ally_idx].blocking[0];
        if (oc_valid_slot(b, bs) && sh_kit_can_target_enemy(b, u, &b->units[bs], can_hit_fly, ground_only, false)) {
            return bs;
        }
    }
    int32_t out[1];
    int32_t n = sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1,
                                      can_hit_fly, ground_only, out);
    return n > 0 ? out[0] : -1;
}

static bool oc_unit_in_range_of(const ShBattle *b, const ShUnit *src, const ShUnit *tgt) {
    if (!b || !src || !tgt || !tgt->alive || tgt->hidden) return false;
    if (src->ally_idx < 0 || !b->ally_ranges) return false;
    const ShAllyRange *ar = &b->ally_ranges[src->ally_idx];
    int32_t r = (tgt->side == SH_SIDE_ALLY) ? tgt->tile_r : sh_js_round_i32(tgt->y);
    int32_t c = (tgt->side == SH_SIDE_ALLY) ? tgt->tile_c : sh_js_round_i32(tgt->x);
    if (!sh_grid_in_bounds(r, c)) return false;
    int32_t k = r * SH_COLS + c;
    return (ar->range_key_bits[k >> 6] & (UINT64_C(1) << (k & 63))) != 0u;
}

static bool oc_has_status_buff(const ShBattle *b, const ShUnit *u, ShStatusId st_id) {
    if (!b || !u || !b->buff_pool) return false;
    for (int32_t i = 0; i < u->buff_count; i++) {
        int16_t bid = u->buff_ids[i];
        if (bid >= 0 && bid < b->buff_pool_cap && b->buff_pool[bid].status == (uint8_t)st_id) {
            return true;
        }
    }
    return false;
}

static ShBuff *oc_find_buff_mut(ShBattle *b, ShUnit *u, const char *key) {
    int32_t idx = sh_unit_find_buff(b, u, sh_key_hash(key));
    if (idx < 0 || idx >= u->buff_count) return NULL;
    int16_t bid = u->buff_ids[idx];
    if (bid < 0 || bid >= b->buff_pool_cap) return NULL;
    return &b->buff_pool[bid];
}

static ShBuff *oc_find_status_buff_mut(ShBattle *b, ShUnit *u, ShStatusId st_id) {
    if (!b || !u || !b->buff_pool) return NULL;
    for (int32_t i = 0; i < u->buff_count; i++) {
        int16_t bid = u->buff_ids[i];
        if (bid >= 0 && bid < b->buff_pool_cap && b->buff_pool[bid].status == (uint8_t)st_id) {
            return &b->buff_pool[bid];
        }
    }
    return NULL;
}

static bool oc_is_char_in_list(const ShKitRuntime *rt, const ShUnit *u,
                               const char *const *ids, int32_t n) {
    if (!rt || !u || u->kind != SH_KIND_OP) return false;
    if (u->slot < 0 || u->slot >= SH_MAX_UNITS) return false;
    const char *cid = rt->states[u->slot].char_id;
    if (!cid[0]) return false;
    for (int32_t i = 0; i < n; i++) {
        if (strcmp(cid, ids[i]) == 0) return true;
    }
    return false;
}

static bool oc_is_minos(const ShKitRuntime *rt, const ShUnit *u) {
    static const char *const k_minos[] = {
        "char_485_pallas", "char_163_hpsts", "char_333_sidero",
        "char_159_peacok", "char_4043_erato"
    };
    return oc_is_char_in_list(rt, u, k_minos, 5);
}

static bool oc_is_ursus_student(const ShKitRuntime *rt, const ShUnit *u) {
    static const char *const k_students[] = {
        "char_196_sunbr", "char_115_headbr", "char_194_leto",
        "char_405_absin", "char_195_glassb", "char_197_poca",
        "char_1051_headb2"
    };
    return oc_is_char_in_list(rt, u, k_students, 7);
}

static bool oc_is_sui(const ShKitRuntime *rt, const ShUnit *u) {
    static const char *const k_sui[] = {
        "char_2014_nian", "char_2015_dusk", "char_2023_ling",
        "char_2024_chyue", "char_2025_shu", "char_2026_yu",
        "char_2027_wang"
    };
    return oc_is_char_in_list(rt, u, k_sui, 7);
}

static bool oc_is_rhine(const ShKitRuntime *rt, const ShUnit *u) {
    static const char *const k_rhine[] = {
        "char_128_plosis", "char_135_halo", "char_242_otter",
        "char_108_silent", "char_249_mlyss", "char_134_ifrit",
        "char_1047_halo2", "char_248_mgllan", "char_1031_slent2",
        "char_4212_nasti", "char_4048_doroth", "char_202_demkni"
    };
    return oc_is_char_in_list(rt, u, k_rhine, 12);
}

static bool oc_is_pioneer(const ShKitRuntime *rt, const ShUnit *u) {
    static const char *const k_pioneers[] = {
        "char_112_siege", "char_362_saga", "char_479_sleach", "char_222_bpipe",
        "char_102_texas", "char_290_vigna", "char_496_wildmn", "char_420_flamtl",
        "char_4087_ines", "char_427_vigil", "char_249_mlyss", "char_4026_vulpis",
        "char_198_blackd", "char_4119_wanqin", "char_1035_fang2",
        "char_4228_closur", "char_600_cpione", "char_608_acpion"
    };
    return oc_is_char_in_list(rt, u, k_pioneers, 18);
}

static bool oc_is_sniper(const ShKitRuntime *rt, const ShUnit *u) {
    static const char *const k_snipers[] = {
        "char_340_shwaz", "char_300_phenxi", "char_197_poca", "char_4117_ray",
        "char_2012_typhon", "char_1035_wisdel", "char_103_angel", "char_1041_angel2",
        "char_4193_lemuen", "char_332_archet", "char_430_fartth", "char_391_rosmon",
        "char_1013_chen2", "char_4055_bgsnow", "char_113_cqbw", "char_4138_narant",
        "char_456_ash", "char_1021_kroos2", "char_440_pinecn", "char_4211_snhunt",
        "char_4100_caper", "char_145_prove", "char_279_excu", "char_498_inside",
        "char_126_shotst", "char_603_csnipe", "char_611_acnipe"
    };
    if (rt && u && u->slot >= 0 && u->slot < SH_MAX_UNITS &&
        rt->states[u->slot].subprof == SH_SUBPROF_BOOMERANG) {
        return true;
    }
    return oc_is_char_in_list(rt, u, k_snipers, 27);
}

/* Main profession classifier (0..7: PIONEER, WARRIOR, TANK, SNIPER, CASTER, MEDIC, SUPPORT, SPECIAL) */
static int32_t oc_main_prof(const ShKitRuntime *rt, const ShUnit *u) {
    if (!rt || !u || u->slot < 0 || u->slot >= SH_MAX_UNITS) return 1;
    if (oc_is_pioneer(rt, u)) return 0;
    if (oc_is_sniper(rt, u)) return 3;
    ShSubProf sp = rt->states[u->slot].subprof;
    if (sp == SH_SUBPROF_MUSHA || sp == SH_SUBPROF_REAPER) return 1;
    if (sp == SH_SUBPROF_FORTRESS) return 2;
    if (sp == SH_SUBPROF_CHAIN || sp == SH_SUBPROF_DRONE || sp == SH_SUBPROF_MYSTIC) return 4;
    if (sp == SH_SUBPROF_MEDIC || sp == SH_SUBPROF_CHAIN_MEDIC) return 5;
    if (sp == SH_SUBPROF_BARD) return 6;
    if (sp == SH_SUBPROF_DOLLKEEPER || sp == SH_SUBPROF_MERCHANT ||
        sp == SH_SUBPROF_PUSHER || sp == SH_SUBPROF_HOOKMASTER) return 7;
    static const char *const k_tanks[] = {
        "char_2025_shu", "char_4065_judge", "char_2014_nian", "char_136_hsguma",
        "char_1044_hsgma2", "char_202_demkni", "char_311_mudrok", "char_423_blemsh",
        "char_4039_horn", "char_1034_jesca2", "char_416_zumama", "char_2026_yu",
        "char_4145_ulpia", "char_602_cfend", "char_610_acfend"
    };
    if (oc_is_char_in_list(rt, u, k_tanks, 15)) return 2;
    static const char *const k_casters[] = {
        "char_180_amgoat", "char_134_ifrit", "char_2013_cerber", "char_291_aglina",
        "char_2015_dusk", "char_377_gdglow", "char_4046_ebnhlz", "char_4080_lin",
        "char_4133_logos", "char_1038_whitw2", "char_4116_blkkgt", "char_2027_wang",
        "char_4231_clemnt", "char_4247_oxi", "char_604_ccast", "char_612_accast"
    };
    if (oc_is_char_in_list(rt, u, k_casters, 16)) return 4;
    static const char *const k_medics[] = {
        "char_147_shining", "char_179_cgbird", "char_003_kalts", "char_1052_kalts2",
        "char_4042_lumen", "char_1016_agoat2", "char_1020_reed2", "char_605_cmedc", "char_613_acmedc"
    };
    if (oc_is_char_in_list(rt, u, k_medics, 9)) return 5;
    static const char *const k_supports[] = {
        "char_4202_haruka", "char_1031_slent2", "char_250_phatom", "char_248_mgllan",
        "char_2023_ling", "char_358_lisa", "char_4058_pepe", "char_4072_ironmn",
        "char_245_cello", "char_1012_skadi2", "char_4062_totter", "char_4229_aphris",
        "char_606_csupp", "char_614_acsupp"
    };
    if (oc_is_char_in_list(rt, u, k_supports, 14)) return 6;
    static const char *const k_specials[] = {
        "char_322_lmlee", "char_400_weedy", "char_4048_doroth", "char_225_haak",
        "char_4132_ascln", "char_1502_crosly", "char_1042_phatm2", "char_4246_dminon",
        "char_1028_texas2", "char_1029_yato2", "char_1023_ghost2", "char_4006_melnte",
        "char_4230_mcnist", "char_607_cspec", "char_615_acspec"
    };
    if (oc_is_char_in_list(rt, u, k_specials, 15)) return 7;
    return 1; /* default WARRIOR */
}

/* Standard relative offset grids shared by multiple operators */
static const int32_t OC_GRID_1_1[4] = { 0, 0, 0, 1 };
static const int32_t OC_GRID_3_2[8] = { 0, 0, 0, 1, 0, 2, 0, 3 };
static const int32_t OC_GRID_4_1[10] = { 0, 0, 0, 1, 0, 2, 0, 3, 0, 4 };
static const int32_t OC_GRID_3_1[20] = {
    1, 0, 1, 1, 1, 2,
    0, 0, 0, 1, 0, 2, 0, 3,
   -1, 0,-1, 1,-1, 2
};
static const int32_t OC_GRID_3_3[24] = {
    1, 0, 1, 1, 1, 2, 1, 3,
    0, 0, 0, 1, 0, 2, 0, 3,
   -1, 0,-1, 1,-1, 2,-1, 3
};
static const int32_t OC_GRID_X6[18] = {
    2, 0,  1, 0,
    0,-2,  0,-1,  0, 0,  0, 1,  0, 2,
   -1, 0, -2, 0
};
static const int32_t OC_GRID_X1[26] = {
    2, 0,
    1,-1,  1, 0,  1, 1,
    0,-2,  0,-1,  0, 0,  0, 1,  0, 2,
   -1,-1, -1, 0, -1, 1,
   -2, 0
};
static const int32_t OC_GRID_X2[42] = {
    2,-1,  2, 0,  2, 1,
    1,-2,  1,-1,  1, 0,  1, 1,  1, 2,
    0,-2,  0,-1,  0, 0,  0, 1,  0, 2,
   -1,-2, -1,-1, -1, 0, -1, 1, -1, 2,
   -2,-1, -2, 0, -2, 1
};
static const int32_t OC_GRID_X4[18] = {
    1,-1,  1, 0,  1, 1,
    0,-1,  0, 0,  0, 1,
   -1,-1, -1, 0, -1, 1
};
static const int32_t OC_GRID_2_1[18] = {
    2, 0,
    1, 0,  1, 1,
    0, 0,  0, 1,  0, 2,
   -1, 0, -1, 1,
   -2, 0
};
static const int32_t OC_GRID_Y8[] = {
    2,-1,  2, 0,  2, 1,  2, 2,
    1,-1,  1, 0,  1, 1,  1, 2,  1, 3,
    0,-1,  0, 0,  0, 1,  0, 2,  0, 3,
   -1,-1, -1, 0, -1, 1, -1, 2, -1, 3,
   -2,-1, -2, 0, -2, 1, -2, 2
};
static const int32_t OC_GRID_3_8[] = {
    1, 0,  1, 1,  1, 2,  1, 3,
    0, 0,  0, 1,  0, 2,  0, 3,  0, 4,
   -1, 0, -1, 1, -1, 2, -1, 3
};
static const int32_t OC_GRID_4_10[] = {
    2, 0,
    1, 0,  1, 1,
    0, 0,  0, 1,  0, 2,  0, 3,  0, 4,
   -1, 0, -1, 1,
   -2, 0
};
static const int32_t OC_GRID_4_12[] = {
    2, 0,  2, 1,  2, 2,  2, 3,  2, 4,
    1, 0,  1, 1,  1, 2,  1, 3,  1, 4,
    0, 0,  0, 1,  0, 2,  0, 3,  0, 4,
   -1, 0, -1, 1, -1, 2, -1, 3, -1, 4,
   -2, 0, -2, 1, -2, 2, -2, 3, -2, 4
};

/* Shared zero-malloc DoT registry (used by Tragodia, Thorns, Tocka, Veen, Wang) */
static bool g_oc_in_dot = false;

static void oc_dot_tick_all(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)ud;
    if (!b || !hc) return;
    double dt = hc->dt > 0.0 ? hc->dt : SH_TICK;
    for (int32_t i = 0; i < OC_DOT_CAP; i++) {
        OcDotEntry *d = &g_oc_dots[i];
        if (!d->active || d->battle != b) continue;
        if (!oc_valid_slot(b, d->dst_slot) ||
            b->units[d->dst_slot].id != d->dst_id ||
            !b->units[d->dst_slot].alive) {
            d->active = false;
            continue;
        }
        ShUnit *tgt = &b->units[d->dst_slot];
        if (d->stop_on_burst && (sh_unit_stats_fast(b, tgt)->flags & SH_FLAG_BURST_LOCK)) {
            d->active = false;
            continue;
        }
        d->time_left -= dt;
        d->acc += dt;
        int32_t guard = 0;
        while (d->active && d->acc + 1e-9 >= d->interval && guard++ < 8) {
            d->acc -= d->interval;
            int32_t src = (oc_valid_slot(b, d->src_slot) && b->units[d->src_slot].id == d->src_id)
                              ? d->src_slot : -1;
            if (d->elem_amount > 0.0) {
                double eamt = d->elem_amount;
                if (d->fixed_neural) {
                    const ShUnitBase *eb = sh_unit_base_ro(b, tgt);
                    double er = eb ? fmin(1.0, fmax(0.0, eb->ep_damage_resistance / 100.0)) : 0.0;
                    double k = fmax(SH_MIN_DAMAGE_RATIO, 1.0 - er);
                    eamt /= k;
                }
                sh_kit_deal_elem(b, src, d->dst_slot, d->elem_id, eamt, 0.0, SH_DMG_ELEMENTAL, NULL);
            }
            if (tgt->alive && d->amount > 0.0) {
                ShKitDmgOpts opts;
                ShDmgType dt_use = d->dmg_type;
                double amt = d->amount * (double)(d->stacks > 0 ? d->stacks : 1);
                if (d->break_elem_mul && oc_has_status_buff(b, tgt, SH_STATUS_NEURAL_BURST)) {
                    dt_use = SH_DMG_ELEMENTAL;
                    amt *= d->break_mul;
                }
                sh_kit_dmg_opts_default(&opts, dt_use, 0.0);
                opts.flat_amount = amt;
                opts.res_ignore_flat = d->res_ign_flat;
                opts.res_ignore_pct = d->res_ign_pct;
                opts.bypass_dodge = true;
                opts.is_dot = true;
                opts.emit_hooks = !d->sourceless;
                g_oc_in_dot = true;
                sh_kit_deal_damage(b, src, d->dst_slot, &opts);
                g_oc_in_dot = false;
            }
            if (!tgt->alive) {
                d->active = false;
                break;
            }
        }
        if (d->time_left <= 1e-9) {
            d->active = false;
        }
    }
}

static void oc_ensure_dot_driver(ShKitRuntime *rt, ShBattle *b, ShHookBus *bus) {
    if (!rt || !b || !bus) return;
    if (sh_kit_once(rt, "oc:dot_driver")) {
        sh_hooks_on(bus, SH_HOOK_TICK, oc_dot_tick_all, NULL, -10, -1, false);
    }
}

static OcDotEntry *oc_dot_add(ShKitRuntime *rt, ShBattle *b, ShHookBus *bus,
                              int32_t src_slot, int32_t dst_slot, uint32_t tag_hash,
                              bool stack_or_refresh, int32_t max_stacks, double dur, double iv) {
    if (!b || !oc_valid_slot(b, dst_slot) || !b->units[dst_slot].alive) return NULL;
    oc_ensure_dot_driver(rt, b, bus);
    int32_t dst_id = b->units[dst_slot].id;
    int32_t src_id = oc_valid_slot(b, src_slot) ? b->units[src_slot].id : -1;
    int32_t free_idx = -1;
    for (int32_t i = 0; i < OC_DOT_CAP; i++) {
        OcDotEntry *d = &g_oc_dots[i];
        if (d->active) {
            if (stack_or_refresh && d->battle == b && d->dst_slot == dst_slot &&
                d->dst_id == dst_id && d->tag_hash == tag_hash) {
                if (dur > d->time_left) d->time_left = dur;
                if (max_stacks > 1 && d->stacks < max_stacks) d->stacks++;
                return d;
            }
        } else if (free_idx < 0) {
            free_idx = i;
        }
    }
    if (free_idx < 0) free_idx = (dst_slot & (OC_DOT_CAP - 1));
    OcDotEntry *d = &g_oc_dots[free_idx];
    memset(d, 0, sizeof(*d));
    d->active = true;
    d->battle = b;
    d->src_slot = src_slot;
    d->src_id = src_id;
    d->dst_slot = dst_slot;
    d->dst_id = dst_id;
    d->tag_hash = tag_hash;
    d->interval = iv > 0.05 ? iv : 0.1;
    d->time_left = dur > 0.0 ? dur : 3.0;
    d->stacks = 1;
    d->max_stacks = max_stacks > 0 ? max_stacks : 1;
    return d;
}

/* =========================================================================
 * 1/26. Pallas (char_485_pallas) — op-pallas.js
 * Instructor Guard.
 * Trait: x1.20 (INS-X x1.30) vs unblocked targets.
 * T1: Minos ops with HP > 80% (INS-X 50%) get +25% (30%) Peak Performance ATK.
 * T2: On damage dealt, heal self + front tile 45 (INS-Y 65) ignoring no-heal
 *     (+ INS-Y 40 to all Minos).
 * S1: Instant next-attack 2 strikes x atk_scale.
 * S2: +atk, +1 range forward, chance to stun.
 * S3: +atk, 3 targets; front low-ground ally op (else self) gets DEF/block/peak.
 * ========================================================================= */

static int32_t pallas_blessing_holder(const ShBattle *b, const ShUnit *u) {
    int32_t dr = 0, dc = 0;
    sh_dir_vec((ShDir)u->dir, &dr, &dc);
    int32_t fr = u->tile_r + dr;
    int32_t fc = u->tile_c + dc;
    const ShGrid *g = sh_battle_grid_ro(b);
    if (g && sh_grid_in_rect(g, fr, fc)) {
        int32_t s = oc_unit_at(b, fr, fc);
        if (s >= 0 && s != u->slot && b->units[s].side == SH_SIDE_ALLY &&
            b->units[s].kind == SH_KIND_OP && b->units[s].ground &&
            g->tiles[fr * SH_COLS + fc].height == SH_HEIGHT_LOW) {
            return s;
        }
    }
    return u->slot;
}

static void pallas_t2_heal(ShBattle *b, ShUnit *u, OcUnitAux *aux) {
    double val = aux->f[2];
    double extra = aux->f[3];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (val > 0.0) {
        int32_t allies[8];
        int32_t an = sh_kit_allies_in_range(b, u->slot, OC_GRID_1_1, 2, false, false, allies, 8);
        for (int32_t i = 0; i < an; i++) {
            sh_kit_heal(b, u->slot, allies[i], val, false, 0.0, true);
        }
    }
    if (extra > 0.0 && rt) {
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t as = b->ally_slots[i];
            if (oc_valid_slot(b, as) && sh_kit_unit_up(&b->units[as]) && oc_is_minos(rt, &b->units[as])) {
                sh_kit_heal(b, u->slot, as, extra, false, 0.0, true);
            }
        }
    }
}

static void pallas_sync_blessing(ShBattle *b, ShUnit *u, OcUnitAux *aux, bool active) {
    int32_t prev = aux->i[1];
    int32_t next = (active && sh_kit_unit_up(u)) ? pallas_blessing_holder(b, u) : -1;
    char key[48];
    snprintf(key, sizeof(key), "skill:pallas:bless#%d", u->id);
    if (prev != next) {
        if (oc_valid_slot(b, prev)) sh_kit_remove_buff_tag(b, prev, key);
        aux->i[1] = next;
        if (oc_valid_slot(b, next)) {
            ShKitBuffSpec sp = {0};
            sp.def_pct = aux->f[4];
            sp.block_cnt = aux->f[5];
            sh_kit_add_buff(b, next, u->slot, key, &sp);
        }
    }
}

static void pallas_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !oc_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY) return;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    if (e->blocked_by != slot && aux->f[6] > 1.0 && hc->dmg_type != SH_DMG_ELEMENTAL) {
        hc->amount *= aux->f[6];
    }
}

static void pallas_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !oc_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (!sh_kit_unit_up(u) || e->side != SH_SIDE_ENEMY || hc->dmg_type == SH_DMG_ELEMENTAL) return;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    pallas_t2_heal(b, u, aux);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt && aux->i[0] == 2 && sh_kit_skill_active(rt, slot) && e->alive) {
        double prob = aux->f[7];
        double stun = aux->f[8];
        if (prob > 0.0 && stun > 0.0 && sh_rng_next(&b->rng) < prob) {
            sh_kit_apply_status(b, hc->target_slot, slot, SH_STATUS_STUN, stun, 0.0);
        }
    }
}

static void pallas_sync_all_peaks(ShBattle *b) {
    if (!b) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!rt) return;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t as = b->ally_slots[i];
        if (!oc_valid_slot(b, as)) continue;
        ShUnit *a = &b->units[as];
        if (!sh_kit_unit_up(a) || a->kind == SH_KIND_DEVICE) continue;
        double r = oc_hp_ratio(b, a);
        bool is_m = oc_is_minos(rt, a);
        double best = 0.0;
        for (int32_t j = 0; j < b->ally_count; j++) {
            int32_t ps = b->ally_slots[j];
            if (!oc_valid_slot(b, ps)) continue;
            ShUnit *pu = &b->units[ps];
            if (!sh_kit_unit_up(pu)) continue;
            OcUnitAux *pa = oc_aux_get(b, pu, false);
            if (!pa || !(pa->bits & 64u)) continue;
            if (is_m && pa->f[1] > 0.0 && r > pa->f[0] && pa->f[1] > best) best = pa->f[1];
            if (pa->i[0] == 3 && pa->f[10] > 0.0 && pa->i[1] == as &&
                sh_kit_skill_active(rt, ps) && r > pa->f[9] && pa->f[10] > best) {
                best = pa->f[10];
            }
        }
        ShBuff *cur = oc_find_buff_mut(b, a, "talent:pallas:peak");
        double cur_v = cur ? cur->value : 0.0;
        if (fabs(cur_v - best) <= 1e-9) continue;
        if (best > 0.0) {
            ShKitBuffSpec sp = {0};
            sp.atk_pct = best;
            sp.value = best;
            sp.duration = INFINITY;
            sh_kit_add_buff(b, as, as, "talent:pallas:peak", &sp);
        } else {
            sh_kit_remove_buff_tag(b, as, "talent:pallas:peak");
        }
    }
}

static void pallas_shared_peak_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc; (void)ud;
    pallas_sync_all_peaks(b);
}

static void pallas_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;

    if (!sh_kit_unit_up(u)) {
        if (aux->i[1] >= 0) pallas_sync_blessing(b, u, aux, false);
        return;
    }

    aux->last_attacks = u->stat_attacks;
}

static void pallas_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t tgt = oc_primary_enemy(b, u, false, true);
    if (tgt < 0) return;
    double scale = sh_kit_bb(u, "atk_scale", 1.75);
    ShKitDmgOpts opts;
    sh_kit_dmg_opts_default(&opts, SH_DMG_PHYS, scale);
    opts.is_attack = true;
    opts.is_skill = true;
    sh_kit_deal_damage(b, u->slot, tgt, &opts);
    if (b->units[tgt].alive) {
        sh_kit_deal_damage(b, u->slot, tgt, &opts);
    }
}

static void pallas_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    oc_save_profile(b, u);
    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) {
        int32_t mt = (int32_t)floor(sh_kit_bb(u, "attack@max_target", 3.0));
        p->max_targets = mt > 1 ? mt : 3;
    }
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (aux) pallas_sync_blessing(b, u, aux, true);
    pallas_sync_all_peaks(b);
}

static void pallas_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)dt; (void)ud;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (aux) pallas_sync_blessing(b, u, aux, true);
}

static void pallas_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    oc_restore_profile(b, u);
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (aux) pallas_sync_blessing(b, u, aux, false);
    pallas_sync_all_peaks(b);
}

static bool kit_char_485_pallas(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = oc_sel_skill(ctx, "skchr_pallas_1", "skchr_pallas_2", "skchr_pallas_3", 3);
    OcUnitAux *aux = oc_aux_get(b, u, true);
    if (!aux) return false;
    aux->i[0] = sel;
    aux->i[1] = -1;
    aux->bits |= 64u; /* marker for battle-wide pallas_sync_all_peaks */
    aux->last_attacks = u->stat_attacks;

    bool mod_x = oc_has_mod(ctx, "uniequip_002_pallas", 1);
    bool mod_x2 = oc_has_mod(ctx, "uniequip_002_pallas", 2);
    bool mod_x3 = oc_has_mod(ctx, "uniequip_002_pallas", 3);
    bool mod_y2 = oc_has_mod(ctx, "uniequip_003_pallas", 2);

    aux->f[0] = sh_kit_talent_bb(u, 0, "peak_performance.hp_ratio", mod_x3 ? 0.50 : (mod_x2 ? 0.65 : 0.80));
    aux->f[1] = sh_kit_talent_bb(u, 0, "peak_performance.atk", mod_x3 ? 0.30 : (mod_x2 ? 0.28 : 0.25));
    aux->f[2] = sh_kit_talent_bb(u, 1, "value", mod_y2 ? 65.0 : 45.0);
    aux->f[3] = sh_kit_talent_bb(u, 1, "pallas_e_t_2.value", mod_y2 ? 40.0 : 0.0);
    aux->f[4] = sh_kit_bb(u, "attack@def", 0.20);
    aux->f[5] = sh_kit_bb(u, "attack@block_cnt", 1.0);
    aux->f[6] = sh_kit_trait_bb(u, "atk_scale", mod_x ? 1.30 : 1.20);
    aux->f[7] = sh_kit_bb(u, "attack@buff_prob", 0.75);
    aux->f[8] = sh_kit_bb(u, "attack@stun", 0.4);
    aux->f[9] = sh_kit_bb(u, "attack@peak_performance.hp_ratio", 0.80);
    aux->f[10] = sh_kit_bb(u, "attack@peak_performance.atk", 0.35);

    if (sh_kit_once(ctx->rt, "pallas:peak")) {
        sh_hooks_on(ctx->bus, SH_HOOK_TICK, pallas_shared_peak_tick, NULL, -5, -1, false);
    }
    oc_hook(ctx, SH_HOOK_HIT, pallas_on_hit, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_DAMAGED, pallas_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_TICK, pallas_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            oc_sp_cost(u, 3.0), oc_init_sp(u, 0.0), true, NULL, pallas_s1_atk, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.85);
        sb.range_extend = sh_kit_bb(u, "ability_range_forward_extend", 1.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 30.0), oc_init_sp(u, 15.0), oc_dur(u, 22.0), &sb,
            NULL, NULL, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.10);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 45.0), oc_init_sp(u, 25.0), oc_dur(u, 30.0), &sb,
            pallas_s3_start, pallas_s3_end, pallas_s3_tick, NULL);
    }
    return true;
}

/* =========================================================================
 * 2/26. Tragodia (char_1042_phatm2) — op-phatm2.js
 * Ritualist Supporter (Neural damage).
 * RIT-X: x1.18 elem vs elite/boss; T2 upgraded.
 * T1: Attacks deal 33% ATK neural + 23% ATK neural splash (r=1.3, S2 r=1.5).
 * T2: Field neural-burst enemies -16 (RIT-X -24) ASPD; attacking enemies in
 *     range take 70 (90) neural damage.
 * S1: Instant 2-hit arts + bind + neural vulnerability while bound.
 * S2: Toggle +ASPD, spawns Call summon (lures up to 4 enemies, explodes on
 *     arrival/10s with sluggish + fixed neural/arts DoT).
 * S3: Duration +ATK, range y-8, neural DoT until burst, faster burst recovery,
 *     spawns Cage tokens blocking enemies on neural burst tiles (3 hits).
 * ========================================================================= */

static void phatm2_t1_splash(ShBattle *b, ShUnit *u, int32_t center_slot, double radius, double ratio) {
    if (!(ratio > 0.0) || !oc_valid_slot(b, center_slot)) return;
    ShUnit *ctr = &b->units[center_slot];
    double amt = sh_unit_stats_fast(b, u)->atk * ratio;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t n = sh_kit_enemies_in_radius(b, u->slot, ctr->x, ctr->y, radius, true, false, false, foes, SH_MAX_ENEMIES);
    for (int32_t i = 0; i < n; i++) {
        if (foes[i] == center_slot) continue;
        sh_kit_deal_elem(b, u->slot, foes[i], SH_ELEM_NEURAL, amt, 0.0, SH_DMG_ELEMENTAL, NULL);
    }
}

static OcPhatm2Cage *phatm2_find_cage(const ShBattle *b, int32_t cage_slot) {
    if (!oc_valid_slot(b, cage_slot)) return NULL;
    int32_t cid = b->units[cage_slot].id;
    for (int32_t i = 0; i < OC_CAGE_CAP; i++) {
        if (g_oc_cages[i].active && g_oc_cages[i].battle == b &&
            g_oc_cages[i].cage_slot == cage_slot && g_oc_cages[i].cage_id == cid) {
            return &g_oc_cages[i];
        }
    }
    return NULL;
}

static int32_t phatm2_cage_block(ShBattle *b, ShUnit *cage) {
    if (!b || !cage || !sh_kit_unit_up(cage) || cage->ally_idx < 0 || !b->ally_ranges) return 0;
    int32_t added = 0;
    ShAllyRange *ar = &b->ally_ranges[cage->ally_idx];
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t es = b->enemy_slots[i];
        ShUnit *e = &b->units[es];
        if (!e->alive || e->hidden || e->blocked_by >= 0) continue;
        if (sh_js_round_i32(e->y) != cage->tile_r || sh_js_round_i32(e->x) != cage->tile_c) continue;
        uint64_t fl = sh_unit_stats_fast(b, e)->flags;
        if (fl & (SH_FLAG_UNBLOCKABLE | SH_FLAG_LEVITATE | SH_FLAG_FEAR | SH_FLAG_SLEEP)) continue;
        if (cage->blocking_count >= SH_MAX_BLOCKING) break;
        e->blocked_by = (int16_t)cage->slot;
        e->moving = false;
        ar->blocking[cage->blocking_count++] = (int16_t)es;
        cage->block_used += e->block_weight;
        added++;
        if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_BLOCKED)) {
            ShHookCtx bc;
            sh_hook_ctx_init(&bc);
            bc.unit_slot = cage->slot;
            bc.source_slot = cage->slot;
            bc.target_slot = es;
            sh_hooks_emit(b->hooks, b, SH_HOOK_BLOCKED, &bc);
        }
    }
    if (added > 0) {
        double w = 0.0;
        for (int32_t k = 0; k < cage->blocking_count; k++) {
            int32_t es = ar->blocking[k];
            if (oc_valid_slot(b, es)) w += (double)b->units[es].block_weight;
        }
        ShKitBuffSpec bb = {0};
        bb.block_cnt = w;
        bb.persist = true;
        sh_kit_add_buff(b, cage->slot, cage->slot, "cage:block", &bb);
        cage->hp = sh_unit_stats_fast(b, cage)->max_hp;
    }
    return added;
}

static void phatm2_cage_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)ud;
    if (!b || !hc || hc->cancel) return;
    OcPhatm2Cage *cg = phatm2_find_cage(b, hc->target_slot);
    if (!cg) return;
    ShUnit *cage = &b->units[hc->target_slot];
    bool is_blocked = false;
    if (cage->ally_idx >= 0 && b->ally_ranges && oc_valid_slot(b, hc->source_slot)) {
        const ShAllyRange *ar = &b->ally_ranges[cage->ally_idx];
        for (int32_t i = 0; i < cage->blocking_count; i++) {
            if (ar->blocking[i] == hc->source_slot) { is_blocked = true; break; }
        }
    }
    if (!is_blocked) hc->cancel = true;
}

static void phatm2_cage_on_hp_dmg(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)ud;
    if (!b || !hc) return;
    if (phatm2_find_cage(b, hc->target_slot) && hc->amount > 1.0) {
        hc->amount = 1.0;
    }
}

static void phatm2_cage_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc; (void)ud;
    if (!b) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!rt) return;
    for (int32_t i = 0; i < OC_CAGE_CAP; i++) {
        OcPhatm2Cage *cg = &g_oc_cages[i];
        if (!cg->active || cg->battle != b) continue;
        if (!oc_valid_slot(b, cg->cage_slot) || b->units[cg->cage_slot].id != cg->cage_id ||
            !sh_kit_unit_up(&b->units[cg->cage_slot])) {
            cg->active = false;
            continue;
        }
        ShUnit *cage = &b->units[cg->cage_slot];
        if (cage->blocking_count <= 0 || (cg->until > 0.0 && b->time + 1e-9 >= cg->until)) {
            cg->active = false;
            sh_token_retreat(&rt->tokens, b, cage->slot, true);
        }
    }
}

static void phatm2_spawn_cage(ShKitRuntime *rt, ShBattle *b, ShUnit *u, int32_t eslot, bool refresh) {
    if (!rt || !b || !u || !oc_valid_slot(b, eslot)) return;
    ShUnit *e = &b->units[eslot];
    int32_t r = sh_js_round_i32(e->y);
    int32_t c = sh_js_round_i32(e->x);
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g || !sh_grid_in_rect(g, r, c)) return;
    /* Check if a cage already sits on (r, c) */
    for (int32_t i = 0; i < OC_CAGE_CAP; i++) {
        OcPhatm2Cage *cg = &g_oc_cages[i];
        if (!cg->active || cg->battle != b) continue;
        if (!oc_valid_slot(b, cg->cage_slot) || b->units[cg->cage_slot].id != cg->cage_id) continue;
        ShUnit *there = &b->units[cg->cage_slot];
        if (sh_kit_unit_up(there) && there->tile_r == r && there->tile_c == c) {
            if (refresh) phatm2_cage_block(b, there);
            return;
        }
    }
    if (g->tiles[r * SH_COLS + c].height != SH_HEIGHT_LOW) return;
    if (oc_unit_at(b, r, c) >= 0) return;

    ShTokenSpec ts;
    sh_token_spec_init(&ts, SH_TOK_SUMMON_MELEE);
    ts.ground = true;
    ts.deploy_limit = 0;
    ts.leaves_with_owner = true;
    ts.life_sec = 0.0;
    ts.base.max_hp = 3.0;
    ts.base.atk = 0.0;
    ts.base.def = 0.0;
    ts.base.block_cnt = 0.0;
    ts.profile.no_attack = true;
    int32_t cslot = sh_kit_spawn_token(rt, u->slot, "token_10055_phatm2_mndclv", r, c, SH_DIR_RIGHT, &ts);
    if (cslot < 0) return;
    ShUnit *cage = &b->units[cslot];
    ShKitBuffSpec sp = {0};
    sp.flags = SH_FLAG_ISOLATED | SH_FLAG_NO_HEAL | SH_FLAG_CAMOU | SH_FLAG_NO_NEW_BLOCK;
    sp.persist = true;
    sh_kit_add_buff(b, cslot, u->slot, "trait:phatm2:cage", &sp);
    bool s3_on = sh_kit_skill_active(rt, u->slot);
    double after_sec = sh_kit_bb(u, "phatm2_s_3[token_cooldown].interval", 30.0);
    for (int32_t i = 0; i < OC_CAGE_CAP; i++) {
        if (!g_oc_cages[i].active) {
            g_oc_cages[i].active = true;
            g_oc_cages[i].battle = b;
            g_oc_cages[i].owner_slot = u->slot;
            g_oc_cages[i].owner_id = u->id;
            g_oc_cages[i].cage_slot = cslot;
            g_oc_cages[i].cage_id = cage->id;
            g_oc_cages[i].until = s3_on ? 0.0 : (b->time + after_sec);
            break;
        }
    }
    phatm2_cage_block(b, cage);
}

static void phatm2_detonate_call(ShKitRuntime *rt, ShBattle *b, ShUnit *u, OcUnitAux *aux, double cx, double cy) {
    int32_t foes[SH_MAX_ENEMIES];
    int32_t n = sh_kit_enemies_in_radius(b, u->slot, cx, cy, 2.0, true, false, false, foes, SH_MAX_ENEMIES);
    double slug = sh_kit_bb(u, "sluggish", 6.0);
    double dur = sh_kit_bb(u, "buff_time", 6.0);
    double iv = sh_kit_bb(u, "interval_damage", 0.5);
    double ep = sh_kit_bb(u, "ep_damage_ratio_token", 0.35);
    double sc = sh_kit_bb(u, "atk_scale", 0.80);
    double cached_atk = aux->f[8] > 0.0 ? aux->f[8] : sh_unit_stats_fast(b, u)->atk;
    for (int32_t i = 0; i < n; i++) {
        if (slug > 0.0) sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_SLUGGISH, slug, 0.0);
        OcDotEntry *d = oc_dot_add(rt, b, b->hooks, u->slot, foes[i],
                                   sh_key_hash("phatm2:delirium"), true, 1, dur, iv);
        if (d) {
            d->amount = cached_atk * sc;
            d->dmg_type = SH_DMG_ARTS;
            d->elem_amount = cached_atk * ep;
            d->elem_id = SH_ELEM_NEURAL;
            d->fixed_neural = true;
        }
    }
}

static void phatm2_spawn_call(ShKitRuntime *rt, ShBattle *b, ShUnit *u, OcUnitAux *aux) {
    if (!oc_is_synthetic_arena(rt, u->slot)) return;
    int32_t tr = u->tile_r, tc = u->tile_c;
    if (!sh_kit_free_tile_around(b, u, false, true, &tr, &tc)) {
        tr = u->tile_r;
        tc = u->tile_c;
    }
    ShTokenSpec ts;
    sh_token_spec_init(&ts, SH_TOK_INERT_MARKER);
    ts.untargetable = true;
    ts.countdown = true;
    ts.leaves_with_owner = true;
    ts.life_sec = 10.0;
    ts.deploy_limit = 1;
    ts.base.max_hp = 1000.0;
    ts.profile.no_attack = true;
    int32_t cslot = sh_kit_spawn_token(rt, u->slot, "token_10054_phatm2_encdool", tr, tc, (ShDir)u->dir, &ts);
    if (cslot >= 0) {
        aux->i[2] = cslot;
        aux->i[3] = b->units[cslot].id;
        aux->f[8] = sh_unit_stats_fast(b, u)->atk;
        aux->f[9] = b->time + 10.0;
        aux->i[4] = 0; /* lured count */
    }
}

static void phatm2_apply_s3_dot(ShKitRuntime *rt, ShBattle *b, ShUnit *u, int32_t eslot) {
    if (!rt || !b || !u || !oc_valid_slot(b, eslot) || !b->units[eslot].alive) return;
    ShAllyKitData *ad = sh_kit_ally_data(rt, u->slot);
    double rem = (ad && ad->has_skill_rt && ad->skill_rt.active && ad->skill_rt.time_left > 0.1)
                     ? ad->skill_rt.time_left : 15.0;
    double iv = sh_kit_bb(u, "interval", 1.0);
    if (iv < 0.1) iv = 0.1;
    char dkey[48];
    snprintf(dkey, sizeof(dkey), "phatm2:s3dot:%d", u->id);
    uint32_t kh = sh_key_hash(dkey);
    int32_t eid = b->units[eslot].id;
    /* Match JS: if target already holds this S3 DoT, do not reset/overwrite it */
    for (int32_t i = 0; i < OC_DOT_CAP; i++) {
        const OcDotEntry *ex = &g_oc_dots[i];
        if (ex->active && ex->battle == b && ex->dst_slot == eslot &&
            ex->dst_id == eid && ex->tag_hash == kh) {
            return;
        }
    }
    OcDotEntry *d = oc_dot_add(rt, b, b->hooks, u->slot, eslot, kh, true, 1, rem, iv);
    if (d) {
        d->elem_amount = sh_unit_stats_fast(b, u)->atk * sh_kit_bb(u, "ep_damage_ratio", 0.25);
        d->elem_id = SH_ELEM_NEURAL;
        d->stop_on_burst = true;
        /* First tick fires 0.1s after mark (matches JS next: battle.time + IV) */
        d->acc = (iv > 0.1) ? (iv - 0.1) : 0.0;
    }
}

static void phatm2_on_before_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot) || !oc_valid_slot(b, hc->source_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->source_slot];
    if (!sh_kit_unit_up(u) || e->side != SH_SIDE_ENEMY || !e->alive || e->hidden) return;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux || !(aux->f[6] > 0.0)) return;
    if (oc_unit_in_range_of(b, u, e)) {
        sh_kit_deal_elem(b, slot, hc->source_slot, SH_ELEM_NEURAL, aux->f[6], 0.0, SH_DMG_ELEMENTAL, NULL);
    }
}

static void phatm2_palsy_after_before_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)ud;
    if (!b || !hc || hc->cancel || !oc_valid_slot(b, hc->source_slot)) return;
    ShUnit *e = &b->units[hc->source_slot];
    if (e->side != SH_SIDE_ENEMY || !e->alive) return;
    int32_t pidx = e->buff_count > 0 ? sh_unit_find_buff(b, e, 0x57A70000u + (uint32_t)SH_STATUS_PALSY) : -1;
    if (pidx < 0) return;
    ShBuff *pb = &b->buff_pool[e->buff_ids[pidx]];
    if (--pb->stacks <= 0) sh_unit_remove_buff_idx(b, e, pidx);
    else e->dirty = true;
    hc->cancel = true;
    if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_PALSY_TRIGGER)) {
        ShHookCtx pc;
        sh_hook_ctx_init(&pc);
        pc.unit_slot = e->slot;
        pc.target_slot = e->slot;
        pc.source_slot = e->slot;
        sh_hooks_emit(b->hooks, b, SH_HOOK_PALSY_TRIGGER, &pc);
    }
}

static void phatm2_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->cancel || hc->source_slot != slot || !oc_valid_slot(b, slot) ||
        !oc_valid_slot(b, hc->target_slot)) return;
    if (g_oc_in_dot || hc->dmg_type == SH_DMG_ELEMENTAL || hc->dmg_type == SH_DMG_HEAL) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY || !e->alive) return;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt || (aux->bits & 16u)) return; /* S1 already applies T1 before each hit */
    bool s2_on = (aux->i[0] == 2 && sh_kit_skill_active(rt, slot));
    double rad = s2_on ? aux->f[4] : aux->f[3];
    double main_amt = sh_unit_stats_fast(b, u)->atk * aux->f[1];
    if (main_amt > 0.0) {
        sh_kit_deal_elem(b, slot, hc->target_slot, SH_ELEM_NEURAL, main_amt, 0.0, SH_DMG_ELEMENTAL, NULL);
    }
    phatm2_t1_splash(b, u, hc->target_slot, rad, aux->f[2]);
}

static void phatm2_on_elem_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY) return;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    /* RIT-X elite/boss multiplier */
    if (hc->source_slot == slot && aux->f[0] > 1.0 && sh_kit_is_elite_or_boss(b, e)) {
        hc->mul *= aux->f[0];
    }
    /* S1 unmove neural vulnerability (apply ONCE by owning source_uid, never stack across 12 phatm2s!) */
    if (hc->elem_id == SH_ELEM_NEURAL) {
        ShBuff *ub = oc_find_buff_mut(b, e, "phatm2:unmove");
        if (ub && ub->value > 1.0 && ub->source_uid == slot) hc->mul *= ub->value;
    }
}

static void phatm2_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !oc_valid_slot(b, slot) ||
        !oc_valid_slot(b, hc->target_slot)) return;
    if (hc->dmg_type != SH_DMG_ELEMENTAL || hc->elem_id != SH_ELEM_NEURAL || !(hc->amount > 0.0)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY || !e->alive) return;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt || aux->i[0] != 3 || (aux->bits & 4u)) return;
    if (sh_kit_skill_active(rt, slot) && !(sh_unit_stats_fast(b, e)->flags & SH_FLAG_BURST_LOCK)) {
        aux->bits |= 4u;
        phatm2_apply_s3_dot(rt, b, u, hc->target_slot);
        aux->bits &= ~4u;
    }
}

static void phatm2_on_elem_burst(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot) || !oc_valid_slot(b, hc->target_slot)) return;
    if (hc->elem_id != SH_ELEM_NEURAL) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (!sh_kit_unit_up(u) || e->side != SH_SIDE_ENEMY) return;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt) return;
    if (aux->f[5] > 0.0 && e->alive) {
        ShKitBuffSpec sp = {0};
        sp.aspd = -aux->f[5];
        sp.value = aux->f[5];
        ShBuff bf;
        sh_kit_buff_spec_to_buff(&sp, "phatm2:dream", 0.15, slot, &bf);
        bf.value = aux->f[5];
        sh_unit_apply_strongest(b, e, &bf);
    }
    if (aux->i[0] == 3 && sh_kit_skill_active(rt, slot) && oc_unit_in_range_of(b, u, e)) {
        phatm2_spawn_cage(rt, b, u, hc->target_slot, true);
    }
}

static void phatm2_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt) return;
    double dt = hc->dt > 0.0 ? hc->dt : SH_TICK;

    if (!sh_kit_unit_up(u)) return;

    /* T2: neural-burst ASPD cut globally (enemy attack neural dmg fires in phatm2_on_before_attack) */
    aux->f[10] += dt;
    if (aux->f[10] + 1e-9 >= 0.1) {
        aux->f[10] -= 0.1;
        if (aux->f[10] < 0.0) aux->f[10] = 0.0;
        double dream_aspd = aux->f[5];
        if (dream_aspd > 0.0) {
            for (int32_t i = 0; i < b->enemy_count; i++) {
                int32_t es = b->enemy_slots[i];
                if (!oc_valid_slot(b, es)) continue;
                ShUnit *e = &b->units[es];
                if (!e->alive || e->hidden) continue;
                if (oc_has_status_buff(b, e, SH_STATUS_NEURAL_BURST)) {
                    ShKitBuffSpec sp = {0};
                    sp.aspd = -dream_aspd;
                    sp.value = dream_aspd;
                    ShBuff bf;
                    sh_kit_buff_spec_to_buff(&sp, "phatm2:dream", 0.15, slot, &bf);
                    bf.value = dream_aspd;
                    sh_unit_apply_strongest(b, e, &bf);
                }
            }
        }
    }

    /* S2 Call summon management */
    if (aux->i[0] == 2 && sh_kit_skill_active(rt, slot)) {
        int32_t cs = aux->i[2];
        if (oc_valid_slot(b, cs) && b->units[cs].id == aux->i[3] && sh_kit_unit_up(&b->units[cs])) {
            ShUnit *call = &b->units[cs];
            int32_t max_lure = (int32_t)floor(sh_kit_bb(u, "max_target", 4.0));
            if (max_lure < 1) max_lure = 4;
            int32_t foes[SH_MAX_ENEMIES];
            int32_t fn = sh_kit_enemies_in_radius(b, cs, call->x, call->y, 2.0, true, false, false, foes, SH_MAX_ENEMIES);
            bool arrived = false;
            for (int32_t i = 0; i < fn; i++) {
                ShUnit *e = &b->units[foes[i]];
                double d = sh_hypot_fast(e->x - call->x, e->y - call->y);
                if (d <= 0.4 + 1e-9 && (sh_unit_stats_fast(b, e)->flags & SH_FLAG_ATTRACT)) {
                    arrived = true;
                    break;
                }
                if (aux->i[4] < max_lure && !(sh_unit_stats_fast(b, e)->flags & SH_FLAG_ATTRACT)) {
                    double rem = aux->f[9] - b->time;
                    if (rem < 0.1) rem = 0.1;
                    if (sh_kit_apply_attract(rt, b, cs, foes[i], call->tile_r, call->tile_c, rem)) {
                        aux->i[4]++;
                    }
                }
            }
            if (arrived || b->time + 1e-9 >= aux->f[9]) {
                double cx = call->x, cy = call->y;
                sh_token_retreat(&rt->tokens, b, cs, true);
                phatm2_detonate_call(rt, b, u, aux, cx, cy);
                aux->i[2] = -1;
                aux->f[11] = b->time + 25.0; /* redeploy cooldown */
            }
        } else if (aux->i[2] < 0 && b->time + 1e-9 >= aux->f[11]) {
            phatm2_spawn_call(rt, b, u, aux);
        }
    }
}

static void phatm2_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, SH_MAX_ENEMIES, true, false, foes);
    if (fn <= 0) return;
    int32_t tgt = foes[0];
    for (int32_t i = 0; i < fn; i++) {
        if (!(sh_unit_stats_fast(b, &b->units[foes[i]])->flags & SH_FLAG_BURST_LOCK)) {
            tgt = foes[i];
            break;
        }
    }
    double scale = sh_kit_bb(u, "atk_scale", 1.35);
    int32_t hits = (int32_t)floor(sh_kit_bb(u, "times", 2.0));
    if (hits < 1) hits = 2;
    ShKitDmgOpts opts;
    sh_kit_dmg_opts_default(&opts, SH_DMG_ARTS, scale);
    opts.is_attack = true;
    opts.is_skill = true;
    double main_amt = aux ? (sh_unit_stats_fast(b, u)->atk * aux->f[1]) : 0.0;
    if (aux) aux->bits |= 16u;
    for (int32_t i = 0; i < hits && b->units[tgt].alive; i++) {
        /* T1 triggers before each damage instance of S1 */
        if (aux && main_amt > 0.0) {
            sh_kit_deal_elem(b, u->slot, tgt, SH_ELEM_NEURAL, main_amt, 0.0, SH_DMG_ELEMENTAL, NULL);
            phatm2_t1_splash(b, u, tgt, aux->f[3], aux->f[2]);
        }
        if (b->units[tgt].alive) sh_kit_deal_damage(b, u->slot, tgt, &opts);
    }
    if (aux) aux->bits &= ~16u;
    if (b->units[tgt].alive) {
        double bd = sh_kit_bb(u, "unmove", 3.5);
        if (sh_kit_apply_status(b, tgt, u->slot, SH_STATUS_BIND, bd, 0.0)) {
            double amp = sh_kit_bb(u, "ep_damage_scale", 1.30);
            if (amp > 1.0 && bd > 0.0) {
                ShBuff *rb = oc_find_status_buff_mut(b, &b->units[tgt], SH_STATUS_BIND);
                double rd = (rb && isfinite(rb->time_left) && rb->time_left > 0.0) ? rb->time_left : bd;
                ShKitBuffSpec sp = {0};
                sp.value = amp;
                ShBuff bf;
                sh_kit_buff_spec_to_buff(&sp, "phatm2:unmove", rd, u->slot, &bf);
                bf.value = amp;
                sh_unit_apply_strongest(b, &b->units[tgt], &bf);
            }
        }
    }
}

static void phatm2_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (rt && aux) phatm2_spawn_call(rt, b, u, aux);
}

static void phatm2_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) sh_kit_despawn_tokens(rt, u->slot, SH_TOK_INERT_MARKER);
}

static void phatm2_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    oc_save_profile(b, u);
    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) p->priority = SH_PRIO_NOT_BURST;
    oc_set_range(b, u, OC_GRID_Y8, (int32_t)(sizeof(OC_GRID_Y8) / (2 * sizeof(int32_t))));
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt) return;
    /* Clear cage cooldowns on S3 start */
    for (int32_t i = 0; i < OC_CAGE_CAP; i++) {
        if (g_oc_cages[i].active && g_oc_cages[i].battle == b &&
            g_oc_cages[i].owner_slot == u->slot && g_oc_cages[i].owner_id == u->id) {
            g_oc_cages[i].until = 0.0;
        }
    }
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
    for (int32_t i = 0; i < fn; i++) {
        ShUnit *e = &b->units[foes[i]];
        if (sh_unit_stats_fast(b, e)->flags & SH_FLAG_BURST_LOCK) {
            phatm2_t1_splash(b, u, foes[i], aux->f[3], aux->f[2]);
            if (e->alive && oc_has_status_buff(b, e, SH_STATUS_NEURAL_BURST)) {
                phatm2_spawn_cage(rt, b, u, foes[i], false);
            }
        }
    }
}

static void phatm2_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    double rec = sh_kit_bb(u, "talent@ep_break_recover_speed", 0.50);
    if (!(rec > 0.0)) return;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
    for (int32_t i = 0; i < fn; i++) {
        ShBuff *nb = oc_find_status_buff_mut(b, &b->units[foes[i]], SH_STATUS_NEURAL_BURST);
        if (nb && isfinite(nb->time_left)) {
            nb->time_left -= dt * rec;
            if (nb->time_left < 0.0) nb->time_left = 0.0;
        }
    }
}

static void phatm2_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    oc_restore_range(b, u);
    oc_restore_profile(b, u);
    char dkey[48];
    snprintf(dkey, sizeof(dkey), "phatm2:s3dot:%d", u->id);
    uint32_t kh = sh_key_hash(dkey);
    for (int32_t i = 0; i < OC_DOT_CAP; i++) {
        if (g_oc_dots[i].active && g_oc_dots[i].battle == b && g_oc_dots[i].tag_hash == kh) {
            g_oc_dots[i].active = false;
        }
    }
    double after_sec = sh_kit_bb(u, "phatm2_s_3[token_cooldown].interval", 30.0);
    for (int32_t i = 0; i < OC_CAGE_CAP; i++) {
        if (g_oc_cages[i].active && g_oc_cages[i].battle == b &&
            g_oc_cages[i].owner_slot == u->slot && g_oc_cages[i].owner_id == u->id) {
            g_oc_cages[i].until = b->time + after_sec;
        }
    }
}

static void phatm2_on_death(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !oc_valid_slot(b, slot)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!rt) return;
    int32_t uid = b->units[slot].id;
    for (int32_t i = 0; i < OC_CAGE_CAP; i++) {
        OcPhatm2Cage *cg = &g_oc_cages[i];
        if (cg->active && cg->battle == b && cg->owner_slot == slot && cg->owner_id == uid) {
            int32_t cs = cg->cage_slot;
            int32_t cid = cg->cage_id;
            cg->active = false;
            if (oc_valid_slot(b, cs) && b->units[cs].id == cid && b->units[cs].alive) {
                sh_token_retreat(&rt->tokens, b, cs, true);
            }
        }
    }
}

static bool kit_char_1042_phatm2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = oc_sel_skill(ctx, "skchr_phatm2_1", "skchr_phatm2_2", "skchr_phatm2_3", 3);
    OcUnitAux *aux = oc_aux_get(b, u, true);
    if (!aux) return false;
    aux->i[0] = sel;
    aux->i[2] = -1;
    aux->last_attacks = u->stat_attacks;

    bool mod_x = oc_has_mod(ctx, "uniequip_002_phatm2", 1);
    bool mod_x2 = oc_has_mod(ctx, "uniequip_002_phatm2", 2);

    aux->f[0] = sh_kit_trait_bb(u, "ep_damage_scale", mod_x ? 1.18 : 1.0);
    aux->f[1] = sh_kit_talent_bb(u, 0, "attack@ep_damage_ratio", 0.33);
    aux->f[2] = sh_kit_talent_bb(u, 0, "ep_damage_ratio", 0.23);
    aux->f[3] = sh_kit_talent_bb(u, 0, "range_radius", 1.3);
    aux->f[4] = sh_kit_bb(u, "talent@range_radius", 1.5);
    aux->f[5] = fabs(sh_kit_talent_bb(u, 1, "attack_speed", mod_x2 ? 24.0 : 16.0));
    aux->f[6] = sh_kit_talent_bb(u, 1, "value", mod_x2 ? 90.0 : 70.0);

    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) { p->dmg_type = SH_DMG_ARTS; p->can_hit_fly = true; }

    if (sh_kit_once(ctx->rt, "phatm2:shared")) {
        sh_hooks_on(ctx->bus, SH_HOOK_BEFORE_ATTACK, phatm2_palsy_after_before_attack, NULL, -10, -1, false);
        sh_hooks_on(ctx->bus, SH_HOOK_HIT, phatm2_cage_on_hit, NULL, 1000, -1, false);
        sh_hooks_on(ctx->bus, SH_HOOK_HP_DAMAGE, phatm2_cage_on_hp_dmg, NULL, 0, -1, false);
        sh_hooks_on(ctx->bus, SH_HOOK_TICK, phatm2_cage_on_tick, NULL, 0, -1, false);
    }
    oc_hook(ctx, SH_HOOK_BEFORE_ATTACK, phatm2_on_before_attack, (void *)(intptr_t)u->slot, 20, false);
    oc_hook(ctx, SH_HOOK_HIT, phatm2_on_hit, (void *)(intptr_t)u->slot, -1000, false);
    oc_hook(ctx, SH_HOOK_ELEMENT_HIT, phatm2_on_elem_hit, (void *)(intptr_t)u->slot, 0, false);
    if (sel == 3) oc_hook(ctx, SH_HOOK_DAMAGED, phatm2_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_ELEMENT_BURST, phatm2_on_elem_burst, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_TICK, phatm2_on_tick, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_DEATH, phatm2_on_death, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            oc_sp_cost(u, 3.0), oc_init_sp(u, 0.0), true, NULL, phatm2_s1_atk, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.aspd = sh_kit_bb(u, "attack_speed", 30.0);
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            oc_sp_cost(u, 40.0), oc_init_sp(u, 20.0), 0.0, &sb,
            phatm2_s2_start, phatm2_s2_end, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.90);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            oc_sp_cost(u, 45.0), oc_init_sp(u, 25.0), oc_dur(u, 30.0), &sb,
            phatm2_s3_start, phatm2_s3_end, phatm2_s3_tick, NULL);
        oc_set_trigger_grid(sk, OC_GRID_Y8, (int32_t)(sizeof(OC_GRID_Y8) / (2 * sizeof(int32_t))));
    }
    return true;
}

/* =========================================================================
 * 3/26. Phantom (char_250_phatom) — op-phatom.js
 * Executor Specialist. All 3 skills are passive on-deploy effects.
 * EXE-X: twin respawn -16s; EXE-Y: lonely +10% ATK, stage 2+ both +10% ATK.
 * T1/T2: Mirror Twin summon (token_10007_phatom_twin) with same deploy skill.
 * S1: Physical dodge + physical shield for 10s.
 * S2: 10 stacks of +ATK%, 1 consumed per damage dealt.
 * S3: x-4 ground AoE physical + radial push + 1 random status (sluggish/stun/bind).
 * ========================================================================= */

static void phatom_apply_deploy_skill(ShBattle *b, ShUnit *u, int32_t sel, const ShUnit *bb_owner, const char *key_prefix) {
    if (!b || !sh_kit_unit_up(u)) return;
    if (sel == 1) {
        double dur = sh_kit_bb(bb_owner, "duration", 10.0);
        double prob = sh_kit_bb(bb_owner, "prob", 0.50);
        double hpr = sh_kit_bb(bb_owner, "hp_ratio", 0.50);
        char k1[48], k2[48];
        snprintf(k1, sizeof(k1), "%s:evade", key_prefix);
        snprintf(k2, sizeof(k2), "%s:shield", key_prefix);
        if (prob > 0.0) sh_kit_add_dodge(b, u->slot, u->slot, k1, prob, 0.0, dur);
        double sh = sh_unit_stats_fast(b, u)->max_hp * hpr;
        if (sh > 0.0) sh_kit_add_shield(b, u->slot, u->slot, k2, sh, dur, (uint8_t)(1u << SH_DMG_PHYS));
    } else if (sel == 2) {
        int32_t times = (int32_t)floor(sh_kit_bb(bb_owner, "times", 10.0));
        double atk = sh_kit_bb(bb_owner, "atk", 0.16);
        if (times > 0 && atk > 0.0) {
            ShKitBuffSpec sp = {0};
            sp.atk_pct = atk;
            sp.stacks = times;
            sp.max_stacks = times > 80 ? times : 80;
            sp.refresh = SH_REFRESH_STACK;
            sh_kit_add_buff(b, u->slot, u->slot, key_prefix, &sp);
        }
    } else {
        double scale = sh_kit_bb(bb_owner, "atk_scale", 2.50);
        int32_t force = (int32_t)lround(sh_kit_bb(bb_owner, "force", 0.0));
        int32_t pick = sh_rng_int(&b->rng, 3);
        ShStatusId st = (pick == 0) ? SH_STATUS_SLUGGISH : (pick == 1 ? SH_STATUS_STUN : SH_STATUS_BIND);
        double sdur = (pick == 0) ? sh_kit_bb(bb_owner, "sluggish", 3.5)
                    : (pick == 1 ? sh_kit_bb(bb_owner, "stun", 2.5)
                                 : sh_kit_bb(bb_owner, "root", 3.5));
        int32_t foes[SH_MAX_ENEMIES];
        int32_t n = sh_kit_enemies_in_range(b, u->slot, SH_KIT_GRID_NINE, 9, false, true, false, foes, SH_MAX_ENEMIES);
        ShKitDmgOpts opts;
        sh_kit_dmg_opts_default(&opts, SH_DMG_PHYS, scale);
        opts.is_skill = true;
        for (int32_t i = 0; i < n; i++) {
            if (!b->units[foes[i]].alive) continue;
            sh_kit_deal_damage(b, u->slot, foes[i], &opts);
            if (b->units[foes[i]].alive) sh_kit_push_from(b, u->slot, foes[i], u->x, u->y, force, false, false);
            if (b->units[foes[i]].alive && sdur > 0.0) sh_kit_apply_status(b, foes[i], u->slot, st, sdur, 0.0);
        }
    }
}

static void phatom_consume_s2_stack(ShBattle *b, ShUnit *u, const char *key) {
    ShBuff *bf = oc_find_buff_mut(b, u, key);
    if (!bf) return;
    if (bf->stacks > 1) {
        bf->stacks--;
        sh_unit_mark_dirty(u);
    } else {
        sh_kit_remove_buff_tag(b, u->slot, key);
    }
}

static void phatom_spawn_twin(ShKitRuntime *rt, ShBattle *b, ShUnit *u, OcUnitAux *aux) {
    if (!oc_is_synthetic_arena(rt, u->slot)) return;
    int32_t tr = u->tile_r, tc = u->tile_c;
    if (!sh_kit_free_tile_around(b, u, false, true, &tr, &tc)) return;
    ShTokenSpec ts;
    sh_token_spec_init(&ts, SH_TOK_SUMMON_MELEE);
    ts.ground = true;
    ts.copy_owner_stats = true;
    ts.owner_hp_scale = 0.85;
    ts.owner_atk_scale = 0.85;
    ts.owner_def_scale = 0.85;
    ts.deploy_limit = 1;
    ts.leaves_with_owner = true;
    ts.base.block_cnt = 1.0;
    ts.base.respawn_time = aux->f[2];
    int32_t tslot = sh_kit_spawn_token(rt, u->slot, "token_10007_phatom_twin", tr, tc, (ShDir)u->dir, &ts);
    if (tslot >= 0) {
        aux->i[1] = tslot;
        aux->i[2] = b->units[tslot].id;
        aux->i[3] = b->units[tslot].stat_attacks;
        ShKitBuffSpec nh = {0};
        nh.flags = SH_FLAG_NO_HEAL;
        nh.persist = true;
        sh_kit_add_buff(b, tslot, u->slot, "phatom:twin:noheal", &nh);
        phatom_apply_deploy_skill(b, &b->units[tslot], aux->i[0], u, "phatom:twin:skill");
        aux->f[3] = b->time + aux->f[2];
    }
}

static void phatom_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt || !sh_kit_unit_up(u)) return;
    if (aux->last_deploy_seq == u->deploy_seq) return;
    aux->last_deploy_seq = u->deploy_seq;
    phatom_apply_deploy_skill(b, u, aux->i[0], u, "phatom:skill");
    if (aux->i[1] < 0) phatom_spawn_twin(rt, b, u, aux);
}

static void phatom_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux || aux->i[0] != 2 || hc->dmg_type == SH_DMG_ELEMENTAL) return;
    if (!oc_valid_slot(b, hc->target_slot) || b->units[hc->target_slot].side == u->side) return;
    if (hc->source_slot == slot) {
        phatom_consume_s2_stack(b, u, "phatom:skill");
    } else if (aux->i[1] >= 0 && hc->source_slot == aux->i[1] &&
               oc_valid_slot(b, aux->i[1]) && b->units[aux->i[1]].id == aux->i[2]) {
        phatom_consume_s2_stack(b, &b->units[aux->i[1]], "phatom:twin:skill");
    }
}

static void phatom_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt) return;

    if (!sh_kit_unit_up(u)) return;

    /* Fallback first-deploy trigger (if deployed before SH_HOOK_DEPLOY attached) */
    if (aux->last_deploy_seq != u->deploy_seq) {
        aux->last_deploy_seq = u->deploy_seq;
        phatom_apply_deploy_skill(b, u, aux->i[0], u, "phatom:skill");
        if (aux->i[1] < 0) phatom_spawn_twin(rt, b, u, aux);
    }

    /* Twin check & EXE-Y both-alive buff */
    bool twin_up = false;
    int32_t ts = aux->i[1];
    if (oc_valid_slot(b, ts) && b->units[ts].id == aux->i[2] && sh_kit_unit_up(&b->units[ts])) {
        twin_up = true;
    } else if (ts >= 0 && b->time + 1e-9 >= aux->f[3]) {
        phatom_spawn_twin(rt, b, u, aux);
    }

    if (aux->f[0] > 0.0) {
        ShKitBuffSpec sp = {0};
        sp.atk_pct = aux->f[0];
        sh_kit_hold_buff(b, slot, slot, "trait:phatom:lonely", oc_no_operator_beside(b, u), &sp);
    }
    if (aux->f[1] > 0.0) {
        ShKitBuffSpec sp = {0};
        sp.atk_pct = aux->f[1];
        sh_kit_hold_buff(b, slot, slot, "module:phatom:both", twin_up, &sp);
        if (twin_up) sh_kit_hold_buff(b, ts, slot, "module:phatom:both", true, &sp);
    }
}

static bool kit_char_250_phatom(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = oc_sel_skill(ctx, "skchr_phatom_1", "skchr_phatom_2", "skchr_phatom_3", 2);
    OcUnitAux *aux = oc_aux_get(b, u, true);
    if (!aux) return false;
    aux->i[0] = sel;
    aux->i[1] = -1;
    aux->last_attacks = u->stat_attacks;
    aux->last_deploy_seq = -1;

    bool mod_x3 = oc_has_mod(ctx, "uniequip_002_phatom", 3);
    bool mod_y = oc_has_mod(ctx, "uniequip_003_phatom", 1);
    bool mod_y2 = oc_has_mod(ctx, "uniequip_003_phatom", 2);

    /* Only EXE-Y grants lonely ATK; ISW-A trait bb is roguelike-only */
    aux->f[0] = mod_y ? sh_kit_trait_bb(u, "atk", 0.10) : 0.0;
    aux->f[1] = mod_y2 ? 0.10 : 0.0;
    aux->f[2] = mod_x3 ? 29.0 : 35.0; /* twin respawn */

    oc_hook(ctx, SH_HOOK_DEPLOY, phatom_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    if (sel == 2) oc_hook(ctx, SH_HOOK_DAMAGED, phatom_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_TICK, phatom_on_tick, (void *)(intptr_t)u->slot, 0, false);
    sh_kit_setup_skill_passive(ctx->rt, u->slot, NULL, NULL, NULL, NULL);
    return true;
}

/* =========================================================================
 * 4/26. Fiammetta (char_300_phenxi) — op-phenxi.js
 * Artilleryman Sniper (splash 1.0).
 * ART-Y: +100 flat DEF ignore; T2 +33 out / +10 in skill.
 * ART-X: x1.10 vs blocked; T1 bleed floor 50.3%, peak +30%/+60%.
 * T1: Every 0.1s loses ceil(0.5% current HP) (never below 1); Peak ATK >50%/80%.
 * T2: +30 ASPD outside timed skills.
 * S1: Duration +ATK, targets ground only (splash hits air).
 * S2: Instant scorch shell 4 tiles ahead + scorch marks every 0.66 tiles (0.8s).
 * S3: Toggle continuous bombardment to farthest tile ahead (outer 2.0, core 1.1).
 * ========================================================================= */

typedef struct PhenxiBlastTask {
    bool active;
    int32_t unit_slot;
    int32_t unit_id;
    double x;
    double y;
    double radius;
    double scale;
} PhenxiBlastTask;

static PhenxiBlastTask g_phenxi_blasts[128];

static void phenxi_blast_cb(ShBattle *b, uint32_t sched_id, int32_t fire_count, void *ud) {
    (void)sched_id; (void)fire_count;
    int32_t idx = (int32_t)(intptr_t)ud;
    if (idx < 0 || idx >= 128 || !g_phenxi_blasts[idx].active) return;
    PhenxiBlastTask t = g_phenxi_blasts[idx];
    g_phenxi_blasts[idx].active = false;
    if (!b || !oc_valid_slot(b, t.unit_slot) || b->units[t.unit_slot].id != t.unit_id) return;
    ShUnit *u = &b->units[t.unit_slot];
    if (!sh_kit_unit_up(u)) return;
    ShKitDmgOpts opts;
    sh_kit_dmg_opts_default(&opts, SH_DMG_PHYS, t.scale);
    opts.is_skill = true;
    opts.is_splash = true;
    sh_kit_deal_splash(b, u->slot, t.x, t.y, t.radius, &opts, true, false, 0, NULL);
}

static void phenxi_schedule_blast(ShBattle *b, ShUnit *u, double delay, double x, double y, double r, double scale) {
    if (!b || !b->hooks) return;
    int32_t idx = -1;
    for (int32_t i = 0; i < 128; i++) {
        if (!g_phenxi_blasts[i].active) { idx = i; break; }
    }
    if (idx < 0) return;
    g_phenxi_blasts[idx].active = true;
    g_phenxi_blasts[idx].unit_slot = u->slot;
    g_phenxi_blasts[idx].unit_id = u->id;
    g_phenxi_blasts[idx].x = x;
    g_phenxi_blasts[idx].y = y;
    g_phenxi_blasts[idx].radius = r;
    g_phenxi_blasts[idx].scale = scale;
    sh_sched_after(b->hooks, b->time, delay, phenxi_blast_cb, (void *)(intptr_t)idx, u->slot, false);
}

static void phenxi_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !oc_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    if (e->side == SH_SIDE_ENEMY && e->blocked_by >= 0 && aux->f[8] > 1.0) {
        hc->amount *= aux->f[8];
    }
}

static void phenxi_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt || !sh_kit_unit_up(u)) return;
    double dt = hc->dt > 0.0 ? hc->dt : SH_TICK;

    /* T1 bleed every 0.1s */
    double ratio = aux->f[0];
    double floor_r = aux->f[1];
    if (ratio > 0.0) {
        aux->f[9] += dt;
        while (aux->f[9] + 1e-9 >= 0.1) {
            aux->f[9] -= 0.1;
            double hr = oc_hp_ratio(b, u);
            if (u->hp > 1.0 && !(floor_r > 0.0 && hr <= floor_r)) {
                double n = ceil(u->hp * ratio - 1e-9);
                if (n > u->hp - 1.0) n = u->hp - 1.0;
                if (n > 0.0) sh_deal_hp_lose(b, slot, slot, n);
            }
        }
    }

    /* T1 Peak performance */
    double hr = oc_hp_ratio(b, u);
    double peak = (hr > aux->f[5]) ? aux->f[4] : ((hr > aux->f[3]) ? aux->f[2] : 0.0);
    ShKitBuffSpec pk = {0};
    pk.atk_pct = peak;
    sh_kit_hold_buff(b, slot, slot, "talent:phenxi:peak", peak > 0.0, &pk);

    /* T2 ASPD outside/inside timed skill */
    bool running = (aux->i[0] != 2) && sh_kit_skill_active(rt, slot);
    double aspd = running ? aux->f[7] : aux->f[6];
    ShKitBuffSpec as = {0};
    as.aspd = aspd;
    sh_kit_hold_buff(b, slot, slot, "talent:phenxi:aspd", fabs(aspd) > 1e-9, &as);
}

static void phenxi_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    oc_save_profile(b, u);
    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) p->can_hit_fly = false;
}

static void phenxi_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    oc_restore_profile(b, u);
}

static void phenxi_s2_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t dr = 0, dc = 0;
    sh_dir_vec((ShDir)u->dir, &dr, &dc);
    double scale = sh_kit_bb(u, "atk_scale", 2.50);
    double scale2 = sh_kit_bb(u, "atk_scale_2", 1.35);
    double step = sh_kit_bb(u, "dist", 0.66);
    phenxi_schedule_blast(b, u, 4.0 / 8.0, u->x + (double)dc * 4.0, u->y + (double)dr * 4.0, 1.5, scale);
    if (step > 0.05) {
        for (int32_t k = 1; (double)k * step < 4.0 - 1e-9 && k <= 10; k++) {
            double d = (double)k * step;
            phenxi_schedule_blast(b, u, d / 8.0 + 0.8,
                                  u->x + (double)dc * d, u->y + (double)dr * d, 1.1, scale2);
        }
    }
}

static void phenxi_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    oc_save_profile(b, u);
    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) p->no_attack = true;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (aux) aux->f[10] = 0.0;
}

static void phenxi_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    if (!oc_can_act(b, u)) return;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    aux->f[10] -= dt;
    if (aux->f[10] > 1e-9 || (sh_unit_stats_fast(b, u)->flags & SH_FLAG_DISARM)) return;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    aux->f[10] = us->interval > 0.1 ? us->interval : 2.8;

    /* Find farthest tile ahead in range */
    int32_t dr = 0, dc = 0;
    sh_dir_vec((ShDir)u->dir, &dr, &dc);
    double tx = u->x + (double)dc * 4.0;
    double ty = u->y + (double)dr * 4.0;
    if (u->ally_idx >= 0 && b->ally_ranges) {
        const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
        int32_t best_lc = -1;
        for (int32_t i = 0; i < ar->range_key_count; i++) {
            int32_t k = ar->range_keys[i];
            int32_t r = k / SH_COLS, c = k % SH_COLS;
            int32_t lr = 0, lc = 0;
            sh_to_local(r - u->tile_r, c - u->tile_c, (ShDir)u->dir, &lr, &lc);
            if (lr == 0 && lc > best_lc) {
                best_lc = lc;
                tx = (double)c;
                ty = (double)r;
            }
        }
    }
    u->stat_attacks++;
    u->last_attack_at = b->time;
    double lo = sh_kit_bb(u, "attack@atk_scale_2", 1.10);
    double hi = sh_kit_bb(u, "attack@atk_scale", 2.00);
    if (hi < lo) hi = lo;
    double core = sh_kit_bb(u, "attack@dist", 1.1);
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_radius(b, u->slot, tx, ty, 2.0, true, false, false, foes, SH_MAX_ENEMIES);
    for (int32_t i = 0; i < fn; i++) {
        ShUnit *e = &b->units[foes[i]];
        double dist = sh_hypot_fast(e->x - tx, e->y - ty);
        double sc = (dist <= core + 1e-9) ? hi : lo;
        ShKitDmgOpts opts;
        sh_kit_dmg_opts_default(&opts, SH_DMG_PHYS, sc);
        opts.is_attack = true;
        opts.is_skill = true;
        opts.is_splash = true;
        sh_kit_deal_damage(b, u->slot, foes[i], &opts);
    }
}

static void phenxi_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    oc_restore_profile(b, u);
}

static bool kit_char_300_phenxi(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = oc_sel_skill(ctx, "skchr_phenxi_1", "skchr_phenxi_2", "skchr_phenxi_3", 3);
    OcUnitAux *aux = oc_aux_get(b, u, true);
    if (!aux) return false;
    aux->i[0] = sel;

    bool mod_y = oc_has_mod(ctx, "uniequip_002_phenxi", 1);
    bool mod_y3 = oc_has_mod(ctx, "uniequip_002_phenxi", 3);
    bool mod_x = oc_has_mod(ctx, "uniequip_003_phenxi", 1);
    bool mod_x3 = oc_has_mod(ctx, "uniequip_003_phenxi", 3);
    bool mod_isw = oc_has_mod(ctx, "uniequip_004_phenxi", 1);

    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) { p->splash_radius = 1.0; p->can_hit_fly = true; }

    /* ISW-A roguelike module parts do not apply outside roguelike mode */
    aux->f[0] = mod_isw ? 0.005 : sh_kit_talent_bb(u, 0, "hp_ratio", 0.005);
    aux->f[1] = mod_isw ? 0.0 : sh_kit_talent_bb(u, 0, "min_hp_ratio", mod_x3 ? 0.503 : 0.0);
    aux->f[2] = mod_isw ? 0.25 : sh_kit_talent_bb(u, 0, "phenxi_t_1[peak_1].peak_performance.atk", mod_x3 ? 0.30 : 0.25);
    aux->f[3] = mod_isw ? 0.50 : sh_kit_talent_bb(u, 0, "phenxi_t_1[peak_1].peak_performance.hp_ratio", 0.50);
    aux->f[4] = mod_isw ? 0.50 : sh_kit_talent_bb(u, 0, "phenxi_t_1[peak_2].peak_performance.atk", mod_x3 ? 0.60 : 0.50);
    aux->f[5] = mod_isw ? 0.80 : sh_kit_talent_bb(u, 0, "phenxi_t_1[peak_2].peak_performance.hp_ratio", 0.80);
    aux->f[6] = mod_isw ? 30.0 : sh_kit_talent_bb(u, 1, "attack_speed", mod_y3 ? 33.0 : 30.0);
    aux->f[7] = mod_isw ? 0.0 : sh_kit_talent_bb(u, 1, "phenxi_e_t_2[in_skill].attack_speed", mod_y3 ? 10.0 : 0.0);
    aux->f[8] = mod_isw ? 1.0 : sh_kit_trait_bb(u, "atk_scale", mod_x ? 1.10 : 1.0);

    double def_pierce = mod_isw ? 0.0 : sh_kit_trait_bb(u, "def_penetrate_fixed", mod_y ? 100.0 : 0.0);
    if (def_pierce > 0.0) {
        ShKitBuffSpec sp = {0};
        sp.def_ignore_flat = def_pierce;
        sp.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "trait:phenxi:pierce", &sp);
    }

    oc_hook(ctx, SH_HOOK_HIT, phenxi_on_hit, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_TICK, phenxi_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.15);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            oc_sp_cost(u, 22.0), oc_init_sp(u, 10.0), oc_dur(u, 30.0), &sb,
            phenxi_s1_start, phenxi_s1_end, NULL, NULL);
    } else if (sel == 2) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            oc_sp_cost(u, 7.0), oc_init_sp(u, 0.0), true, NULL, phenxi_s2_atk, NULL);
    } else {
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            oc_sp_cost(u, 15.0), oc_init_sp(u, 0.0), 0.0, NULL,
            phenxi_s3_start, phenxi_s3_end, phenxi_s3_tick, NULL);
    }
    return true;
}

/* =========================================================================
 * 5/26. Rosa (char_197_poca) — op-poca.js
 * Besieger Sniper (priority heaviest).
 * SIE-X: x1.15 vs weight >= 3; stage 2+ extra 60% physical hit vs weight >= 3.
 * SIE-Y: distance damage up to +12%; stage 3 students +14% + 15% per active skill.
 * T1: +60% DEF ignore vs weight >= 3.
 * T2: Team Ursus students +10% ATK.
 * S1: Duration +ATK.
 * S2: Duration +ATK, 2 targets.
 * S3: Duration +ATK, harpoons up to 3 heaviest enemies, binds and strikes 1/s.
 * ========================================================================= */

static void poca_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !oc_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY) return;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    double w = sh_unit_stats_fast(b, e)->mass_level;
    if (w >= aux->f[0] - 1e-9) {
        if (aux->f[1] > 0.0) hc->def_ign_pct += aux->f[1];
        if (aux->f[2] > 1.0) hc->amount *= aux->f[2];
    }
    if (aux->f[4] > 0.0) {
        double d = sh_hypot_fast(e->x - u->x, e->y - u->y);
        double lo = aux->f[5], hi = aux->f[6];
        double t = (d - lo) / fmax(1e-6, hi - lo);
        if (t < 0.0) t = 0.0;
        if (t > 1.0) t = 1.0;
        hc->mul *= (1.0 + aux->f[4] * t);
    }
}

static void poca_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !oc_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux || aux->bits & 1u) return;
    if (aux->f[3] > 0.0 && e->side == SH_SIDE_ENEMY && e->alive &&
        sh_unit_stats_fast(b, e)->mass_level >= aux->f[0] - 1e-9) {
        aux->bits |= 1u;
        ShKitDmgOpts opts;
        sh_kit_dmg_opts_default(&opts, SH_DMG_PHYS, aux->f[3]);
        opts.def_ignore_pct = aux->f[1];
        opts.is_talent = true;
        sh_kit_deal_damage(b, slot, hc->target_slot, &opts);
        aux->bits &= ~1u;
    }
}

static void poca_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt) return;

    /* T2 team student buff + SIE-Y active-skill student bonus every 0.3s */
    aux->f[10] += (hc->dt > 0.0 ? hc->dt : SH_TICK);
    if (aux->f[10] + 1e-9 >= 0.3) {
        aux->f[10] = 0.0;
        double base_atk = aux->f[7];
        double per_sk = aux->f[8];
        double cap_sk = aux->f[9];
        int32_t in_sk = 0;
        if (per_sk > 0.0) {
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t as = b->ally_slots[i];
                if (oc_valid_slot(b, as) && b->units[as].player_idx == u->player_idx &&
                    sh_kit_unit_up(&b->units[as]) && oc_is_ursus_student(rt, &b->units[as]) &&
                    sh_kit_skill_active(rt, as)) {
                    in_sk++;
                }
            }
        }
        double bonus = fmin(cap_sk, per_sk * (double)in_sk);
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t as = b->ally_slots[i];
            if (!oc_valid_slot(b, as) || b->units[as].player_idx != u->player_idx) continue;
            if (!oc_is_ursus_student(rt, &b->units[as])) continue;
            if (base_atk > 0.0) {
                ShKitBuffSpec sp = {0};
                sp.atk_pct = base_atk;
                sp.persist = true;
                sh_kit_add_buff(b, as, slot, "talent:poca:students", &sp);
            }
            ShKitBuffSpec dr = {0};
            dr.atk_pct = bonus;
            sh_kit_hold_buff(b, as, slot, "talent:poca:studentSkills", bonus > 0.0, &dr);
        }
    }
}

static void poca_s3_strike(ShBattle *b, ShUnit *u, OcUnitAux *aux) {
    if (!oc_can_act(b, u) || aux->i[2] <= 0) return;
    aux->i[2]--;
    ShKitDmgOpts opts;
    sh_kit_dmg_opts_default(&opts, SH_DMG_PHYS, 1.0);
    opts.is_attack = true;
    opts.is_skill = true;
    for (int32_t i = 0; i < aux->mark_count; i++) {
        int32_t es = aux->marks[i].r;
        if (oc_valid_slot(b, es) && b->units[es].id == aux->marks[i].enemy_id && b->units[es].alive) {
            sh_kit_deal_damage(b, u->slot, es, &opts);
        }
    }
}

static void poca_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    oc_save_profile(b, u);
    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) p->no_attack = true;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    int32_t max_t = (int32_t)floor(sh_kit_bb(u, "max_target", 3.0));
    if (max_t < 1) max_t = 3;
    if (max_t > OC_MARK_CAP) max_t = OC_MARK_CAP;
    int32_t picked[OC_MARK_CAP];
    int32_t n = sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_HIGHEST_WEIGHT, max_t, true, false, picked);
    aux->mark_count = n;
    double dur = sk ? sk->time_left : oc_dur(u, 7.0);
    double iv = sh_kit_bb(u, "hit_interval", 1.0);
    if (iv < 0.1) iv = 0.1;
    aux->i[2] = (int32_t)floor(sh_kit_bb(u, "hit_duration", dur) / iv);
    if (aux->i[2] < 1) aux->i[2] = 6;
    aux->f[11] = iv;
    aux->f[12] = iv; /* strike immediately on first tick */
    for (int32_t i = 0; i < n; i++) {
        aux->marks[i].r = picked[i];
        aux->marks[i].enemy_id = b->units[picked[i]].id;
        sh_kit_apply_status(b, picked[i], u->slot, SH_STATUS_BIND, dur, 0.0);
    }
}

static void poca_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)ud;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    uint64_t fl = sh_unit_stats_fast(b, u)->flags;
    if (fl & (SH_FLAG_STUN | SH_FLAG_FREEZE | SH_FLAG_SILENCE)) {
        sh_skill_rt_end(sk, b, u, SH_SK_END_MANUAL);
        return;
    }
    int32_t alive_links = 0;
    for (int32_t i = 0; i < aux->mark_count; i++) {
        int32_t es = aux->marks[i].r;
        if (oc_valid_slot(b, es) && b->units[es].id == aux->marks[i].enemy_id &&
            b->units[es].alive && !b->units[es].hidden) {
            alive_links++;
        }
    }
    if (alive_links == 0) {
        sh_skill_rt_end(sk, b, u, SH_SK_END_MANUAL);
        return;
    }
    aux->f[12] += dt;
    if (aux->f[12] + 1e-9 >= aux->f[11]) {
        aux->f[12] -= aux->f[11];
        poca_s3_strike(b, u, aux);
    }
}

static void poca_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    oc_restore_profile(b, u);
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (aux) aux->mark_count = 0;
}

static bool kit_char_197_poca(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = oc_sel_skill(ctx, "skcom_atk_up[3]", "skchr_poca_2", "skchr_poca_3", 3);
    OcUnitAux *aux = oc_aux_get(b, u, true);
    if (!aux) return false;
    aux->i[0] = sel;

    bool mod_x = oc_has_mod(ctx, "uniequip_002_poca", 1);
    bool mod_x2 = oc_has_mod(ctx, "uniequip_002_poca", 2);
    bool mod_y = oc_has_mod(ctx, "uniequip_003_poca", 1);
    bool mod_y3 = oc_has_mod(ctx, "uniequip_003_poca", 3);

    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) { p->priority = SH_PRIO_HEAVIEST; p->can_hit_fly = true; }

    aux->f[0] = sh_kit_talent_bb(u, 0, "value", 3.0);
    aux->f[1] = sh_kit_talent_bb(u, 0, "def_penetrate", 0.60);
    aux->f[2] = mod_x ? sh_kit_talent_bb(u, 0, "atk_scale", 1.15) : 1.0;
    aux->f[3] = sh_kit_talent_bb(u, 0, "extra_atk_scale", mod_x2 ? 0.60 : 0.0);
    aux->f[4] = sh_kit_trait_bb(u, "damage_scale", mod_y ? 0.12 : 0.0);
    aux->f[5] = sh_kit_trait_bb(u, "min_dist", 1.0);
    aux->f[6] = sh_kit_trait_bb(u, "max_dist", 4.5);
    aux->f[7] = sh_kit_talent_bb(u, 1, "atk", mod_y3 ? 0.14 : 0.10);
    aux->f[8] = opc_hidden_bb(ctx->rt, u, "init_atk", mod_y3 ? 0.15 : 0.0);
    aux->f[9] = opc_hidden_bb(ctx->rt, u, "max_atk", mod_y3 ? 0.45 : 0.45);
    aux->f[10] = 0.3;

    oc_hook(ctx, SH_HOOK_HIT, poca_on_hit, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_DAMAGED, poca_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_TICK, poca_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.00);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 30.0), oc_init_sp(u, 15.0), oc_dur(u, 30.0), &sb,
            NULL, NULL, NULL, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.90);
        sb.max_targets = sh_kit_bb(u, "attack@max_target", 2.0) - 1.0;
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 70.0), oc_init_sp(u, 55.0), oc_dur(u, 60.0), &sb,
            NULL, NULL, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.25);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 32.0), oc_init_sp(u, 22.0), oc_dur(u, 7.0), &sb,
            poca_s3_start, poca_s3_end, poca_s3_tick, NULL);
    }
    return true;
}

/* =========================================================================
 * 6/26. Radian (char_4195_radian) — op-radian.js
 * Summoner Supporter (ranged arts). SO-A/SO-B are roguelike-only (ignored).
 * T1: Summon deck (5 held, max 3 deployed):
 *     S1 = Tower1 (melee block 3), S2 = Tower2 (melee block 2, shoots straight
 *     bullets; 3 bullets in S2), S3 = Tower3 (ranged arts + relay link attack).
 * T2: Every 1s inspires standing summons for 15% of Radian's ATK/DEF/MaxHP.
 * S1: +1 stock, DEF+ & barrier (hp_ratio * maxHP, phys/arts/true) on self+summons.
 * S2: +1 stock, ATK+ on self+summons, Tower2 fires 3-bullet volley.
 * S3: +1 stock, ATK+ on self+summons, hits by Radian/summons apply sluggish
 *     + artsFragile.
 * ========================================================================= */

static void radian_inspire_summon(ShBattle *b, ShUnit *owner, int32_t tslot, const OcUnitAux *aux) {
    if (!oc_valid_slot(b, tslot) || !sh_kit_unit_up(&b->units[tslot])) return;
    const ShUnitStats *os = sh_unit_stats_fast(b, owner);
    if (aux->f[0] > 0.0) sh_kit_inspire_stat(b, tslot, owner->slot, SH_INSPIRE_ATK, os->atk * aux->f[0], 1.25);
    if (aux->f[1] > 0.0) sh_kit_inspire_stat(b, tslot, owner->slot, SH_INSPIRE_DEF, os->def * aux->f[1], 1.25);
    if (aux->f[2] > 0.0) sh_kit_inspire_stat(b, tslot, owner->slot, SH_INSPIRE_HP, os->max_hp * aux->f[2], 1.25);
}

static void radian_sync_summon_buffs(ShKitRuntime *rt, ShBattle *b, ShUnit *owner, int32_t tslot, const OcUnitAux *aux) {
    if (!oc_valid_slot(b, tslot) || !sh_kit_unit_up(&b->units[tslot])) return;
    bool on = sh_kit_skill_active(rt, owner->slot);
    int32_t sel = aux->i[0];
    ShKitBuffSpec sp = {0};
    if (sel == 1) {
        sp.def_pct = aux->f[3];
        sh_kit_hold_buff(b, tslot, owner->slot, "radian:s1:tower", on, &sp);
    } else {
        sp.atk_pct = aux->f[3];
        sh_kit_hold_buff(b, tslot, owner->slot, sel == 2 ? "radian:s2:tower" : "radian:s3:tower", on, &sp);
    }
}

static void radian_give_s1_barrier(ShBattle *b, ShUnit *owner, int32_t dst_slot, double ratio, double left) {
    if (!(ratio > 0.0) || !(left > 0.0) || !oc_valid_slot(b, dst_slot) || !sh_kit_unit_up(&b->units[dst_slot])) return;
    double sh = sh_unit_stats_fast(b, &b->units[dst_slot])->max_hp * ratio;
    uint8_t mask = (uint8_t)((1u << SH_DMG_PHYS) | (1u << SH_DMG_ARTS) | (1u << SH_DMG_TRUE));
    sh_kit_add_shield(b, dst_slot, owner->slot, "radian:s1:barrier", sh, left, mask);
}

static void radian_deploy_summon(ShKitRuntime *rt, ShBattle *b, ShUnit *owner, OcUnitAux *aux) {
    if (!rt || !b || !owner || !aux || aux->i[2] <= 0) return;
    if (!oc_is_synthetic_arena(rt, owner->slot)) return;
    int32_t standing = sh_kit_count_tokens(rt, owner->slot, SH_TOK_NONE);
    if (standing >= 3) return;
    int32_t sel = aux->i[0];
    bool ranged = (sel == 3);
    int32_t tr = owner->tile_r, tc = owner->tile_c;
    if (!sh_kit_free_tile_around(b, owner, ranged, !ranged, &tr, &tc)) return;
    ShTokenSpec ts;
    sh_token_spec_init(&ts, ranged ? SH_TOK_TURRET_SUMMON : SH_TOK_SUMMON_MELEE);
    ts.ground = !ranged;
    ts.deploy_limit = 3;
    ts.leaves_with_owner = true;
    ts.copy_owner_stats = true;
    ts.owner_hp_scale = (sel == 1) ? 1.8 : 1.1;
    ts.owner_atk_scale = 0.85;
    ts.owner_def_scale = (sel == 1) ? 1.6 : 1.0;
    ts.base.block_cnt = (sel == 1) ? 3.0 : (sel == 2 ? 2.0 : 1.0);
    ts.base.bat = (sel == 2) ? 1.5 : 1.3;
    if (sel == 2) {
        ts.profile.no_attack = true;
    } else if (sel == 3) {
        ts.profile.dmg_type = SH_DMG_ARTS;
        ts.profile.ranged = true;
        ts.profile.can_hit_fly = true;
        memcpy(ts.rel_range_rc, OC_GRID_3_1, sizeof(OC_GRID_3_1));
        ts.rel_range_count = 10;
    }
    const char *tid = (sel == 1) ? "token_10051_radian_tower1"
                    : (sel == 2 ? "token_10052_radian_tower2" : "token_10053_radian_tower3");
    int32_t tslot = sh_kit_spawn_token(rt, owner->slot, tid, tr, tc, (ShDir)owner->dir, &ts);
    if (tslot >= 0) {
        aux->i[2]--;
        ShKitBuffSpec nh = {0};
        nh.flags = SH_FLAG_NO_HEAL;
        nh.persist = true;
        sh_kit_add_buff(b, tslot, owner->slot, "radian:tower:noheal", &nh);
        radian_sync_summon_buffs(rt, b, owner, tslot, aux);
        radian_inspire_summon(b, owner, tslot, aux);
        ShSkillRuntime *sk = sh_kit_skill_rt(rt, owner->slot);
        if (sel == 1 && sk && sk->active) {
            radian_give_s1_barrier(b, owner, tslot, aux->f[4], sk->time_left);
        }
        sh_kit_link_unit(sh_kit_state(rt, owner->slot), tslot);
    }
}

static void radian_fire_t2_volley(ShBattle *b, ShUnit *t, bool s2_on, OcUnitAux *aux) {
    static const double k_offs[3][2] = {{0.0, 0.0}, {-0.2, 0.2}, {0.2, -0.2}};
    int32_t dr = 0, dc = 0;
    sh_dir_vec((ShDir)t->dir, &dr, &dc);
    double life = s2_on ? 0.8 : 0.6;
    double atk = sh_unit_stats_fast(b, t)->atk;
    int32_t count = s2_on ? 3 : 1;
    for (int32_t k = 0; k < count; k++) {
        for (int32_t i = 0; i < OC_BULLET_CAP; i++) {
            if (!aux->bullets[i].active) {
                aux->bullets[i].active = true;
                aux->bullets[i].x = t->x + k_offs[k][0];
                aux->bullets[i].y = t->y + k_offs[k][1];
                aux->bullets[i].vx = (double)dc * 5.0;
                aux->bullets[i].vy = (double)dr * 5.0;
                aux->bullets[i].life = life;
                aux->bullets[i].atk = atk;
                break;
            }
        }
    }
}

static void radian_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot) || !oc_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY || !e->alive) return;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt || aux->i[0] != 3 || !sh_kit_skill_active(rt, slot)) return;
    bool mine = (hc->source_slot == slot) ||
                (oc_valid_slot(b, hc->source_slot) && b->units[hc->source_slot].kind == SH_KIND_TOKEN &&
                 b->units[hc->source_slot].owner_slot == slot);
    if (!mine) return;
    if (aux->f[5] > 0.0) sh_kit_apply_status(b, hc->target_slot, hc->source_slot, SH_STATUS_SLUGGISH, aux->f[5], 0.0);
    if (aux->f[6] > 0.0 && aux->f[7] > 0.0) {
        sh_kit_apply_status(b, hc->target_slot, hc->source_slot, SH_STATUS_ARTS_FRAGILE, aux->f[7], aux->f[6]);
    }
}

static void radian_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt || !sh_kit_unit_up(u)) return;
    double dt = hc->dt > 0.0 ? hc->dt : SH_TICK;

    /* Auto-deploy from summon deck up to max 3 */
    aux->f[8] += dt;
    if (aux->f[8] + 1e-9 >= 0.25) {
        aux->f[8] = 0.0;
        radian_deploy_summon(rt, b, u, aux);
    }

    /* T2 Inspire every 1s */
    aux->f[9] += dt;
    if (aux->f[9] + 1e-9 >= 1.0) {
        aux->f[9] -= 1.0;
        ShOpKitState *st = sh_kit_state(rt, slot);
        if (st) {
            sh_kit_prune_linked(b, st);
            for (int32_t i = 0; i < st->linked_count; i++) {
                radian_inspire_summon(b, u, st->linked_units[i], aux);
            }
        }
    }

    /* S2 Tower2 straight-ahead bullets */
    if (aux->i[0] == 2) {
        bool s2_on = sh_kit_skill_active(rt, slot);
        ShOpKitState *st = sh_kit_state(rt, slot);
        if (st) {
            aux->f[10] -= dt;
            if (aux->f[10] <= 1e-9) {
                aux->f[10] = 1.5;
                for (int32_t i = 0; i < st->linked_count; i++) {
                    int32_t ts = st->linked_units[i];
                    if (oc_valid_slot(b, ts) && oc_can_act(b, &b->units[ts])) {
                        radian_fire_t2_volley(b, &b->units[ts], s2_on, aux);
                    }
                }
            }
        }
        for (int32_t i = 0; i < OC_BULLET_CAP; i++) {
            OcBullet *bl = &aux->bullets[i];
            if (!bl->active) continue;
            double step = fmin(dt, bl->life);
            bl->x += bl->vx * step;
            bl->y += bl->vy * step;
            bl->life -= step;
            int32_t foes[SH_MAX_ENEMIES];
            int32_t fn = sh_kit_enemies_in_radius(b, slot, bl->x, bl->y, 0.5, false, true, false, foes, SH_MAX_ENEMIES);
            if (fn > 0) {
                ShKitDmgOpts opts;
                sh_kit_dmg_opts_default(&opts, SH_DMG_PHYS, 0.0);
                opts.flat_amount = bl->atk;
                opts.is_attack = true;
                sh_kit_deal_damage(b, slot, foes[0], &opts);
                bl->active = false;
            } else if (bl->life <= 1e-9) {
                bl->active = false;
            }
        }
    }

    /* S3 Tower3 relay link & S3 on-hit debuff for native attacks */
    if (aux->i[0] == 3 && sh_kit_skill_active(rt, slot) && u->stat_attacks > aux->last_attacks) {
        aux->last_attacks = u->stat_attacks;
        int32_t tgt = oc_primary_enemy(b, u, true, false);
        if (tgt >= 0) {
            if (aux->f[5] > 0.0) sh_kit_apply_status(b, tgt, slot, SH_STATUS_SLUGGISH, aux->f[5], 0.0);
            if (aux->f[6] > 0.0 && aux->f[7] > 0.0) {
                sh_kit_apply_status(b, tgt, slot, SH_STATUS_ARTS_FRAGILE, aux->f[7], aux->f[6]);
            }
        }
    }
}

static void radian_skill_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!rt || !aux) return;
    int32_t add = (int32_t)floor(sh_kit_bb(u, "cnt", 1.0));
    aux->i[2] += add;
    if (aux->i[2] > 5) aux->i[2] = 5;
    ShOpKitState *st = sh_kit_state(rt, u->slot);
    if (aux->i[0] == 1 && sk) {
        radian_give_s1_barrier(b, u, u->slot, aux->f[4], sk->time_left);
    }
    if (st) {
        sh_kit_prune_linked(b, st);
        for (int32_t i = 0; i < st->linked_count; i++) {
            radian_sync_summon_buffs(rt, b, u, st->linked_units[i], aux);
            radian_inspire_summon(b, u, st->linked_units[i], aux);
            if (aux->i[0] == 1 && sk) {
                radian_give_s1_barrier(b, u, st->linked_units[i], aux->f[4], sk->time_left);
            }
        }
    }
}

static void radian_skill_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!rt || !aux) return;
    if (aux->i[0] == 1) sh_kit_remove_buff_tag(b, u->slot, "radian:s1:barrier");
    ShOpKitState *st = sh_kit_state(rt, u->slot);
    if (st) {
        for (int32_t i = 0; i < st->linked_count; i++) {
            int32_t ts = st->linked_units[i];
            if (oc_valid_slot(b, ts)) {
                radian_sync_summon_buffs(rt, b, u, ts, aux);
                if (aux->i[0] == 1) sh_kit_remove_buff_tag(b, ts, "radian:s1:barrier");
            }
        }
    }
}

static bool kit_char_4195_radian(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = oc_sel_skill(ctx, "skchr_radian_1", "skchr_radian_2", "skchr_radian_3", 3);
    OcUnitAux *aux = oc_aux_get(b, u, true);
    if (!aux) return false;
    aux->i[0] = sel;
    aux->i[2] = (int32_t)floor(sh_kit_talent_bb(u, 0, "cnt", 5.0));
    aux->last_attacks = u->stat_attacks;

    aux->f[0] = sh_kit_talent_bb(u, 1, "atk", 0.15);
    aux->f[1] = sh_kit_talent_bb(u, 1, "def", 0.15);
    aux->f[2] = sh_kit_talent_bb(u, 1, "max_hp", 0.15);
    aux->f[3] = (sel == 1) ? sh_kit_bb(u, "def", 0.70) : sh_kit_bb(u, "atk", 0.80);
    aux->f[4] = sh_kit_bb(u, "hp_ratio", 0.45);
    aux->f[5] = sh_kit_bb(u, "sluggish", 1.5);
    aux->f[6] = sh_kit_bb(u, "damage_scale", 1.25) - 1.0;
    aux->f[7] = sh_kit_bb(u, "weak[magic][limit]", 2.0);
    aux->f[8] = 0.25;

    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) { p->dmg_type = SH_DMG_ARTS; p->can_hit_fly = true; }

    oc_hook(ctx, SH_HOOK_HIT, radian_on_hit, (void *)(intptr_t)u->slot, 100, false);
    oc_hook(ctx, SH_HOOK_TICK, radian_on_tick, (void *)(intptr_t)u->slot, 0, false);

    ShKitBuffSpec sb = {0};
    if (sel == 1) sb.def_pct = aux->f[3];
    else sb.atk_pct = aux->f[3];
    sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
        oc_sp_cost(u, sel == 3 ? 40.0 : 30.0), oc_init_sp(u, 20.0),
        oc_dur(u, sel == 3 ? 30.0 : 25.0), &sb,
        radian_skill_start, radian_skill_end, NULL, NULL);
    return true;
}

/* =========================================================================
 * 7/26. Ray (char_4117_ray) — op-ray.js
 * Hunter Sniper (8-bullet magazine, x1.20 / HUN-Y x1.33 bullet attacks).
 * HUN-X: +1 extra bullet on empty reload, T1 +20% vs sandbeast, 20s respawn.
 * HUN-Y: trait x1.33, T2 +10% x4 stacks.
 * T1: Sandbeast (token_10034_ray_sndbst, 25s scouting 3x3, +15%/20% phys dmg).
 * T2: Attacking same target stacks +9% (10%) ATK up to 3 (4) stacks.
 * S1: 2 charges, free special bullet (no magazine spent) + directional push +
 *     kill adds +1 bullet to next reload.
 * S2: Toggle +ATK, range 4-10, faster sandbeast respawn, recovers bullets
 *     that hit inside sandbeast area when sandbeast leaves.
 * S3: Duration 16s, stops attacking to reload full at shortened interval (0.4s),
 *     range 3-8, attacks scale + bind 2s; kill during S3 grants SP on end.
 * ========================================================================= */

static void ray_spawn_sandbeast(ShKitRuntime *rt, ShBattle *b, ShUnit *u, OcUnitAux *aux) {
    if (!oc_is_synthetic_arena(rt, u->slot)) return;
    int32_t tr = u->tile_r, tc = u->tile_c;
    int32_t dr = 0, dc = 0;
    sh_dir_vec((ShDir)u->dir, &dr, &dc);
    const ShGrid *g = sh_battle_grid_ro(b);
    if (g && sh_grid_in_rect(g, u->tile_r + dr * 2, u->tile_c + dc * 2) &&
        oc_unit_at(b, u->tile_r + dr * 2, u->tile_c + dc * 2) < 0) {
        tr = u->tile_r + dr * 2;
        tc = u->tile_c + dc * 2;
    } else if (!sh_kit_free_tile_around(b, u, false, false, &tr, &tc)) {
        return;
    }
    ShTokenSpec ts;
    sh_token_spec_init(&ts, SH_TOK_INERT_MARKER);
    ts.untargetable = true;
    ts.countdown = true;
    ts.leaves_with_owner = true;
    ts.life_sec = 25.0;
    ts.deploy_limit = 1;
    ts.base.max_hp = 1000.0;
    ts.profile.no_attack = true;
    int32_t bslot = sh_kit_spawn_token(rt, u->slot, "token_10034_ray_sndbst", tr, tc, (ShDir)u->dir, &ts);
    if (bslot >= 0) {
        aux->i[4] = bslot;
        aux->i[5] = b->units[bslot].id;
        aux->i[6] = 0; /* bullets counted for S2 */
        aux->f[10] = b->time + 25.0;
    }
}

static bool ray_in_sandbeast_area(const ShBattle *b, const OcUnitAux *aux, const ShUnit *e) {
    if (!b || !aux || !e || aux->i[4] < 0 || !oc_valid_slot(b, aux->i[4])) return false;
    const ShUnit *sb = &b->units[aux->i[4]];
    if (sb->id != aux->i[5] || !sh_kit_unit_up(sb)) return false;
    int32_t er = sh_js_round_i32(e->y), ec = sh_js_round_i32(e->x);
    return abs(er - sb->tile_r) <= 1 && abs(ec - sb->tile_c) <= 1;
}

static void ray_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !oc_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY) return;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    if (hc->dmg_type == SH_DMG_PHYS && aux->f[1] > 0.0 && ray_in_sandbeast_area(b, aux, e)) {
        hc->mul *= (1.0 + aux->f[1]);
    }
}

static void ray_on_kill(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (aux && rt && aux->i[0] == 3 && sh_kit_skill_active(rt, slot)) {
        aux->bits |= 4u; /* killed during S3 */
    }
}

static void ray_update_trance(ShBattle *b, ShUnit *u, OcUnitAux *aux, int32_t tgt) {
    if (!b || !u || !aux || !oc_valid_slot(b, tgt)) return;
    int32_t tid = b->units[tgt].id;
    if (aux->i[8] != tid) {
        aux->i[8] = tid;
        aux->i[9] = 0;
    }
    if (aux->i[9] < aux->i[10]) aux->i[9]++;
    ShKitBuffSpec tr = {0};
    tr.atk_pct = aux->f[2] * (double)aux->i[9];
    sh_kit_add_buff(b, u->slot, u->slot, "talent:ray:trance", &tr);
}

static void ray_on_before_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux || !sh_kit_unit_up(u)) return;
    if (oc_valid_slot(b, hc->target_slot) && b->units[hc->target_slot].side == SH_SIDE_ENEMY) {
        ray_update_trance(b, u, aux, hc->target_slot);
    }
}

static void ray_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt || !sh_kit_unit_up(u)) return;
    double dt = hc->dt > 0.0 ? hc->dt : SH_TICK;

    if (aux->last_deploy_seq != u->deploy_seq) {
        aux->last_deploy_seq = u->deploy_seq;
        aux->i[1] = 8;
        aux->i[2] = 0;
        aux->i[8] = -1;
        aux->i[9] = 0;
        aux->bits &= ~3u;
        aux->f[12] = 0.0;
    }

    /* Sandbeast lifecycle */
    if (aux->i[4] < 0 && b->time + 1e-9 >= aux->f[11]) {
        ray_spawn_sandbeast(rt, b, u, aux);
    } else if (aux->i[4] >= 0) {
        int32_t bs = aux->i[4];
        bool alive = oc_valid_slot(b, bs) && b->units[bs].id == aux->i[5] && sh_kit_unit_up(&b->units[bs]);
        if (!alive || b->time + 1e-9 >= aux->f[10]) {
            if (alive) sh_token_retreat(&rt->tokens, b, bs, true);
            /* S2 passive bullet recovery */
            if (aux->i[0] == 2 && aux->i[6] > 0) {
                int32_t back = aux->i[6] > 8 ? 8 : aux->i[6];
                int32_t extra = (aux->i[1] <= 0) ? aux->i[7] : 0;
                aux->i[1] += extra + back;
                if (aux->i[1] > 8) aux->i[1] = 8;
            }
            aux->i[4] = -1;
            aux->i[6] = 0;
            double mul = (aux->i[0] == 2 && sh_kit_skill_active(rt, slot))
                             ? fmax(0.0, 1.0 + sh_kit_bb(u, "respawn_time", -0.5)) : 1.0;
            aux->f[11] = b->time + aux->f[5] * mul;
        }
    }

    /* Native attack tracking: spend magazine, S3 bind, S2 bullet count */
    if (u->stat_attacks > aux->last_attacks) {
        int32_t da = u->stat_attacks - aux->last_attacks;
        aux->last_attacks = u->stat_attacks;
        int32_t tgt = oc_primary_enemy(b, u, true, false);
        for (int32_t k = 0; k < da; k++) {
            if (aux->i[1] > 0) aux->i[1]--;
            if (tgt >= 0) {
                if (aux->i[0] == 2 && ray_in_sandbeast_area(b, aux, &b->units[tgt])) {
                    aux->i[6]++;
                }
                if (aux->i[0] == 3 && sh_kit_skill_active(rt, slot) && b->units[tgt].alive) {
                    sh_kit_apply_status(b, tgt, slot, SH_STATUS_BIND,
                                        sh_kit_bb(u, "attack@unmove_duration", 2.0), 0.0);
                }
            }
        }
    }
    if (u->stat_kills > aux->last_kills) {
        aux->last_kills = u->stat_kills;
        if (aux->i[0] == 3 && sh_kit_skill_active(rt, slot)) aux->bits |= 4u;
    }

    /* Hunter magazine reload loop: reload is an attack action when atk_cd <= 0 */
    bool s3_on = (aux->i[0] == 3 && sh_kit_skill_active(rt, slot));
    if ((aux->bits & 2u) && aux->i[1] >= 8) aux->bits &= ~2u;
    bool need_fill = (aux->bits & 2u) != 0u;
    bool has_foe = (oc_primary_enemy(b, u, true, false) >= 0);
    if (aux->bits & 1u) {
        aux->f[12] -= dt;
        if (aux->f[12] <= 1e-9) {
            aux->bits &= ~1u;
            int32_t add = 1 + aux->i[2];
            aux->i[2] = 0;
            aux->i[1] += add;
            if (aux->i[1] > 8) aux->i[1] = 8;
            if (need_fill && aux->i[1] >= 8) {
                aux->bits &= ~2u;
                need_fill = false;
            }
        }
    }
    if (!(aux->bits & 1u) && u->atk_cd <= 1e-9 && oc_can_act(b, u)) {
        if ((need_fill && aux->i[1] < 8) || aux->i[1] <= 0 || (aux->i[1] < 8 && !has_foe)) {
            aux->bits |= 1u;
            if (aux->i[1] <= 0 && aux->i[7] > 0) aux->i[2] += aux->i[7]; /* HUN-X */
            double bat = oc_unit_bat(b, u, 1.6);
            double ri = bat + (s3_on ? sh_kit_bb(u, "reload_interval", -1.2) : 0.0);
            if (ri < 0.05) ri = 0.05;
            aux->f[12] = ri;
            u->atk_cd = ri;
        }
    }
    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) {
        p->no_attack = ((aux->bits & 1u) != 0u) || ((aux->bits & 2u) != 0u) || (aux->i[1] <= 0);
    }
}

static void ray_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    int32_t tgt = oc_primary_enemy(b, u, true, false);
    if (!aux || tgt < 0) return;
    ray_update_trance(b, u, aux, tgt);
    double scale = sh_kit_bb(u, "atk_scale", 2.0) * aux->f[0];
    ShKitDmgOpts opts;
    sh_kit_dmg_opts_default(&opts, SH_DMG_PHYS, scale);
    opts.is_attack = true;
    opts.is_skill = true;
    sh_kit_deal_damage(b, u->slot, tgt, &opts);
    if (!b->units[tgt].alive) {
        aux->i[2] += (int32_t)floor(sh_kit_bb(u, "cnt", 1.0));
    } else {
        int32_t force = (int32_t)lround(sh_kit_bb(u, "force", 1.0));
        sh_kit_push_from(b, u->slot, tgt, u->x, u->y, force, true, false);
    }
}

static void ray_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    oc_set_range(b, u, OC_GRID_4_10, (int32_t)(sizeof(OC_GRID_4_10) / (2 * sizeof(int32_t))));
}

static void ray_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    oc_restore_range(b, u);
}

static void ray_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    oc_set_range(b, u, OC_GRID_3_8, (int32_t)(sizeof(OC_GRID_3_8) / (2 * sizeof(int32_t))));
    oc_save_profile(b, u);
    ShAttackProfile *p = oc_profile_mut(b, u);
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (p && aux) {
        p->dmg_mul = sh_kit_bb(u, "attack@atk_scale", 2.20) * aux->f[0];
    }
    if (aux) {
        if (aux->i[1] < 8) aux->bits |= 2u; /* fill magazine to full */
        else aux->bits &= ~2u;
        aux->bits &= ~4u;
        if (aux->bits & 1u) {
            double ri = fmax(0.05, oc_unit_bat(b, u, 1.6) + sh_kit_bb(u, "reload_interval", -1.2));
            if (aux->f[12] > ri) aux->f[12] = ri;
        }
    }
}

static void ray_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)ud;
    oc_restore_profile(b, u);
    oc_restore_range(b, u);
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (aux && rt) {
        aux->bits &= ~2u;
        if ((aux->bits & 4u) && reason != SH_SK_END_DEATH && sh_kit_unit_up(u)) {
            sh_kit_grant_sp(rt, u->slot, sh_kit_bb(u, "sp", 12.0), SH_SP_REASON_INIT);
        }
        aux->bits &= ~4u;
    }
}

static bool kit_char_4117_ray(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = oc_sel_skill(ctx, "skchr_ray_1", "skchr_ray_2", "skchr_ray_3", 3);
    OcUnitAux *aux = oc_aux_get(b, u, true);
    if (!aux) return false;
    aux->i[0] = sel;
    aux->i[1] = 8; /* full magazine */
    aux->i[4] = -1;
    aux->i[8] = -1;
    aux->last_attacks = u->stat_attacks;
    aux->last_kills = u->stat_kills;
    aux->last_deploy_seq = -1;

    bool mod_x = oc_has_mod(ctx, "uniequip_002_ray", 1);
    bool mod_x3 = oc_has_mod(ctx, "uniequip_002_ray", 3);
    bool mod_y = oc_has_mod(ctx, "uniequip_003_ray", 1);
    bool mod_y3 = oc_has_mod(ctx, "uniequip_003_ray", 3);

    aux->f[0] = sh_kit_trait_bb(u, "atk_scale", mod_y ? 1.33 : 1.20);
    aux->f[1] = sh_kit_talent_bb(u, 0, "damage_scale", mod_x3 ? 0.20 : 0.15);
    aux->f[2] = sh_kit_talent_bb(u, 1, "atk", mod_y3 ? 0.10 : 0.09);
    aux->f[5] = mod_x3 ? 20.0 : 30.0; /* sandbeast respawn */
    aux->i[7] = (int32_t)floor(sh_kit_trait_bb(u, "extra_add", mod_x ? 1.0 : 0.0));
    aux->i[10] = (int32_t)floor(sh_kit_talent_bb(u, 1, "max_stack_cnt", mod_y3 ? 4.0 : 3.0));

    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) { p->dmg_mul = aux->f[0]; p->can_hit_fly = true; }

    oc_hook(ctx, SH_HOOK_BEFORE_ATTACK, ray_on_before_attack, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_HIT, ray_on_hit, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_KILL, ray_on_kill, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_TICK, ray_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        oc_setup_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 10.0), oc_init_sp(u, 5.0), 2, false,
            ray_s1_start, NULL, NULL, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.50);
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_ATTACK,
            oc_sp_cost(u, 16.0), oc_init_sp(u, 0.0), 0.0, &sb,
            ray_s2_start, ray_s2_end, NULL, NULL);
    } else {
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            oc_sp_cost(u, 32.0), oc_init_sp(u, 22.0), oc_dur(u, 16.0), NULL,
            ray_s3_start, ray_s3_end, NULL, NULL);
        oc_set_trigger_grid(sk, OC_GRID_3_8, (int32_t)(sizeof(OC_GRID_3_8) / (2 * sizeof(int32_t))));
    }
    return true;
}

/* =========================================================================
 * 8/26. Saga (char_362_saga) — op-saga.js
 * Pioneer Vanguard (block 2).
 * SOL-X: +8% ATK/DEF while blocking; stage 2+ x1.15 dmg vs HP < 50%.
 * SOL-Y: T2 7%/s for 20s.
 * T1: Non-lethal damage (leaves enemy at 1 HP) -> applies 重伤 (saga:dying:
 *     -80% move, unblockable, no_heal, dies after 10s; killer gains 2 SP).
 * T2: Once per deploy when HP < 40%, +70% phys dodge + 6%/s (7%/s) HP regen 17s (20s).
 * S1: Auto SP_FULL +12 DP.
 * S2: 2 charges, +4 DP, hits up to 6 ground enemies in x-6 cross, 0.7s later
 *     executes any still-dying victims credited to Saga.
 * S3: Duration 20s, gradual 20 DP, +0.5s BAT, +1 range, +ATK, hits all blocked,
 *     extra hit vs targets below 50% HP.
 * ========================================================================= */

typedef struct SagaExecTask {
    bool active;
    const ShBattle *battle;
    int32_t saga_slot;
    int32_t saga_id;
    int32_t enemy_slot;
    int32_t enemy_id;
} SagaExecTask;

#define SAGA_EXEC_CAP 256
static SagaExecTask g_saga_execs[SAGA_EXEC_CAP];

static void saga_apply_dying(ShBattle *b, int32_t saga_slot, int32_t eslot, double ms, double life, double sp_gift) {
    if (!b || !oc_valid_slot(b, eslot) || !b->units[eslot].alive || (b->units[eslot].is_boss && b->cfg.has_shared_boss)) return;
    if (sh_kit_has_buff(b, eslot, "saga:dying")) return;
    ShKitBuffSpec dy = {0};
    dy.move_mul = fmax(0.05, 1.0 + ms);
    dy.hp_regen = -1e9;
    dy.flags = SH_FLAG_UNBLOCKABLE | SH_FLAG_NO_HEAL | SH_FLAG_HEAL_FREE;
    dy.value = sp_gift;
    sh_kit_add_timed_buff(b, eslot, saga_slot, "saga:dying", life > 0.0 ? life : 10.0, &dy);
    oc_unblock_enemy(b, &b->units[eslot]);
}

static void saga_s2_exec_cb(ShBattle *b, uint32_t sched_id, int32_t fire_count, void *ud) {
    (void)sched_id; (void)fire_count;
    int32_t idx = (int32_t)(intptr_t)ud;
    if (idx < 0 || idx >= SAGA_EXEC_CAP || !g_saga_execs[idx].active) return;
    SagaExecTask t = g_saga_execs[idx];
    g_saga_execs[idx].active = false;
    if (!b || t.battle != b || !oc_valid_slot(b, t.enemy_slot)) return;
    ShUnit *e = &b->units[t.enemy_slot];
    if (e->id != t.enemy_id || !e->alive || !sh_kit_has_buff(b, t.enemy_slot, "saga:dying")) return;
    int32_t killer = (oc_valid_slot(b, t.saga_slot) && b->units[t.saga_slot].id == t.saga_id) ? t.saga_slot : -1;
    sh_battle_kill_unit(b, t.enemy_slot, killer);
    if (e->alive) sh_kit_remove_buff_tag(b, t.enemy_slot, "saga:dying");
}

static void saga_on_fatal(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !oc_valid_slot(b, hc->unit_slot)) return;
    if (b->units[hc->unit_slot].side == SH_SIDE_ENEMY && !(b->units[hc->unit_slot].is_boss && b->cfg.has_shared_boss) && !hc->prevented) {
        hc->prevented = true;
    }
}

static void saga_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !oc_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux || e->side != SH_SIDE_ENEMY) return;
    if (aux->f[7] > 0.0 && aux->f[8] > 1.0 && oc_hp_ratio(b, e) < aux->f[7]) {
        hc->mul *= aux->f[8];
    }
}

static void saga_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    /* T1: if Saga damaged enemy to <= 1 HP -> apply Dying */
    if (hc->source_slot == slot && hc->dmg_type != SH_DMG_ELEMENTAL && oc_valid_slot(b, hc->target_slot)) {
        ShUnit *e = &b->units[hc->target_slot];
        if (e->side == SH_SIDE_ENEMY && e->alive && !(e->is_boss && b->cfg.has_shared_boss) && e->hp <= 1.0 + 1e-9) {
            saga_apply_dying(b, slot, hc->target_slot, aux->f[0], aux->f[1], aux->f[2]);
        }
    }
    /* T2: once per deploy when HP < hp_ratio */
    if (hc->target_slot == slot && sh_kit_unit_up(u) && aux->i[1] != u->deploy_seq) {
        if (oc_hp_ratio(b, u) < aux->f[3]) {
            aux->i[1] = u->deploy_seq;
            ShKitBuffSpec qm = {0};
            qm.dodge_phys = aux->f[4];
            qm.hp_regen_ratio = aux->f[5];
            sh_kit_add_timed_buff(b, slot, slot, "talent:saga:qingming", aux->f[6], &qm);
        }
    }
}

static void saga_on_before_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->cancel || hc->source_slot != slot || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt) return;

    /* T1 skipEnemy(isDying): Saga never normal-attacks a dying enemy */
    if (oc_valid_slot(b, hc->target_slot) && sh_kit_has_buff(b, hc->target_slot, "saga:dying")) {
        int32_t alt = -1;
        if (u->blocking_count > 0 && u->ally_idx >= 0 && b->ally_ranges) {
            const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
            for (int32_t k = 0; k < u->blocking_count; k++) {
                int32_t es = ar->blocking[k];
                if (oc_valid_slot(b, es) && b->units[es].alive && !sh_kit_has_buff(b, es, "saga:dying") &&
                    sh_kit_can_target_enemy(b, u, &b->units[es], false, true, false)) {
                    alt = es; break;
                }
            }
        }
        if (alt < 0) {
            int32_t foes[SH_MAX_ENEMIES];
            int32_t fn = sh_kit_enemies_in_range(b, slot, NULL, 0, false, true, false, foes, SH_MAX_ENEMIES);
            sh_kit_sort_targets(b, slot, foes, fn, SH_SORT_NEAREST_GOAL);
            for (int32_t i = 0; i < fn; i++) {
                if (!sh_kit_has_buff(b, foes[i], "saga:dying")) { alt = foes[i]; break; }
            }
        }
        hc->cancel = true;
        if (alt >= 0) {
            bool s3_on = (aux->i[0] == 3 && sh_kit_skill_active(rt, slot));
            double hp3 = sh_kit_bb(u, "attack@hp_ratio", 0.50);
            aux->i[2] = 0;
            if (s3_on && oc_hp_ratio(b, &b->units[alt]) < hp3) aux->i[3 + aux->i[2]++] = alt;
            ShKitDmgOpts opts;
            sh_kit_dmg_opts_default(&opts, SH_DMG_PHYS, 1.0);
            opts.is_attack = true;
            opts.is_skill = s3_on;
            sh_kit_deal_damage(b, slot, alt, &opts);
            u->last_attack_at = b->time;
            u->stat_attacks++;
            double iv = sh_unit_stats_fast(b, u)->interval;
            if (iv > u->atk_cd) u->atk_cd = iv;
        }
        return;
    }

    if (aux->i[0] != 3 || !sh_kit_skill_active(rt, slot)) return;
    /* Snapshot blocked/primary targets below attack@hp_ratio before the hit lands */
    double hp3 = sh_kit_bb(u, "attack@hp_ratio", 0.50);
    aux->i[2] = 0; /* count of snapshot targets in i[3..8] */
    if (u->blocking_count > 0 && u->ally_idx >= 0 && b->ally_ranges) {
        const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
        for (int32_t k = 0; k < u->blocking_count && aux->i[2] < 6; k++) {
            int32_t es = ar->blocking[k];
            if (oc_valid_slot(b, es) && b->units[es].alive && oc_hp_ratio(b, &b->units[es]) < hp3 &&
                !sh_kit_has_buff(b, es, "saga:dying")) {
                aux->i[3 + aux->i[2]++] = es;
            }
        }
    } else if (oc_valid_slot(b, hc->target_slot)) {
        ShUnit *e = &b->units[hc->target_slot];
        if (e->side == SH_SIDE_ENEMY && e->alive && oc_hp_ratio(b, e) < hp3 &&
            !sh_kit_has_buff(b, hc->target_slot, "saga:dying")) {
            aux->i[3 + aux->i[2]++] = hc->target_slot;
        }
    }
}

static void saga_on_kill(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, hc->target_slot) || !oc_valid_slot(b, hc->source_slot)) return;
    ShBuff *dy = oc_find_buff_mut(b, &b->units[hc->target_slot], "saga:dying");
    if (dy && dy->source_uid == slot && b->units[hc->source_slot].side == SH_SIDE_ALLY) {
        ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
        if (rt && dy->value > 0.0) sh_kit_grant_sp(rt, hc->source_slot, dy->value, SH_SP_REASON_GRANT);
    }
}

static void saga_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt) return;

    /* Check dying enemies whose 10s timer expired (not while hidden) */
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t es = b->enemy_slots[i];
        if (!oc_valid_slot(b, es) || !b->units[es].alive || b->units[es].hidden) continue;
        ShBuff *dy = oc_find_buff_mut(b, &b->units[es], "saga:dying");
        if (dy && dy->source_uid == slot && dy->time_left <= SH_TICK + 1e-9) {
            sh_battle_kill_unit(b, es, -1);
        }
    }

    if (!sh_kit_unit_up(u)) return;

    /* T2 check for native damage */
    if (aux->i[1] != u->deploy_seq && oc_hp_ratio(b, u) < aux->f[3]) {
        aux->i[1] = u->deploy_seq;
        ShKitBuffSpec qm = {0};
        qm.dodge_phys = aux->f[4];
        qm.hp_regen_ratio = aux->f[5];
        sh_kit_add_timed_buff(b, slot, slot, "talent:saga:qingming", aux->f[6], &qm);
    }

    /* SOL-X blocking ATK/DEF */
    if (aux->f[9] > 0.0 || aux->f[10] > 0.0) {
        ShKitBuffSpec sp = {0};
        sp.atk_pct = aux->f[9];
        sp.def_pct = aux->f[10];
        sh_kit_hold_buff(b, slot, slot, "trait:saga:block", u->blocking_count > 0, &sp);
    }

    /* S3 extra hit on all snapshotted targets that were < 50% HP before the attack */
    if (aux->i[0] == 3 && sh_kit_skill_active(rt, slot) && u->stat_attacks > aux->last_attacks) {
        aux->last_attacks = u->stat_attacks;
        int32_t cnt = aux->i[2];
        aux->i[2] = 0;
        if (cnt > 0) {
            ShKitDmgOpts opts;
            sh_kit_dmg_opts_default(&opts, SH_DMG_PHYS, 1.0);
            opts.is_attack = true;
            opts.is_skill = true;
            for (int32_t k = 0; k < cnt; k++) {
                int32_t es = aux->i[3 + k];
                if (oc_valid_slot(b, es) && b->units[es].alive &&
                    sh_kit_can_target_enemy(b, u, &b->units[es], false, true, false) &&
                    !sh_kit_has_buff(b, es, "saga:dying")) {
                    sh_kit_deal_damage(b, slot, es, &opts);
                }
            }
        }
    }
}

static void saga_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sh_kit_add_dp(b, u->slot, sh_kit_bb(u, "cost", 12.0));
}

static void saga_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sh_kit_add_dp(b, u->slot, sh_kit_bb(u, "cost", 4.0));
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, OC_GRID_X6, 9, false, true, false, foes, SH_MAX_ENEMIES);
    sh_kit_sort_targets(b, u->slot, foes, fn, SH_SORT_NEAREST_GOAL);
    int32_t take = fn < 6 ? fn : 6;
    ShKitDmgOpts opts;
    sh_kit_dmg_opts_default(&opts, SH_DMG_PHYS, sh_kit_bb(u, "atk_scale", 2.90));
    opts.is_skill = true;
    for (int32_t i = 0; i < take; i++) {
        sh_kit_deal_damage(b, u->slot, foes[i], &opts);
        if (b->units[foes[i]].alive && b->hooks) {
            int32_t free_k = -1;
            for (int32_t k = 0; k < SAGA_EXEC_CAP; k++) {
                if (!g_saga_execs[k].active || g_saga_execs[k].battle != b) { free_k = k; break; }
            }
            if (free_k >= 0) {
                g_saga_execs[free_k].active = true;
                g_saga_execs[free_k].battle = b;
                g_saga_execs[free_k].saga_slot = u->slot;
                g_saga_execs[free_k].saga_id = u->id;
                g_saga_execs[free_k].enemy_slot = foes[i];
                g_saga_execs[free_k].enemy_id = b->units[foes[i]].id;
                sh_sched_after(b->hooks, b->time, 0.7, saga_s2_exec_cb,
                               (void *)(intptr_t)free_k, u->slot, false);
            }
        }
    }
}

static void saga_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (aux) { aux->last_attacks = u->stat_attacks; aux->i[2] = 0; }
    oc_save_profile(b, u);
    oc_sync_hit_all_blocked(b, u);
    if (rt) {
        double iv = sh_kit_bb(u, "interval", 1.0);
        double total = sh_kit_bb(u, "value", 20.0);
        double per = sh_kit_bb(u, "cost", 1.0);
        int32_t pkts = (per > 0.0) ? (int32_t)lround(total / per) : 20;
        sh_kit_begin_dp_gen(rt, u->slot, iv, pkts, per);
    }
}

static void saga_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    oc_sync_hit_all_blocked(b, u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) sh_kit_tick_dp_gen(rt, b, u->slot, dt);
}

static void saga_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)ud;
    oc_restore_profile(b, u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) sh_kit_end_dp_gen(rt, b, u->slot, reason);
}

static bool kit_char_362_saga(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = oc_sel_skill(ctx, "skcom_charge_cost[3]", "skchr_saga_2", "skchr_saga_3", 2);
    OcUnitAux *aux = oc_aux_get(b, u, true);
    if (!aux) return false;
    aux->i[0] = sel;
    aux->i[1] = -1;
    aux->last_attacks = u->stat_attacks;

    /* uniequip_003_saga = SOL-X (blocking ATK/DEF, stage 2+ <50% HP dmg_scale);
     * uniequip_002_saga = SOL-Y (stage 2+ T2 7%/s 20s) */
    bool mod_y2 = oc_has_mod(ctx, "uniequip_002_saga", 2);
    bool mod_x  = oc_has_mod(ctx, "uniequip_003_saga", 1);
    bool mod_x2 = oc_has_mod(ctx, "uniequip_003_saga", 2);

    aux->f[0] = sh_kit_talent_bb(u, 0, "move_speed", -0.80);
    aux->f[1] = sh_kit_talent_bb(u, 0, "interval", 10.0);
    aux->f[2] = sh_kit_talent_bb(u, 0, "sp", 2.0);
    aux->f[3] = sh_kit_talent_bb(u, 1, "hp_ratio", 0.40);
    aux->f[4] = sh_kit_talent_bb(u, 1, "prob", 0.70);
    aux->f[5] = sh_kit_talent_bb(u, 1, "hp_recovery_per_sec_by_max_hp_ratio", mod_y2 ? 0.07 : 0.06);
    aux->f[6] = sh_kit_talent_bb(u, 1, "duration", mod_y2 ? 20.0 : 17.0);
    aux->f[7] = opc_hidden_bb(ctx->rt, u, "hp_ratio", mod_x2 ? 0.50 : 0.0);
    aux->f[8] = opc_hidden_bb(ctx->rt, u, "damage_scale", mod_x2 ? 1.15 : 1.0);
    aux->f[9] = sh_kit_trait_bb(u, "atk", mod_x ? 0.08 : 0.0);
    aux->f[10] = sh_kit_trait_bb(u, "def", mod_x ? 0.08 : 0.0);

    oc_hook(ctx, SH_HOOK_FATAL, saga_on_fatal, (void *)(intptr_t)u->slot, 100, false);
    oc_hook(ctx, SH_HOOK_HIT, saga_on_hit, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_DAMAGED, saga_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_KILL, saga_on_kill, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_TICK, saga_on_tick, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_BEFORE_ATTACK, saga_on_before_attack, (void *)(intptr_t)u->slot, -100, false);

    if (sel == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            oc_sp_cost(u, 35.0), oc_init_sp(u, 20.0), false, saga_s1_start, NULL, NULL);
    } else if (sel == 2) {
        int32_t ch = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "cnt", 2.0)));
        ShSkillRuntime *sk = oc_setup_charges(ctx->rt, u->slot, SH_TRIG_SKILL_RANGE, SH_SP_TIME,
            oc_sp_cost(u, 13.0), oc_init_sp(u, 5.0), ch, false,
            saga_s2_start, NULL, NULL, NULL);
        oc_set_trigger_grid(sk, OC_GRID_X6, 9);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.10);
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", 0.5), oc_unit_bat(b, u, 1.05), false);
        sb.range_extend = sh_kit_bb(u, "ability_range_forward_extend", 1.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            oc_sp_cost(u, 40.0), oc_init_sp(u, 25.0), oc_dur(u, 20.0), &sb,
            saga_s3_start, saga_s3_end, saga_s3_tick, NULL);
    }
    return true;
}

/* =========================================================================
 * 9/26. Shining (char_147_shining) — op-shining.js
 * Medic.
 * PHY-Y: x1.15 heal on ground allies; T1 +105 DEF, +40 extra on ground.
 * PHY-X: x1.15 heal on <=50% HP allies; T2 +18 ASPD, +25% ATK (S2) / +0.6 SP/s (S3).
 * T1: Allies in range +65 flat DEF.
 * T2: +13 ASPD.
 * S1: Duration 20s, +ATK, +ASPD.
 * S2: 2 charges, next heal grants barrier (atk_scale * ATK) + DEF% for duration.
 * S3: Duration 60s, +ATK, range aura DEF +def%.
 * ========================================================================= */

static bool shining_t1_mods(const ShBattle *b, const ShUnit *src, const ShUnit *target,
                            ShKitBuffSpec *out_spec, void *ud) {
    (void)b; (void)ud;
    if (!src || !target || !out_spec) return false;
    OcUnitAux *aux = oc_aux_get(b, src, false);
    if (!aux) return false;
    double d = aux->f[0] + (target->ground ? aux->f[1] : 0.0);
    if (!(d > 0.0)) return false;
    memset(out_spec, 0, sizeof(*out_spec));
    out_spec->def_flat = d;
    out_spec->value = d;
    return true;
}

static void shining_on_heal(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !oc_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *a = &b->units[hc->target_slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    if (aux->i[1] == 1 && oc_hp_ratio(b, a) <= aux->f[3] + 1e-9) {
        hc->amount *= aux->f[2];
    } else if (aux->i[1] == 2 && a->ground) {
        hc->amount *= aux->f[2];
    }
}

static void shining_s2_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t healed_slots[4];
    int32_t hc = 0;
    double atk = sh_unit_stats_fast(b, u)->atk;
    sh_kit_heal_lowest(b, u->slot, 0.0, true, 1, atk, false, 0.0, false, 1.0, healed_slots, &hc);
    int32_t tgt = (hc > 0) ? healed_slots[0] : u->slot;
    if (oc_valid_slot(b, tgt) && sh_kit_unit_up(&b->units[tgt])) {
        double dur = sh_kit_bb(u, "duration", 3.0);
        double sh = atk * sh_kit_bb(u, "atk_scale", 0.50);
        double def_pct = sh_kit_bb(u, "def", 0.30);
        sh_kit_add_shield(b, tgt, u->slot, "shining:barrier", sh, dur, 0u);
        ShKitBuffSpec db = {0};
        db.def_pct = def_pct;
        db.refresh = SH_REFRESH_EXTEND;
        sh_kit_add_timed_buff(b, tgt, u->slot, "shining:barrierDef", dur, &db);
    }
}

static bool kit_char_147_shining(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = oc_sel_skill(ctx, "skchr_shining_1", "skchr_shining_2", "skchr_shining_3", 3);
    OcUnitAux *aux = oc_aux_get(b, u, true);
    if (!aux) return false;
    aux->i[0] = sel;

    bool mod_y = oc_has_mod(ctx, "uniequip_002_shining", 1);
    bool mod_y2 = oc_has_mod(ctx, "uniequip_002_shining", 2);
    bool mod_x = oc_has_mod(ctx, "uniequip_003_shining", 1);
    bool mod_x2 = oc_has_mod(ctx, "uniequip_003_shining", 2);

    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) { p->is_heal = true; p->dmg_type = SH_DMG_HEAL; }

    aux->f[0] = sh_kit_talent_bb(u, 0, "def", mod_y2 ? 105.0 : 65.0);
    aux->f[1] = sh_kit_talent_bb(u, 0, "def_lowland", mod_y2 ? 40.0 : 0.0);
    aux->i[1] = mod_x ? 1 : (mod_y ? 2 : 0);
    aux->f[2] = sh_kit_trait_bb(u, "heal_scale", (mod_x || mod_y) ? 1.15 : 1.0);
    aux->f[3] = sh_kit_trait_bb(u, "hp_ratio", 0.50);

    /* T1 range DEF aura */
    ShKitAuraCfg a1 = {0};
    a1.key = "talent:shining:def";
    a1.target_side = SH_SIDE_ALLY;
    a1.area = SH_AURA_AREA_RANGE;
    a1.include_self = true;
    a1.strongest_only = true;
    a1.interval = 0.2;
    a1.buff_duration = 0.3;
    a1.mods_fn = shining_t1_mods;
    sh_kit_register_aura(ctx->rt, u->slot, &a1);

    /* T2 passive stats */
    ShKitBuffSpec t2 = {0};
    t2.aspd = sh_kit_talent_bb(u, 1, "attack_speed", mod_x2 ? 18.0 : 13.0);
    if (sel == 2) t2.atk_pct = opc_hidden_bb(ctx->rt, u, "atk", mod_x2 ? 0.25 : 0.0);
    if (sel == 3) t2.sp_recovery_flat = opc_hidden_bb(ctx->rt, u, "sp_recovery_per_sec", mod_x2 ? 0.6 : 0.0);
    t2.persist = true;
    sh_kit_add_buff(b, u->slot, u->slot, "talent:shining:codex", &t2);

    if (aux->i[1] != 0) {
        oc_hook(ctx, SH_HOOK_HEAL, shining_on_heal, (void *)(intptr_t)u->slot, 0, false);
    }

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.90);
        sb.aspd = sh_kit_bb(u, "attack_speed", 25.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
            oc_sp_cost(u, 40.0), oc_init_sp(u, 15.0), oc_dur(u, 20.0), &sb,
            NULL, NULL, NULL, NULL);
    } else if (sel == 2) {
        int32_t ch = oc_is_synthetic_arena(ctx->rt, u->slot) ? 2 : (ctx->golden ? 2 : 1);
        oc_setup_charges(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
            oc_sp_cost(u, 5.0), oc_init_sp(u, 0.0), ch, true,
            NULL, NULL, shining_s2_atk, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.50);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
            oc_sp_cost(u, 120.0), oc_init_sp(u, 105.0), oc_dur(u, 60.0), &sb,
            NULL, NULL, NULL, NULL);
        ShKitAuraCfg a3 = {0};
        a3.key = "skill:shining:def";
        a3.target_side = SH_SIDE_ALLY;
        a3.area = SH_AURA_AREA_RANGE;
        a3.include_self = true;
        a3.only_while_skill = true;
        a3.strongest_only = true;
        a3.interval = 0.2;
        a3.buff_duration = 0.3;
        a3.spec.def_pct = sh_kit_bb(u, "def", 1.00);
        a3.spec.value = a3.spec.def_pct;
        sh_kit_register_aura(ctx->rt, u->slot, &a3);
    }
    return true;
}

/* =========================================================================
 * 10/26. Shu (char_2025_shu) — op-shu.js
 * Guardian Defender (block 3, melee physical, skills heal).
 * GUA-X: x1.15 heal on <=50% HP; T1 85/s, 17% protect, sows own tile on deploy.
 * GUA-Y: dmg reduction trait + T2 bonus ATK when >= 2 season conditions hold.
 * T1: Heals sow x-5 tiles (permanent until Shu dies): allies on sown tiles get
 *     hp_regen (70/85) + protect (14%/17%), both x extra_extend_scale in S2.
 * T2: >= 3 distinct subprofs -> +max_hp%; >= 3 same -> +aspd; >= 4 Sui in squad
 *     -> squad +ATK% & periodic SP.
 * S1: 2 charges, heals lowest ally in x-4 at <= 50% HP for heal_scale * ATK.
 * S2: Duration, +ATK, +block, +1.3s BAT, range x-1, attacks heal 2 allies, T1 x1.5.
 * S3: Duration, range x-2, +ATK, attacks also heal most injured other ally (or
 *     heal self/ally when idle); ground enemies on sown tiles buff ops in range
 *     (+ATK/+ASPD) AND get Sowing Mark (teleport back to sown tile when >= 4
 *     Manhattan tiles away!).
 * ========================================================================= */

static void shu_sow_tile(ShBattle *b, OcUnitAux *aux, int32_t r, int32_t c) {
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g || !sh_grid_in_rect(g, r, c)) return;
    ShTile t = g->tiles[r * SH_COLS + c];
    if (t.build == SH_BUILD_NONE && t.pass != SH_PASS_ALL) return;
    int32_t k = r * SH_COLS + c;
    for (int32_t i = 0; i < aux->tile_count; i++) {
        if (aux->tile_keys[i] == k) return;
    }
    if (aux->tile_count < OC_TILE_CAP) aux->tile_keys[aux->tile_count++] = k;
}

static void shu_sow_x5(ShBattle *b, OcUnitAux *aux, int32_t r, int32_t c) {
    for (int32_t i = 0; i < 5; i++) {
        shu_sow_tile(b, aux, r + SH_KIT_GRID_X5[i * 2], c + SH_KIT_GRID_X5[i * 2 + 1]);
    }
}

static bool shu_is_sown(const OcUnitAux *aux, int32_t k) {
    for (int32_t i = 0; i < aux->tile_count; i++) {
        if (aux->tile_keys[i] == k) return true;
    }
    return false;
}

static void shu_refresh_farm(ShBattle *b, ShUnit *u, OcUnitAux *aux) {
    if (!b || !u || !aux || !sh_kit_unit_up(u) || aux->tile_count <= 0) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    double s2_scale = (aux->i[0] == 2 && rt && sh_kit_skill_active(rt, u->slot))
                          ? sh_kit_bb(u, "extra_extend_scale", 1.5) : 1.0;
    double hp_reg = aux->f[0] * s2_scale;
    double dr = aux->f[1] * s2_scale;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t as = b->ally_slots[i];
        if (!oc_valid_slot(b, as)) continue;
        ShUnit *a = &b->units[as];
        if (!sh_kit_unit_up(a) || a->kind == SH_KIND_DEVICE) continue;
        if (shu_is_sown(aux, a->tile_r * SH_COLS + a->tile_c)) {
            if (hp_reg > 0.0) {
                ShBuff *cur = oc_find_buff_mut(b, a, "talent:shu:farm");
                if (!cur || cur->source_uid == u->slot || cur->value <= hp_reg + 1e-9 || cur->time_left <= 0.05) {
                    ShKitBuffSpec fb = {0};
                    fb.hp_regen = hp_reg;
                    fb.value = hp_reg;
                    sh_kit_add_timed_buff(b, as, u->slot, "talent:shu:farm", 0.35, &fb);
                }
            }
            if (dr > 0.0) sh_kit_apply_protect(b, as, dr, 0.35, u->slot);
        }
    }
}

static void shu_on_heal(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !oc_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *a = &b->units[hc->target_slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux || !sh_kit_unit_up(u)) return;
    if (aux->f[6] > 1.0 && oc_hp_ratio(b, a) <= aux->f[7] + 1e-9) {
        hc->amount *= aux->f[6];
    }
    if (hc->amount > 0.0 && sh_kit_unit_up(a) && a->kind != SH_KIND_DEVICE) {
        int32_t before = aux->tile_count;
        shu_sow_x5(b, aux, a->tile_r, a->tile_c);
        if (aux->tile_count > before) shu_refresh_farm(b, u, aux);
    }
}

static void shu_on_death(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot) return;
    OcUnitAux *aux = oc_aux_get(b, &b->units[slot], false);
    if (aux) {
        aux->tile_count = 0;
        aux->mark_count = 0;
    }
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t as = b->ally_slots[i];
        if (!oc_valid_slot(b, as)) continue;
        ShBuff *cur = oc_find_buff_mut(b, &b->units[as], "talent:shu:farm");
        if (cur && cur->source_uid == slot) {
            sh_kit_remove_buff_tag(b, as, "talent:shu:farm");
        }
    }
}

static void shu_apply_sui_start(ShBattle *b, ShUnit *u, OcUnitAux *aux, ShKitRuntime *rt) {
    if (!b || !u || !aux || !rt || (aux->bits & 2u)) return;
    int32_t sui_cnt = 0;
    int32_t first_shu = -1;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t as = b->ally_slots[i];
        if (!oc_valid_slot(b, as)) continue;
        ShUnit *a = &b->units[as];
        if (a->kind != SH_KIND_OP || a->player_idx != u->player_idx) continue;
        if (oc_is_sui(rt, a)) sui_cnt++;
        if (first_shu < 0 && strcmp(rt->states[as].char_id, "char_2025_shu") == 0) first_shu = as;
    }
    if (sui_cnt >= 4 && first_shu == u->slot) {
        aux->bits |= 2u;
        if (aux->f[4] > 0.0) {
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t as = b->ally_slots[i];
                if (!oc_valid_slot(b, as)) continue;
                ShUnit *a = &b->units[as];
                if (a->kind == SH_KIND_OP && a->player_idx == u->player_idx) {
                    ShKitBuffSpec sb = {0};
                    sb.atk_pct = aux->f[4];
                    sb.persist = true;
                    sh_kit_add_buff(b, as, u->slot, "talent:shu:sui", &sb);
                }
            }
        }
    }
}

static void shu_on_battle_start(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (aux && rt) shu_apply_sui_start(b, u, aux, rt);
}

static void shu_on_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt || aux->i[0] != 3 || !sh_kit_skill_active(rt, slot) || !sh_kit_unit_up(u)) return;
    if (!oc_valid_slot(b, hc->target_slot) || b->units[hc->target_slot].side != SH_SIDE_ENEMY) return;
    int32_t healed[4];
    int32_t hcnt = 0;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    double amt = us->atk * us->atk_scale_mul;
    sh_kit_heal_lowest(b, slot, 0.0, true, 1, amt, false, 0.0, true, 1.0, healed, &hcnt);
    aux->last_attacks = u->stat_attacks;
}

static void shu_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt) return;
    double dt = hc->dt > 0.0 ? hc->dt : SH_TICK;

    /* T2 Sui squad buff & periodic SP runs even while Shu is off-field (deduplicated to lowest Shu slot) */
    int32_t sui_cnt = 0;
    int32_t first_shu = -1;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t as = b->ally_slots[i];
        if (!oc_valid_slot(b, as)) continue;
        ShUnit *a = &b->units[as];
        if (a->kind != SH_KIND_OP || a->player_idx != u->player_idx) continue;
        if (oc_is_sui(rt, a)) sui_cnt++;
        if (first_shu < 0 && strcmp(rt->states[as].char_id, "char_2025_shu") == 0) first_shu = as;
    }
    bool sui = (sui_cnt >= 4);
    if (sui && first_shu == slot) {
        shu_apply_sui_start(b, u, aux, rt);
        if (aux->f[8] > 0.0 && aux->f[9] > 0.0) {
            aux->f[11] += dt;
            if (aux->f[11] + 1e-9 >= aux->f[9]) {
                aux->f[11] -= aux->f[9];
                for (int32_t i = 0; i < b->ally_count; i++) {
                    int32_t as = b->ally_slots[i];
                    if (oc_valid_slot(b, as) && b->units[as].kind == SH_KIND_OP &&
                        b->units[as].player_idx == u->player_idx && sh_kit_unit_up(&b->units[as])) {
                        sh_kit_grant_sp(rt, as, aux->f[8], SH_SP_REASON_GRANT);
                    }
                }
            }
        }
    }

    if (!sh_kit_unit_up(u)) return;

    /* GUA-X stage 3: sow own tile on deploy */
    if (aux->last_deploy_seq != u->deploy_seq) {
        aux->last_deploy_seq = u->deploy_seq;
        aux->tile_count = 0;
        if (aux->bits & 1u) {
            shu_sow_tile(b, aux, u->tile_r, u->tile_c);
            shu_refresh_farm(b, u, aux);
        }
    }

    /* T1 farm + T2 seasons every 0.25s */
    aux->f[10] += dt;
    if (aux->f[10] + 1e-9 >= 0.25) {
        aux->f[10] -= 0.25;
        if (aux->f[10] < 0.0) aux->f[10] = 0.0;
        shu_refresh_farm(b, u, aux);

        /* T2 seasons: count MAIN professions (0..7) among deployed allied operators */
        int32_t counts[8];
        memset(counts, 0, sizeof(counts));
        int32_t distinct = 0, max_same = 0;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t as = b->ally_slots[i];
            if (!oc_valid_slot(b, as)) continue;
            ShUnit *a = &b->units[as];
            if (a->kind != SH_KIND_OP || !sh_kit_unit_up(a)) continue;
            int32_t mp = oc_main_prof(rt, a);
            if (mp >= 0 && mp < 8) {
                if (counts[mp] == 0) distinct++;
                counts[mp]++;
                if (counts[mp] > max_same) max_same = counts[mp];
            }
        }
        bool many = distinct >= 3;
        bool same = max_same >= 3;
        bool bonus_atk = (aux->f[5] > 0.0) && (((int)many + (int)same + (int)sui) >= 2);
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t as = b->ally_slots[i];
            if (!oc_valid_slot(b, as)) continue;
            ShUnit *a = &b->units[as];
            if (a->kind != SH_KIND_OP || !sh_kit_unit_up(a)) continue;
            if (many && aux->f[2] > 0.0) {
                ShKitBuffSpec hb = {0};
                hb.hp_pct = aux->f[2];
                sh_kit_add_timed_buff(b, as, slot, "talent:shu:seasons:hp", 0.35, &hb);
            }
            if (same && aux->f[3] > 0.0) {
                ShKitBuffSpec ab = {0};
                ab.aspd = aux->f[3];
                sh_kit_add_timed_buff(b, as, slot, "talent:shu:seasons:aspd", 0.35, &ab);
            }
            if (bonus_atk) {
                ShKitBuffSpec kb = {0};
                kb.atk_pct = aux->f[5];
                sh_kit_add_timed_buff(b, as, slot, "talent:shu:seasons:atk", 0.35, &kb);
            }
        }
    }
}

static void shu_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    double amt = us->atk * us->atk_scale_mul * sh_kit_bb(u, "heal_scale", 1.80);
    int32_t healed[4];
    int32_t hc = 0;
    sh_kit_heal_lowest(b, u->slot, 1.5, false, 1, amt, false, 0.0, false, 0.50, healed, &hc);
    if (hc > 0) {
        u->stat_attacks++;
        if (us->interval > u->atk_cd) u->atk_cd = us->interval;
    }
}

static void shu_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    oc_set_range(b, u, OC_GRID_X1, 13);
    oc_save_profile(b, u);
    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) {
        p->is_heal = true;
        p->dmg_type = SH_DMG_HEAL;
        p->dmg_mul = 1.0;
        int32_t mt = (int32_t)floor(sh_kit_bb(u, "attack@max_target", 2.0));
        p->max_targets = mt > 1 ? mt : 2;
    }
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (aux) shu_refresh_farm(b, u, aux);
}

static void shu_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    oc_restore_profile(b, u);
    oc_restore_range(b, u);
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (aux) shu_refresh_farm(b, u, aux);
}

static void shu_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    oc_set_range(b, u, OC_GRID_X2, 21);
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (aux) {
        aux->mark_count = 0;
        aux->last_attacks = u->stat_attacks;
    }
}

static void shu_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)dt; (void)ud;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux || !sh_kit_unit_up(u)) return;

    /* Count ground enemies on sown tiles & update Sowing Marks */
    int32_t on_sown = 0;
    int32_t far_dist = (int32_t)floor(sh_kit_bb(u, "max_distance", 4.0));
    if (far_dist < 1) far_dist = 4;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t es = b->enemy_slots[i];
        if (!oc_valid_slot(b, es)) continue;
        ShUnit *e = &b->units[es];
        int32_t mi = -1;
        for (int32_t m = 0; m < aux->mark_count; m++) {
            if (aux->marks[m].enemy_id == e->id) { mi = m; break; }
        }
        if (!e->alive || e->hidden) {
            if (mi >= 0) {
                aux->marks[mi] = aux->marks[--aux->mark_count];
            }
            continue;
        }
        int32_t er = sh_js_round_i32(e->y), ec = sh_js_round_i32(e->x);
        int32_t ek = er * SH_COLS + ec;
        bool ground = !sh_unit_is_flying_fast(b, e);
        if (ground && shu_is_sown(aux, ek)) on_sown++;

        if (mi < 0) {
            if (ground && shu_is_sown(aux, ek) && aux->mark_count < OC_MARK_CAP) {
                OcMarkEntry *me = &aux->marks[aux->mark_count++];
                me->enemy_id = e->id;
                me->r = er;
                me->c = ec;
                me->last_key = ek;
            }
        } else {
            OcMarkEntry *me = &aux->marks[mi];
            if (ek != me->last_key) {
                me->last_key = ek;
                int32_t manh = abs(er - me->r) + abs(ec - me->c);
                if (manh >= far_dist) {
                    e->x = (double)me->c;
                    e->y = (double)me->r;
                    oc_unblock_enemy(b, e);
                    if (e->route_idx >= 0 && b->routes) {
                        b->routes[e->route_idx].plan_valid = false;
                        e->fast_walk_ready = false;
                    }
                    me->last_key = me->r * SH_COLS + me->c;
                }
            }
        }
    }

    if (on_sown > 0) {
        int32_t cap = (int32_t)floor(sh_kit_bb(u, "e_max_stack_cnt", 1.0));
        if (cap < 1) cap = 1;
        int32_t stacks = on_sown < cap ? on_sown : cap;
        ShKitBuffSpec hb = {0};
        hb.atk_pct = sh_kit_bb(u, "e_atk", 0.25) * (double)stacks;
        hb.aspd = sh_kit_bb(u, "e_attack_speed", 25.0) * (double)stacks;
        int32_t allies[SH_MAX_ALLIES];
        int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, true, allies, SH_MAX_ALLIES);
        for (int32_t i = 0; i < an; i++) {
            sh_kit_add_timed_buff(b, allies[i], u->slot, "skill:shu:harvest", 0.15, &hb);
        }
    }

    /* Heal alongside attack (fallback if attack bypassed SH_HOOK_ATTACK), or heal when idle */
    if (u->stat_attacks > aux->last_attacks) {
        aux->last_attacks = u->stat_attacks;
        int32_t healed[4];
        int32_t hc = 0;
        const ShUnitStats *us = sh_unit_stats_fast(b, u);
        double amt = us->atk * us->atk_scale_mul;
        sh_kit_heal_lowest(b, u->slot, 0.0, true, 1, amt, false, 0.0, true, 1.0, healed, &hc);
    } else if (u->atk_cd <= 1e-9 && oc_can_act(b, u) && oc_primary_enemy(b, u, false, true) < 0) {
        int32_t healed[4];
        int32_t hc = 0;
        const ShUnitStats *us = sh_unit_stats_fast(b, u);
        double amt = us->atk * us->atk_scale_mul;
        sh_kit_heal_lowest(b, u->slot, 0.0, true, 1, amt, false, 0.0, false, 1.0, healed, &hc);
        if (hc > 0) {
            u->atk_cd = us->interval;
            u->stat_attacks++;
            aux->last_attacks = u->stat_attacks;
        }
    }
}

static void shu_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    oc_restore_range(b, u);
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (aux) aux->mark_count = 0;
}

static bool kit_char_2025_shu(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = oc_sel_skill(ctx, "skchr_shu_1", "skchr_shu_2", "skchr_shu_3", 3);
    OcUnitAux *aux = oc_aux_get(b, u, true);
    if (!aux) return false;
    aux->i[0] = sel;
    aux->last_attacks = u->stat_attacks;
    aux->last_deploy_seq = -1;

    bool mod_x = oc_has_mod(ctx, "uniequip_002_shu", 1);
    bool mod_x3 = oc_has_mod(ctx, "uniequip_002_shu", 3);
    bool mod_y = oc_has_mod(ctx, "uniequip_003_shu", 1);
    bool mod_y2 = oc_has_mod(ctx, "uniequip_003_shu", 2);

    aux->f[0] = sh_kit_talent_bb(u, 0, "hp_recovery_per_sec", mod_x3 ? 85.0 : 75.0);
    aux->f[1] = sh_kit_talent_bb(u, 0, "damage_resistance", mod_x3 ? 0.17 : 0.12);
    aux->f[2] = sh_kit_talent_bb(u, 1, "max_hp", 0.12);
    aux->f[3] = sh_kit_talent_bb(u, 1, "attack_speed", 12.0);
    aux->f[4] = sh_kit_talent_bb(u, 1, "atk", 0.12);
    aux->f[5] = opc_hidden_bb(ctx->rt, u, "atk", mod_y2 ? 0.10 : 0.0);
    aux->f[6] = sh_kit_trait_bb(u, "heal_scale", mod_x ? 1.15 : 1.0);
    aux->f[7] = sh_kit_trait_bb(u, "hp_ratio", 0.50);
    aux->f[8] = sh_kit_talent_bb(u, 1, "sp", 1.0);
    aux->f[9] = sh_kit_talent_bb(u, 1, "interval", 4.0);
    aux->f[10] = 0.25;
    if (mod_x3) aux->bits |= 1u;

    double dr_y = sh_kit_trait_bb(u, "damage_resistance", mod_y ? 0.10 : 0.0);
    if (dr_y > 0.0) {
        ShKitBuffSpec yb = {0};
        yb.dmg_taken_mul = 1.0 - dr_y;
        yb.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "shu:gua-y", &yb);
    }

    oc_hook(ctx, SH_HOOK_BATTLE_START, shu_on_battle_start, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_HEAL, shu_on_heal, (void *)(intptr_t)u->slot, -20, false);
    if (sel == 3) oc_hook(ctx, SH_HOOK_ATTACK, shu_on_attack, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_DEATH, shu_on_death, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_TICK, shu_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        int32_t ch = oc_is_synthetic_arena(ctx->rt, u->slot)
                         ? (int32_t)fmax(1.0, floor(sh_kit_bb(u, "ct", 2.0)))
                         : (ctx->golden ? 2 : 1);
        ShSkillRuntime *sk = oc_setup_charges(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
            oc_sp_cost(u, 5.0), oc_init_sp(u, 0.0), ch, false,
            shu_s1_start, NULL, NULL, NULL);
        if (sk) {
            sk->ally_hp_threshold = 0.50;
            oc_set_trigger_grid(sk, OC_GRID_X4, 9);
        }
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.10);
        sb.block_cnt = sh_kit_bb(u, "block_cnt", 1.0);
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", 1.3), oc_unit_bat(b, u, 1.2), false);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 35.0), oc_init_sp(u, 20.0), oc_dur(u, 25.0), &sb,
            shu_s2_start, shu_s2_end, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.20);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
            oc_sp_cost(u, 45.0), oc_init_sp(u, 30.0), oc_dur(u, 30.0), &sb,
            shu_s3_start, shu_s3_end, shu_s3_tick, NULL);
        if (sk) {
            sk->ally_hp_threshold = 1.0;
            oc_set_trigger_grid(sk, OC_GRID_X2, 21);
        }
    }
    return true;
}

/* =========================================================================
 * 11/26. Schwarz (char_340_shwaz) — op-shwaz.js
 * Heavyshooter Sniper.
 * ARC-X: T2 squad-wide +15% sniper ATK.
 * ARC-Y: front-line x1.05 + bypass dodge; T1 170% scale, -25% DEF.
 * T1: 20% (raised in S1/S2/S3, 100% in S3) chance for x1.6 (1.7) dmg + -20% (25%) DEF 5s.
 * T2: With another Sniper on field (or squad w/ ARC-X), all Snipers +10% (15%) ATK.
 * S1: Instant next-attack x atk_scale + raised T1 chance.
 * S2: Duration 36s, +ATK, raised T1 chance.
 * S3: Duration 25s, range 3-2 (straight ahead), +0.4s BAT, +ATK, 100% T1 chance.
 * ========================================================================= */

static bool shwaz_in_front_line(const ShUnit *u, const ShUnit *e) {
    int32_t bkeys[8];
    int32_t bn = sh_body_keys(e, bkeys, 8);
    for (int32_t i = 0; i < bn; i++) {
        int32_t er = bkeys[i] / SH_COLS, ec = bkeys[i] % SH_COLS;
        int32_t lr = 0, lc = 0;
        sh_to_local(er - u->tile_r, ec - u->tile_c, (ShDir)u->dir, &lr, &lc);
        if (lr == 0 && lc >= 0) return true;
    }
    return false;
}

static void shwaz_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !oc_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY || hc->dmg_type == SH_DMG_ELEMENTAL) return;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt) return;

    aux->bits &= ~4u;
    if (aux->f[6] > 1.0 && shwaz_in_front_line(u, e)) {
        hc->amount *= aux->f[6];
    }
    bool sk_on = sh_kit_skill_active(rt, slot) || ((aux->bits & 2u) != 0u);
    double prob = sk_on ? aux->f[4] : aux->f[3];
    if (prob > 0.0 && (prob >= 1.0 || sh_rng_next(&b->rng) < prob)) {
        hc->amount *= aux->f[0];
        aux->bits |= 4u;
        aux->i[2] = hc->target_slot;
    }
}

static void shwaz_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !oc_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY || !e->alive || hc->dmg_type == SH_DMG_ELEMENTAL) return;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux || !(aux->bits & 4u) || aux->i[2] != hc->target_slot) return;
    aux->bits &= ~4u;
    if (aux->f[1] > 0.0) {
        sh_kit_apply_status(b, hc->target_slot, slot, SH_STATUS_DEF_DOWN, aux->f[2], aux->f[1]);
    }
}

static void shwaz_apply_crossfire(ShBattle *b, ShUnit *u, OcUnitAux *aux, ShKitRuntime *rt) {
    double v = aux->f[5];
    if (!(v > 0.0)) return;
    int32_t slot = u->slot;
    bool squad_mode = (aux->bits & 1u) != 0u;
    if (!squad_mode && !sh_kit_unit_up(u)) return;
    bool has_other = false;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t as = b->ally_slots[i];
        if (!oc_valid_slot(b, as) || as == slot) continue;
        ShUnit *a = &b->units[as];
        if (!oc_is_sniper(rt, a)) continue;
        if (squad_mode ? (a->player_idx == u->player_idx) : sh_kit_unit_up(a)) {
            has_other = true;
            break;
        }
    }
    if (!has_other) return;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t as = b->ally_slots[i];
        if (!oc_valid_slot(b, as)) continue;
        ShUnit *a = &b->units[as];
        if (!oc_is_sniper(rt, a)) continue;
        if (squad_mode && a->player_idx != u->player_idx) continue;
        if (!squad_mode && !sh_kit_unit_up(a)) continue;
        ShBuff *cur = oc_find_buff_mut(b, a, "talent:shwaz:crossfire");
        if (cur && cur->source_uid != slot && cur->value > v + 1e-9 && cur->time_left > 0.05) continue;
        ShKitBuffSpec cf = {0};
        cf.atk_pct = v;
        cf.value = v;
        cf.persist = squad_mode;
        if (squad_mode) sh_kit_add_buff(b, as, slot, "talent:shwaz:crossfire", &cf);
        else sh_kit_add_timed_buff(b, as, slot, "talent:shwaz:crossfire", 0.65, &cf);
    }
}

static void shwaz_on_battle_start(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (aux && rt) shwaz_apply_crossfire(b, u, aux, rt);
}

static void shwaz_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt) return;

    /* T2 Crossfire aura every 0.5s */
    aux->f[8] += (hc->dt > 0.0 ? hc->dt : SH_TICK);
    if (aux->f[8] + 1e-9 >= 0.5) {
        aux->f[8] -= 0.5;
        if (aux->f[8] < 0.0) aux->f[8] = 0.0;
        shwaz_apply_crossfire(b, u, aux, rt);
    }
}

static void shwaz_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t tgt = oc_primary_enemy(b, u, true, false);
    if (tgt < 0) return;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    double sc = sh_kit_bb(u, "atk_scale", 2.00);
    ShKitDmgOpts opts;
    sh_kit_dmg_opts_default(&opts, SH_DMG_PHYS, sc);
    opts.is_attack = true;
    opts.is_skill = true;
    if (aux && aux->f[6] > 1.0 && shwaz_in_front_line(u, &b->units[tgt])) {
        opts.bypass_dodge = true;
    }
    if (aux) aux->bits |= 2u; /* let shwaz_on_hit use S1 raised T1 prob once */
    sh_kit_deal_damage(b, u->slot, tgt, &opts);
    if (aux) aux->bits &= ~2u;
}

static void shwaz_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    oc_set_range(b, u, OC_GRID_3_2, 4);
}

static void shwaz_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    oc_restore_range(b, u);
}

static bool kit_char_340_shwaz(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = oc_sel_skill(ctx, "skchr_shwaz_1", "skchr_shwaz_2", "skchr_shwaz_3", 3);
    OcUnitAux *aux = oc_aux_get(b, u, true);
    if (!aux) return false;
    aux->i[0] = sel;
    aux->i[2] = -1;
    aux->last_attacks = u->stat_attacks;

    bool mod_x2 = oc_has_mod(ctx, "uniequip_002_shwaz", 2);
    bool mod_y = oc_has_mod(ctx, "uniequip_003_shwaz", 1);
    bool mod_y2 = oc_has_mod(ctx, "uniequip_003_shwaz", 2);

    /* At ARC-Y stage 1, merged talents[0].atk_scale is overwritten by hidden trait 1.05; restore real T1 scale */
    double t0_sc = sh_kit_talent_bb(u, 0, "atk_scale", mod_y2 ? 1.70 : 1.60);
    if (t0_sc < 1.20) t0_sc = mod_y2 ? 1.70 : 1.60;
    aux->f[0] = t0_sc;
    aux->f[1] = fabs(sh_kit_talent_bb(u, 0, "def", mod_y2 ? -0.25 : -0.20));
    aux->f[2] = sh_kit_talent_bb(u, 0, "defdown_duration", 5.0);
    aux->f[3] = sh_kit_talent_bb(u, 0, "prob", 0.20);
    aux->f[4] = sh_kit_bb(u, "talent@prob", sel == 3 ? 1.0 : (sel == 2 ? 0.50 : 0.80));
    aux->f[5] = sh_kit_talent_bb(u, 1, "atk", mod_x2 ? 0.15 : 0.10);
    aux->f[6] = sh_kit_trait_bb(u, "atk_scale", mod_y ? 1.05 : 1.0);
    aux->f[8] = 0.5;
    if (mod_x2) aux->bits |= 1u;

    oc_hook(ctx, SH_HOOK_BATTLE_START, shwaz_on_battle_start, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_HIT, shwaz_on_hit, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_DAMAGED, shwaz_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_TICK, shwaz_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            oc_sp_cost(u, 4.0), oc_init_sp(u, 0.0), true, NULL, shwaz_s1_atk, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.30);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 40.0), oc_init_sp(u, 20.0), oc_dur(u, 36.0), &sb,
            NULL, NULL, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.80);
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", 0.4), oc_unit_bat(b, u, 1.6), false);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 25.0), oc_init_sp(u, 12.0), oc_dur(u, 25.0), &sb,
            shwaz_s3_start, shwaz_s3_end, NULL, NULL);
    }
    return true;
}

/* =========================================================================
 * 12/26. Siege (char_112_siege) — op-siege.js
 * Pioneer Vanguard (block 2).
 * SOL-X: +8% ATK/DEF while blocking; stage 2+ self extra +8% ATK/DEF.
 * SOL-Y: stage 2+ T2 +3 SP self, +1 SP to random other Vanguard.
 * T1: Global Vanguard aura +10% ATK/DEF.
 * T2: Enemy death in x-5 -> +1 (SOL-Y +3) SP ignoring lock (not during timed skill).
 * S1: Auto SP_FULL +12 DP.
 * S2: 3 charges, x-5 ground AoE physical + 3 DP.
 * S3: Duration 21s, +1.0s BAT, attacks x atk_scale + 40% stun 1.5s.
 * ========================================================================= */

static bool siege_pioneer_filter(const ShBattle *b, const ShUnit *src, const ShUnit *target, void *ud) {
    (void)src; (void)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    return rt && oc_is_pioneer(rt, target);
}

static void siege_on_kill(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot) || !oc_valid_slot(b, hc->unit_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->unit_slot];
    if (!sh_kit_unit_up(u) || e->side != SH_SIDE_ENEMY) return;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt) return;
    bool in_x5 = false;
    for (int32_t k = 0; k < 5; k++) {
        if (sh_body_on_tile(e, u->tile_r + SH_KIT_GRID_X5[k * 2], u->tile_c + SH_KIT_GRID_X5[k * 2 + 1])) {
            in_x5 = true;
            break;
        }
    }
    if (!in_x5) return;
    if (!sh_kit_skill_active(rt, slot) && aux->f[0] > 0.0) {
        sh_kit_grant_sp(rt, slot, aux->f[0], SH_SP_REASON_INIT);
    }
    if (aux->f[1] > 0.0) {
        int32_t mates[SH_MAX_ALLIES];
        int32_t mn = 0;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t as = b->ally_slots[i];
            if (as != slot && oc_valid_slot(b, as) && sh_kit_unit_up(&b->units[as]) &&
                oc_is_pioneer(rt, &b->units[as])) {
                mates[mn++] = as;
            }
        }
        if (mn > 0) {
            int32_t pick = mates[sh_rng_int(&b->rng, mn)];
            sh_kit_grant_sp(rt, pick, aux->f[1], SH_SP_REASON_GRANT);
        }
    }
}

static void siege_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !oc_valid_slot(b, hc->target_slot)) return;
    if (hc->dmg_type == SH_DMG_ELEMENTAL) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY || !e->alive) return;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt || aux->i[0] != 3 || !sh_kit_skill_active(rt, slot)) return;
    if (aux->f[4] > 0.0 && sh_rng_chance(&b->rng, aux->f[4])) {
        sh_kit_apply_status(b, hc->target_slot, slot, SH_STATUS_STUN, aux->f[5], 0.0);
    }
}

static void siege_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt || !sh_kit_unit_up(u)) return;

    if (aux->f[2] > 0.0 || aux->f[3] > 0.0) {
        ShKitBuffSpec sp = {0};
        sp.atk_pct = aux->f[2];
        sp.def_pct = aux->f[3];
        sh_kit_hold_buff(b, slot, slot, "trait:siege:block", u->blocking_count > 0, &sp);
    }
}

static void siege_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    sh_kit_add_dp(b, u->slot, sh_kit_bb(u, "cost", 12.0));
}

static void siege_s2_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    sh_kit_add_dp(b, u->slot, sh_kit_bb(u, "cost", 3.0));
    ShKitDmgOpts opts;
    sh_kit_dmg_opts_default(&opts, SH_DMG_PHYS, sh_kit_bb(u, "atk_scale", 3.40));
    opts.is_attack = true;
    opts.is_skill = true;
    sh_kit_deal_in_range(b, u->slot, SH_KIT_GRID_X5, 5, &opts, false, true, 0, NULL);
}

static void siege_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    oc_save_profile(b, u);
    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) p->dmg_mul = sh_kit_bb(u, "attack@atk_scale", 3.80);
}

static void siege_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    oc_restore_profile(b, u);
}

static bool kit_char_112_siege(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = oc_sel_skill(ctx, "skcom_charge_cost[3]", "skchr_siege_2", "skchr_siege_3", 2);
    OcUnitAux *aux = oc_aux_get(b, u, true);
    if (!aux) return false;
    aux->i[0] = sel;
    aux->last_attacks = u->stat_attacks;

    bool mod_x = oc_has_mod(ctx, "uniequip_002_siege", 1);
    bool mod_x2 = oc_has_mod(ctx, "uniequip_002_siege", 2);
    bool mod_y2 = oc_has_mod(ctx, "uniequip_003_siege", 2);

    aux->f[0] = sh_kit_talent_bb(u, 1, "sp", mod_y2 ? 3.0 : 1.0);
    /* SOL-Y stage 2+ hidden talent (appended at index 3 or 2) gives +1 SP to another pioneer */
    double y_other = sh_kit_talent_bb(u, 3, "sp", sh_kit_talent_bb(u, 2, "sp", mod_y2 ? 1.0 : 0.0));
    aux->f[1] = mod_y2 ? y_other : 0.0;
    aux->f[2] = sh_kit_trait_bb(u, "atk", mod_x ? 0.08 : 0.0);
    aux->f[3] = sh_kit_trait_bb(u, "def", mod_x ? 0.08 : 0.0);
    aux->f[4] = sh_kit_bb(u, "attack@buff_prob", 0.40);
    aux->f[5] = sh_kit_bb(u, "attack@stun", 1.5);

    /* T1 Vanguard global aura: base talent stays 0.10/0.10 even when SOL-X stage 2+ merges self extra into talents[0] */
    double t0_a = mod_x2 ? 0.10 : sh_kit_talent_bb(u, 0, "atk", 0.10);
    double t0_d = mod_x2 ? 0.10 : sh_kit_talent_bb(u, 0, "def", 0.10);
    if (t0_a > 0.0 || t0_d > 0.0) {
        ShKitAuraCfg ac = {0};
        ac.key = "talent:siege:pioneers";
        ac.target_side = SH_SIDE_ALLY;
        ac.area = SH_AURA_AREA_GLOBAL;
        ac.include_self = true;
        ac.ops_only = true;
        ac.strongest_only = true;
        ac.interval = 0.5;
        ac.buff_duration = 0.7;
        ac.spec.atk_pct = t0_a;
        ac.spec.def_pct = t0_d;
        ac.spec.value = t0_a;
        ac.filter_fn = siege_pioneer_filter;
        sh_kit_register_aura(ctx->rt, u->slot, &ac);
    }
    if (mod_x2) {
        ShKitBuffSpec sf = {0};
        sf.atk_pct = sh_kit_talent_bb(u, 0, "atk", 0.08);
        sf.def_pct = sh_kit_talent_bb(u, 0, "def", 0.08);
        sf.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "talent:siege:self", &sf);
    }

    oc_hook(ctx, SH_HOOK_DEATH, siege_on_kill, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_TICK, siege_on_tick, (void *)(intptr_t)u->slot, 0, false);
    if (sel == 3) {
        oc_hook(ctx, SH_HOOK_DAMAGED, siege_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    }

    if (sel == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            oc_sp_cost(u, 35.0), oc_init_sp(u, 20.0), false, siege_s1_start, NULL, NULL);
    } else if (sel == 2) {
        int32_t ch = oc_is_synthetic_arena(ctx->rt, u->slot)
                         ? (int32_t)fmax(1.0, floor(sh_kit_bb(u, "ct", 3.0)))
                         : (ctx->golden ? 3 : 2);
        ShSkillRuntime *sk = oc_setup_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 10.0), oc_init_sp(u, 0.0), ch, true,
            NULL, NULL, siege_s2_atk, NULL);
        oc_set_trigger_grid(sk, SH_KIT_GRID_X5, 5);
    } else {
        ShKitBuffSpec sb = {0};
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", 1.0), oc_unit_bat(b, u, 1.05), false);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 30.0), oc_init_sp(u, 15.0), oc_dur(u, 21.0), &sb,
            siege_s3_start, siege_s3_end, NULL, NULL);
    }
    return true;
}

/* =========================================================================
 * 13/26. Saileach (char_479_sleach) — op-sleach.js
 * Standard Bearer Vanguard (block 0 & no_attack during skills).
 * BEA-X: front op +1 block during skill; T1 +-15 ASPD.
 * BEA-Y: camou during skill; T2 next ground op deploy +2 DP.
 * T1: Flag 3x3 aura: ops +12 (+15) ASPD, enemies -12 (-15) ASPD; follows flag.
 * T2: After deploy, next deployed ally op cost -2 (BEA-Y +2 DP if melee).
 * S1: SP_FULL 8s, gradual 18 DP.
 * S2: SP_FULL 15s, gradual 20 DP, throws flag to lowest-HP% other op in x-1
 *     (granting DEF% + hp_regen = ratio * ATK).
 * S3: SP_FULL 10s, +10 DP, throws flag to highest-threat ground enemy in 2-1,
 *     3x3 continuous sluggish + fragile, 1s later atk_scale phys + stun in 3x3.
 * ========================================================================= */

static void sleach_s3_strike_cb(ShBattle *b, uint32_t sched_id, int32_t fire_count, void *ud) {
    (void)sched_id; (void)fire_count;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    int32_t fr = aux->i[2], fc = aux->i[3];
    double atk = aux->f[8];
    double scale = sh_kit_bb(u, "atk_scale", 3.50);
    double stun = sh_kit_bb(u, "stun", 3.5);
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = 0;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t es = b->enemy_slots[i];
        if (!oc_valid_slot(b, es)) continue;
        ShUnit *e = &b->units[es];
        if (!sh_kit_can_target_enemy(b, u, e, true, false, false)) continue;
        int32_t er = sh_js_round_i32(e->y), ec = sh_js_round_i32(e->x);
        if (abs(er - fr) <= 1 && abs(ec - fc) <= 1) foes[fn++] = es;
    }
    ShKitDmgOpts opts;
    sh_kit_dmg_opts_default(&opts, SH_DMG_PHYS, 0.0);
    opts.flat_amount = atk * scale;
    opts.is_skill = true;
    for (int32_t i = 0; i < fn; i++) {
        if (!b->units[foes[i]].alive) continue;
        sh_kit_deal_damage(b, slot, foes[i], &opts);
        if (b->units[foes[i]].alive && stun > 0.0) {
            sh_kit_apply_status(b, foes[i], slot, SH_STATUS_STUN, stun, 0.0);
        }
    }
}

static void sleach_t2_restore(ShBattle *b, OcUnitAux *aux) {
    if (!b || !aux || !b->ally_ranges) return;
    int32_t cnt = aux->i[6];
    for (int32_t k = 0; k < cnt; k++) {
        int32_t s = aux->tile_keys[k] & 0xFFFF;
        int32_t d = (aux->tile_keys[k] >> 16) & 0xFFFF;
        if (oc_valid_slot(b, s) && d > 0 && b->units[s].ally_idx >= 0) {
            b->ally_ranges[b->units[s].ally_idx].base.cost += (double)d;
        }
    }
    aux->i[6] = 0;
}

static void sleach_t2_cut_unit(ShBattle *b, OcUnitAux *aux, int32_t as) {
    if (!b || !aux || !b->ally_ranges || !(aux->f[2] > 0.0) || aux->i[6] >= OC_TILE_CAP) return;
    for (int32_t k = 0; k < aux->i[6]; k++) {
        if ((aux->tile_keys[k] & 0xFFFF) == as) return;
    }
    ShUnit *a = &b->units[as];
    if (a->ally_idx < 0) return;
    int32_t cut = (int32_t)lround(aux->f[2]);
    int32_t avail = (int32_t)floor(fmax(0.0, b->ally_ranges[a->ally_idx].base.cost));
    int32_t d = cut < avail ? cut : avail;
    if (d > 0) b->ally_ranges[a->ally_idx].base.cost -= (double)d;
    aux->tile_keys[aux->i[6]++] = (as & 0xFFFF) | ((d & 0xFFFF) << 16);
}

static void sleach_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot) || !oc_valid_slot(b, hc->unit_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *a = &b->units[hc->unit_slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    if (hc->unit_slot == slot) {
        sleach_t2_restore(b, aux);
        aux->bits |= 1u; /* T2 cost cut armed */
        if (aux->f[3] > 0.0) aux->bits |= 2u; /* BEA-Y melee DP bonus armed */
        if (aux->f[2] > 0.0) {
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t as = b->ally_slots[i];
                if (as == slot || !oc_valid_slot(b, as)) continue;
                ShUnit *x = &b->units[as];
                if (x->kind == SH_KIND_OP && x->player_idx == u->player_idx && !x->alive && !x->removed) {
                    sleach_t2_cut_unit(b, aux, as);
                }
            }
        }
    } else if ((aux->bits & 1u) && a->side == SH_SIDE_ALLY && a->kind == SH_KIND_OP &&
               a->player_idx == u->player_idx) {
        sleach_t2_restore(b, aux);
        aux->bits &= ~1u;
        if (aux->bits & 2u) {
            aux->bits &= ~2u;
            if (a->ground) sh_kit_add_dp(b, slot, aux->f[3]);
        }
    }
}

static void sleach_on_death(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot) || !oc_valid_slot(b, hc->unit_slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    if (hc->unit_slot == slot) {
        sleach_t2_restore(b, aux);
        aux->bits &= ~(1u | 2u);
        return;
    }
    if ((aux->bits & 1u) && aux->f[2] > 0.0) {
        ShUnit *x = &b->units[hc->unit_slot];
        if (x->side == SH_SIDE_ALLY && x->kind == SH_KIND_OP && x->player_idx == u->player_idx && !x->removed) {
            sleach_t2_cut_unit(b, aux, hc->unit_slot);
        }
    }
}

static void sleach_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt || !sh_kit_unit_up(u)) return;
    double dt = hc->dt > 0.0 ? hc->dt : SH_TICK;

    /* T1 Flag 3x3 aura every 0.2s — per-Saileach independent buff keys */
    aux->f[9] += dt;
    if (aux->f[9] + 1e-9 >= 0.2) {
        aux->f[9] = 0.0;
        int32_t fr = (aux->i[1] != 0) ? aux->i[2] : u->tile_r;
        int32_t fc = (aux->i[1] != 0) ? aux->i[3] : u->tile_c;
        char akey[48], ekey[48], fkey[48];
        snprintf(akey, sizeof(akey), "sleach:flag:ally:%d", u->id);
        snprintf(ekey, sizeof(ekey), "sleach:flag:enemy:%d", u->id);
        if (aux->f[0] != 0.0) {
            ShKitBuffSpec ab = {0};
            ab.aspd = aux->f[0];
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t as = b->ally_slots[i];
                if (!oc_valid_slot(b, as) || b->units[as].kind != SH_KIND_OP || !sh_kit_unit_up(&b->units[as])) continue;
                if (abs(b->units[as].tile_r - fr) <= 1 && abs(b->units[as].tile_c - fc) <= 1) {
                    sh_kit_add_timed_buff(b, as, slot, akey, 0.35, &ab);
                }
            }
        }
        if (aux->f[1] != 0.0) {
            ShKitBuffSpec eb = {0};
            eb.aspd = aux->f[1];
            for (int32_t i = 0; i < b->enemy_count; i++) {
                int32_t es = b->enemy_slots[i];
                if (!oc_valid_slot(b, es)) continue;
                ShUnit *e = &b->units[es];
                if (!sh_kit_can_target_enemy(b, u, e, true, false, false)) continue;
                int32_t er = sh_js_round_i32(e->y), ec = sh_js_round_i32(e->x);
                if (abs(er - fr) <= 1 && abs(ec - fc) <= 1) {
                    sh_kit_add_timed_buff(b, es, slot, ekey, 0.35, &eb);
                }
            }
        }
        /* BEA-X front ally +1 block while skill active */
        if (aux->f[4] > 0.0 && sh_kit_skill_active(rt, slot)) {
            int32_t dr = 0, dc = 0;
            sh_dir_vec((ShDir)u->dir, &dr, &dc);
            int32_t fs = oc_unit_at(b, u->tile_r + dr, u->tile_c + dc);
            if (fs >= 0 && fs != slot && b->units[fs].kind == SH_KIND_OP && oc_can_act(b, &b->units[fs])) {
                snprintf(fkey, sizeof(fkey), "sleach:front:%d", u->id);
                ShKitBuffSpec fb = {0};
                fb.block_cnt = aux->f[4];
                sh_kit_add_timed_buff(b, fs, slot, fkey, 0.35, &fb);
            }
        }
    }
}

static void sleach_skill_common_start(ShBattle *b, ShUnit *u, OcUnitAux *aux) {
    oc_save_profile(b, u);
    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) p->no_attack = true;
    oc_release_all_blocked(b, u);
    if (aux && (aux->bits & 4u)) {
        ShKitBuffSpec cb = {0};
        cb.flags = SH_FLAG_CAMOU;
        sh_kit_add_buff(b, u->slot, u->slot, "sleach:camou", &cb);
    }
}

static void sleach_skill_common_end(ShBattle *b, ShUnit *u, OcUnitAux *aux) {
    oc_restore_profile(b, u);
    if (aux) {
        aux->i[1] = 0;
        if (aux->bits & 4u) sh_kit_remove_buff_tag(b, u->slot, "sleach:camou");
    }
}

static void sleach_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    sleach_skill_common_start(b, u, aux);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) {
        double total = sh_kit_bb(u, "value", 18.0);
        double iv = sh_kit_bb(u, "interval", 0.44);
        sh_kit_begin_dp_gen(rt, u->slot, iv, (int32_t)lround(total), 1.0);
    }
}

static void sleach_s1_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) sh_kit_tick_dp_gen(rt, b, u->slot, dt);
}

static void sleach_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) sh_kit_end_dp_gen(rt, b, u->slot, reason);
    sleach_skill_common_end(b, u, oc_aux_get(b, u, false));
}

static void sleach_s2_apply(ShBattle *b, ShUnit *u, OcUnitAux *aux) {
    if (!b || !u || !aux || aux->i[1] == 0 || !sh_kit_unit_up(u)) return;
    if (aux->f[11] < 0.0 || aux->f[12] + 1e-9 >= aux->f[13]) {
        aux->f[11] = sh_unit_stats_fast(b, u)->atk * sh_kit_bb(u, "atk_to_hp_recovery_ratio", 0.50);
        while (aux->f[12] + 1e-9 >= aux->f[13]) aux->f[13] += 1.0;
    }
    char skey[48];
    snprintf(skey, sizeof(skey), "sleach:s2:%d", u->id);
    int32_t occ = oc_unit_at(b, aux->i[2], aux->i[3]);
    int32_t prev = aux->i[4];
    if (prev >= 0 && prev != occ && oc_valid_slot(b, prev)) {
        sh_kit_remove_buff_tag(b, prev, skey);
    }
    aux->i[4] = -1;
    if (occ >= 0 && b->units[occ].kind == SH_KIND_OP) {
        ShKitBuffSpec sb = {0};
        sb.def_pct = sh_kit_bb(u, "def", 0.75);
        sb.hp_regen = aux->f[11];
        sh_kit_add_buff(b, occ, u->slot, skey, &sb);
        aux->i[4] = occ;
    }
}

static void sleach_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    sleach_skill_common_start(b, u, aux);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) {
        double total = sh_kit_bb(u, "value", 20.0);
        double iv = sh_kit_bb(u, "sleach_s_2[cost].interval", 0.75);
        sh_kit_begin_dp_gen(rt, u->slot, iv, (int32_t)lround(total), 1.0);
    }
    if (!aux) return;
    /* Pick lowest HP ratio other op in x-1, tie-break by deploy_seq then id */
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, OC_GRID_X1, 13, true, true, allies, SH_MAX_ALLIES);
    int32_t best = u->slot;
    double best_r = 2.0;
    int32_t best_seq = INT32_MAX;
    int32_t best_id = INT32_MAX;
    for (int32_t i = 0; i < an; i++) {
        ShUnit *a = &b->units[allies[i]];
        double r = oc_hp_ratio(b, a);
        if (r < best_r - 1e-12 ||
            (fabs(r - best_r) <= 1e-12 &&
             (a->deploy_seq < best_seq || (a->deploy_seq == best_seq && a->id < best_id)))) {
            best_r = r; best_seq = a->deploy_seq; best_id = a->id; best = allies[i];
        }
    }
    aux->i[1] = 1;
    aux->i[2] = b->units[best].tile_r;
    aux->i[3] = b->units[best].tile_c;
    aux->i[4] = -1;
    aux->f[11] = -1.0;
    aux->f[12] = 0.0;
    aux->f[13] = 0.0;
    sleach_s2_apply(b, u, aux);
}

static void sleach_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) sh_kit_tick_dp_gen(rt, b, u->slot, dt);
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux || aux->i[1] == 0) return;
    aux->f[12] += dt;
    sleach_s2_apply(b, u, aux);
}

static void sleach_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) sh_kit_end_dp_gen(rt, b, u->slot, reason);
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (aux && aux->i[4] >= 0 && oc_valid_slot(b, aux->i[4])) {
        char skey[48];
        snprintf(skey, sizeof(skey), "sleach:s2:%d", u->id);
        sh_kit_remove_buff_tag(b, aux->i[4], skey);
        aux->i[4] = -1;
    }
    sleach_skill_common_end(b, u, aux);
}

static void sleach_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    sleach_skill_common_start(b, u, aux);
    sh_kit_add_dp(b, u->slot, sh_kit_bb(u, "cost", 10.0));
    if (!aux) return;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_pick_n_targets(b, u->slot, OC_GRID_2_1, 9, SH_SORT_NEAREST_GOAL, 1, false, true, foes);
    int32_t tr = u->tile_r, tc = u->tile_c;
    const ShGrid *g = sh_battle_grid_ro(b);
    if (fn > 0 && g) {
        ShUnit *top = &b->units[foes[0]];
        int32_t er = sh_js_round_i32(top->y), ec = sh_js_round_i32(top->x);
        bool in_21 = false;
        for (int32_t k = 0; k < 9; k++) {
            int32_t dr = 0, dc = 0;
            sh_rotate_offset(OC_GRID_2_1[k * 2], OC_GRID_2_1[k * 2 + 1], (ShDir)u->dir, &dr, &dc);
            if (u->tile_r + dr == er && u->tile_c + dc == ec) { in_21 = true; break; }
        }
        if (in_21 && sh_grid_in_rect(g, er, ec) && g->tiles[er * SH_COLS + ec].height == SH_HEIGHT_LOW) {
            tr = er; tc = ec;
        } else {
            double bd = INFINITY;
            for (int32_t k = 0; k < 9; k++) {
                int32_t dr = 0, dc = 0;
                sh_rotate_offset(OC_GRID_2_1[k * 2], OC_GRID_2_1[k * 2 + 1], (ShDir)u->dir, &dr, &dc);
                int32_t rr = u->tile_r + dr, cc = u->tile_c + dc;
                if (!sh_grid_in_rect(g, rr, cc) || g->tiles[rr * SH_COLS + cc].height != SH_HEIGHT_LOW) continue;
                if (oc_unit_at(b, rr, cc) >= 0) continue;
                double d = sh_hypot_fast((double)cc - top->x, (double)rr - top->y);
                if (d < bd - 1e-9) { bd = d; tr = rr; tc = cc; }
            }
        }
    }
    aux->i[1] = 1;
    aux->i[2] = tr;
    aux->i[3] = tc;
    aux->f[8] = sh_unit_stats_fast(b, u)->atk;
    aux->f[10] = 0.2;
    if (b->hooks) {
        sh_sched_after(b->hooks, b->time, 1.0, sleach_s3_strike_cb,
                       (void *)(intptr_t)u->slot, u->slot, false);
    }
}

static void sleach_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux || aux->i[1] == 0) return;
    aux->f[10] += dt;
    if (aux->f[10] + 1e-9 < 0.2) return;
    aux->f[10] = 0.0;
    double frag = sh_kit_bb(u, "debuff.damage_scale", 0.30);
    int32_t fr = aux->i[2], fc = aux->i[3];
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t es = b->enemy_slots[i];
        if (!oc_valid_slot(b, es)) continue;
        ShUnit *e = &b->units[es];
        if (!sh_kit_can_target_enemy(b, u, e, true, false, false)) continue;
        int32_t er = sh_js_round_i32(e->y), ec = sh_js_round_i32(e->x);
        if (abs(er - fr) <= 1 && abs(ec - fc) <= 1) {
            sh_kit_apply_status(b, es, u->slot, SH_STATUS_SLUGGISH, 0.35, 0.0);
            if (frag > 0.0) sh_kit_apply_status(b, es, u->slot, SH_STATUS_FRAGILE, 0.35, frag);
        }
    }
}

static void sleach_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sleach_skill_common_end(b, u, oc_aux_get(b, u, false));
}

static bool kit_char_479_sleach(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = oc_sel_skill(ctx, "skcom_assist_cost[3]", "skchr_sleach_2", "skchr_sleach_3", 3);
    OcUnitAux *aux = oc_aux_get(b, u, true);
    if (!aux) return false;
    aux->i[0] = sel;
    aux->i[4] = -1;
    aux->i[6] = 0;

    bool mod_x = oc_has_mod(ctx, "uniequip_002_sleach", 1);
    bool mod_x2 = oc_has_mod(ctx, "uniequip_002_sleach", 2);
    bool mod_y = oc_has_mod(ctx, "uniequip_003_sleach", 1);
    bool mod_y2 = oc_has_mod(ctx, "uniequip_003_sleach", 2);

    aux->f[0] = sh_kit_talent_bb(u, 0, "sleach_t_1[ally].attack_speed", mod_x2 ? 15.0 : 12.0);
    aux->f[1] = sh_kit_talent_bb(u, 0, "sleach_t_1[enemy].attack_speed", mod_x2 ? -15.0 : -12.0);
    aux->f[2] = fabs(sh_kit_talent_bb(u, 1, "value", -2.0));
    aux->f[3] = mod_y2 ? opc_hidden_bb(ctx->rt, u, "cost", 2.0) : 0.0;
    aux->f[4] = sh_kit_trait_bb(u, "block_cnt", mod_x ? 1.0 : 0.0);
    if (mod_y) aux->bits |= 4u;
    aux->f[9] = 0.2;

    oc_hook(ctx, SH_HOOK_DEPLOY, sleach_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_DEATH, sleach_on_death, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_TICK, sleach_on_tick, (void *)(intptr_t)u->slot, 0, false);

    ShKitBuffSpec sb = {0};
    sb.block_cnt = -99.0; /* Standard Bearer block 0 during skill */
    if (sel == 1) {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            oc_sp_cost(u, 22.0), oc_init_sp(u, 13.0), oc_dur(u, 8.0), &sb,
            sleach_s1_start, sleach_s1_end, sleach_s1_tick, NULL);
    } else if (sel == 2) {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            oc_sp_cost(u, 33.0), oc_init_sp(u, 20.0), oc_dur(u, 15.0), &sb,
            sleach_s2_start, sleach_s2_end, sleach_s2_tick, NULL);
    } else {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            oc_sp_cost(u, 20.0), oc_init_sp(u, 12.0), oc_dur(u, 10.0), &sb,
            sleach_s3_start, sleach_s3_end, sleach_s3_tick, NULL);
    }
    return true;
}

/* =========================================================================
 * 14/26. Silence the Paradigmatic (char_1031_slent2) — op-slent2.js
 * Abjurer Supporter (ranged arts; heals during skill at 75%/100% ATK).
 * BLS-X: heal_scale 1.0, T2 +10% max HP aura (x2 Rhine), 8% regen.
 * BLS-Y: 2 targets/heals, T2 once-per-deploy 50% max HP barrier (x2 Rhine) < 50%.
 * T1: Range aura granting scaling Protect (10% up to 24% at 30% HP; x talent_scale S3).
 * T2: Allies in range < 50% HP gain 6% (8%) ATK hp_regen (x2 Rhine).
 * S1: Duration 25s, +ATK, heals.
 * S2: Duration 12s, +ASPD, heals, spawns Night Lamp (3x3 T1 protect x2.4).
 * S3: Duration 60s (max 2 uses/battle), +ATK, T1 x2.5, heals, once per cast
 *     saves first operator in range from fatal damage with undying window.
 * ========================================================================= */

static double slent2_shelter(const OcUnitAux *aux, const ShBattle *b, ShUnit *ally, double scale) {
    double base = aux->f[0] * scale;
    if (!(base > 0.0)) return 0.0;
    double step = aux->f[1] > 0.0 ? aux->f[1] : 0.01;
    double lost = 1.0 - oc_hp_ratio(b, ally);
    double max_lost = 1.0 - aux->f[2];
    if (lost < 0.0) lost = 0.0;
    if (lost > max_lost) lost = max_lost;
    int32_t n = (int32_t)floor(lost / step + 1e-9);
    double v = base * (1.0 + aux->f[3] * (double)n);
    return v > 0.95 ? 0.95 : v;
}

static void slent2_try_barrier(ShBattle *b, ShUnit *u, OcUnitAux *aux, ShUnit *a) {
    if (!aux || !(aux->f[6] > 0.0) || a->kind != SH_KIND_OP) return;
    for (int32_t i = 0; i < aux->mark_count; i++) {
        if (aux->marks[i].enemy_id == a->id) return;
    }
    if (aux->mark_count < OC_MARK_CAP) aux->marks[aux->mark_count++].enemy_id = a->id;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    double mult = (rt && oc_is_rhine(rt, a)) ? 2.0 : 1.0;
    double sh = sh_unit_stats_fast(b, u)->max_hp * aux->f[6] * mult;
    if (sh > 0.0) {
        char btag[48];
        snprintf(btag, sizeof(btag), "slent2:barrier:%d", u->id);
        sh_kit_add_shield(b, a->slot, u->slot, btag, sh, INFINITY, 0u);
    }
}

static void slent2_on_hp_damage(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot) || !oc_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *a = &b->units[hc->target_slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux || !(aux->f[6] > 0.0) || !sh_kit_unit_up(u)) return;
    if (a->side != SH_SIDE_ALLY || a->kind != SH_KIND_OP || !(hc->amount > 0.0)) return;
    if (!oc_unit_in_range_of(b, u, a)) return;
    const ShUnitStats *ts = sh_unit_stats_fast(b, a);
    const ShUnitStats *ss = oc_valid_slot(b, hc->source_slot) ? sh_unit_stats_fast(b, &b->units[hc->source_slot]) : NULL;
    double est = sh_mitigate(hc->amount, hc->dmg_type, ts->def, ts->res,
                             hc->def_ign_flat + (ss ? ss->def_ignore_flat : 0.0),
                             hc->def_ign_pct + (ss ? ss->def_ignore_pct : 0.0),
                             hc->res_ign_flat + (ss ? ss->res_ignore_flat : 0.0),
                             hc->res_ign_pct + (ss ? ss->res_ignore_pct : 0.0), 0.0);
    double m = isfinite(hc->mul) ? hc->mul : 1.0;
    if (ss) m *= ss->dmg_dealt_mul;
    est *= m * (hc->dmg_type == SH_DMG_ELEMENTAL ? 1.0 : ts->dmg_taken_mul);
    if (a->hp - est < ts->max_hp * 0.50 - 1e-9) {
        slent2_try_barrier(b, u, aux, a);
    }
}

static void slent2_on_fatal(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->prevented || !oc_valid_slot(b, slot) || !oc_valid_slot(b, hc->unit_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *a = &b->units[hc->unit_slot];
    /* Active grave window holds undying */
    if (sh_kit_has_buff(b, hc->unit_slot, "slent2:grave")) {
        hc->prevented = true;
        return;
    }
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt || !(aux->bits & 1u) || !sh_kit_skill_active(rt, slot) || !sh_kit_unit_up(u)) return;
    if (a->side != SH_SIDE_ALLY || a->kind != SH_KIND_OP || hc->source_slot == hc->unit_slot) return;
    if (!oc_unit_in_range_of(b, u, a)) return;
    hc->prevented = true;
    aux->bits &= ~1u;
    double gdur = sh_kit_bb(u, "grave_duration", 10.0);
    ShKitBuffSpec gb = {0};
    sh_kit_add_timed_buff(b, hc->unit_slot, slot, "slent2:grave", gdur > 0.0 ? gdur : 10.0, &gb);
}

static void slent2_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt || !sh_kit_unit_up(u)) return;
    double dt = hc->dt > 0.0 ? hc->dt : SH_TICK;

    if (aux->last_deploy_seq != u->deploy_seq) {
        aux->last_deploy_seq = u->deploy_seq;
        aux->mark_count = 0;
        aux->tile_count = 0;
    }

    /* Enforce S3 max 2 activations per battle */
    if (aux->i[0] == 3) {
        ShSkillRuntime *sk = sh_kit_skill_rt(rt, slot);
        if (sk && !sk->active && (int32_t)sk->activations >= aux->i[2]) {
            sk->sp = 0.0;
            sk->charges = 0;
        }
    }

    aux->f[10] += dt;
    if (aux->f[10] + 1e-9 < 0.1) return;
    aux->f[10] -= 0.1;
    if (aux->f[10] < 0.0) aux->f[10] = 0.0;

    char rtag[48];
    snprintf(rtag, sizeof(rtag), "talent:slent2:regen:%d", u->id);
    double scale = (aux->i[0] == 3 && sh_kit_skill_active(rt, slot)) ? aux->f[8] : 1.0;
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, slot, NULL, 0, false, false, allies, SH_MAX_ALLIES);
    for (int32_t i = 0; i < an; i++) {
        int32_t as = allies[i];
        ShUnit *a = &b->units[as];
        double pv = slent2_shelter(aux, b, a, scale);
        if (pv > 0.0) sh_kit_apply_protect(b, as, pv, 0.2, slot);
        double mult = oc_is_rhine(rt, a) ? 2.0 : 1.0;
        if (aux->f[5] > 0.0) {
            double mh = aux->f[5] * mult;
            ShBuff *cur = oc_find_buff_mut(b, a, "slent2:maxhp");
            if (!cur || mh > cur->value + 1e-9 || cur->source_uid == slot) {
                ShKitBuffSpec hb = {0};
                hb.hp_pct = mh;
                hb.value = mh;
                sh_kit_add_timed_buff(b, as, slot, "slent2:maxhp", 0.2, &hb);
            }
        }
        if (aux->f[4] > 0.0) {
            if (oc_hp_ratio(b, a) < 0.50 - 1e-9) {
                /* waitFirstTriggerInterval (1.0s) before T2 hpRegen starts */
                int32_t ri = -1;
                for (int32_t k = 0; k < aux->tile_count; k++) {
                    if (aux->tile_keys[k] == a->id) { ri = k; break; }
                }
                if (ri < 0 && aux->tile_count < OC_TILE_CAP) {
                    aux->tile_keys[aux->tile_count++] = a->id;
                    ShKitBuffSpec wm = {0};
                    char wtag[48];
                    snprintf(wtag, sizeof(wtag), "slent2:rwait:%d", u->id);
                    sh_kit_add_timed_buff(b, as, slot, wtag, 1.0, &wm);
                } else {
                    char wtag[48];
                    snprintf(wtag, sizeof(wtag), "slent2:rwait:%d", u->id);
                    if (!sh_kit_has_buff(b, as, wtag)) {
                        ShKitBuffSpec rb = {0};
                        rb.hp_regen = sh_unit_stats_fast(b, u)->atk * aux->f[4] * mult;
                        sh_kit_add_timed_buff(b, as, slot, rtag, 1.05, &rb);
                    }
                }
            } else {
                for (int32_t k = 0; k < aux->tile_count; k++) {
                    if (aux->tile_keys[k] == a->id) {
                        aux->tile_keys[k] = aux->tile_keys[--aux->tile_count];
                        break;
                    }
                }
                char wtag[48];
                snprintf(wtag, sizeof(wtag), "slent2:rwait:%d", u->id);
                sh_kit_remove_buff_tag(b, as, wtag);
                sh_kit_remove_buff_tag(b, as, rtag);
            }
        }
        if (aux->f[6] > 0.0 && oc_hp_ratio(b, a) < 0.50 - 1e-9) {
            slent2_try_barrier(b, u, aux, a);
        }
    }

    /* Night Lamp 3x3 amplified protect */
    if (aux->i[3] >= 0 && oc_valid_slot(b, aux->i[3]) && sh_kit_unit_up(&b->units[aux->i[3]])) {
        ShUnit *lamp = &b->units[aux->i[3]];
        int32_t la[SH_MAX_ALLIES];
        int32_t ln = sh_kit_allies_in_radius(b, lamp->slot, lamp->x, lamp->y, 1.5, false, false, la, SH_MAX_ALLIES);
        for (int32_t i = 0; i < ln; i++) {
            double pv = slent2_shelter(aux, b, &b->units[la[i]], aux->f[9]);
            if (pv > 0.0) sh_kit_apply_protect(b, la[i], pv, 0.2, lamp->slot);
        }
    }
}

static void slent2_enter_heal(ShBattle *b, ShUnit *u, const OcUnitAux *aux) {
    oc_save_profile(b, u);
    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) {
        p->is_heal = true;
        p->dmg_type = SH_DMG_HEAL;
        p->dmg_mul = aux ? aux->f[7] : 0.75;
        if (aux && aux->i[1] > 1) p->max_targets = aux->i[1];
    }
}

static void slent2_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    slent2_enter_heal(b, u, oc_aux_get(b, u, false));
}

static void slent2_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    slent2_enter_heal(b, u, aux);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt && aux && oc_is_synthetic_arena(rt, u->slot)) {
        int32_t tr = u->tile_r, tc = u->tile_c;
        sh_kit_free_tile_around(b, u, false, false, &tr, &tc);
        ShTokenSpec ts;
        sh_token_spec_init(&ts, SH_TOK_INERT_MARKER);
        ts.untargetable = true;
        ts.leaves_with_owner = true;
        ts.bind_to_owner_skill = true;
        ts.deploy_limit = 1;
        ts.profile.no_attack = true;
        aux->i[3] = sh_kit_spawn_token(rt, u->slot, "token_10029_slent2_protrb", tr, tc, (ShDir)u->dir, &ts);
    }
}

static void slent2_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    slent2_enter_heal(b, u, aux);
    if (aux) aux->bits |= 1u;
}

static void slent2_skill_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    oc_restore_profile(b, u);
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (aux) {
        aux->bits &= ~1u;
        if (aux->i[3] >= 0) {
            ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
            if (rt) sh_kit_despawn_tokens(rt, u->slot, SH_TOK_INERT_MARKER);
            aux->i[3] = -1;
        }
    }
}

static bool kit_char_1031_slent2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = oc_sel_skill(ctx, "skchr_slent2_1", "skchr_slent2_2", "skchr_slent2_3", 3);
    OcUnitAux *aux = oc_aux_get(b, u, true);
    if (!aux) return false;
    aux->i[0] = sel;
    aux->i[3] = -1;
    aux->last_deploy_seq = -1;

    bool mod_x = oc_has_mod(ctx, "uniequip_002_slent2", 1);
    bool mod_x2 = oc_has_mod(ctx, "uniequip_002_slent2", 2);
    bool mod_y = oc_has_mod(ctx, "uniequip_003_slent2", 1);
    bool mod_y2 = oc_has_mod(ctx, "uniequip_003_slent2", 2);

    aux->i[1] = (int32_t)floor(sh_kit_trait_bb(u, "attack@max_target", mod_y ? 2.0 : 1.0));
    aux->i[2] = (int32_t)floor(sh_kit_bb(u, "skill_max_trigger_time", 2.0));
    aux->f[0] = sh_kit_talent_bb(u, 0, "damage_resistance_base", 0.10);
    aux->f[1] = sh_kit_talent_bb(u, 0, "hp_ratio", 0.01);
    aux->f[2] = sh_kit_talent_bb(u, 0, "min_hp_ratio", 0.30);
    aux->f[3] = sh_kit_talent_bb(u, 0, "resistance_scale", 0.02);
    aux->f[4] = sh_kit_talent_bb(u, 1, "atk_to_hp_recovery_ratio", mod_x2 ? 0.08 : 0.06);
    aux->f[5] = opc_hidden_bb(ctx->rt, u, "max_hp", mod_x2 ? 0.10 : 0.0);
    aux->f[6] = opc_hidden_bb(ctx->rt, u, "scale", mod_y2 ? 0.50 : 0.0);
    aux->f[7] = sh_kit_trait_bb(u, "heal_scale", mod_x ? 1.0 : 0.75);
    aux->f[8] = sh_kit_bb(u, "talent_scale", 2.5);
    aux->f[9] = sh_kit_bb(u, "damage_resistance_scale", 2.4);

    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) {
        p->dmg_type = SH_DMG_ARTS;
        p->can_hit_fly = true;
        if (aux->i[1] > 1) p->max_targets = aux->i[1];
    }

    if (aux->f[6] > 0.0) oc_hook(ctx, SH_HOOK_HP_DAMAGE, slent2_on_hp_damage, (void *)(intptr_t)u->slot, 100, false);
    oc_hook(ctx, SH_HOOK_FATAL, slent2_on_fatal, (void *)(intptr_t)u->slot, -100, false);
    oc_hook(ctx, SH_HOOK_TICK, slent2_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.80);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 30.0), oc_init_sp(u, 15.0), oc_dur(u, 25.0), &sb,
            slent2_s1_start, slent2_skill_end, NULL, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.aspd = sh_kit_bb(u, "attack_speed", 70.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 30.0), oc_init_sp(u, 20.0), oc_dur(u, 12.0), &sb,
            slent2_s2_start, slent2_skill_end, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.50);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 60.0), oc_init_sp(u, 40.0), oc_dur(u, 60.0), &sb,
            slent2_s3_start, slent2_skill_end, NULL, NULL);
    }
    return true;
}

/* =========================================================================
 * 15/26. Thorns (char_293_thorns) — op-thorns.js
 * Lord Guard (ranged attack x0.8, hits air, block 2).
 * LOR-X: +10% ATK arts addition; stage 2+ poison stacks up to 4.
 * LOR-D: 10% dmg as Neural element; stage 2+ poison deals elemental x break_mul
 *        during Neural burst (normal attacks only).
 * T1: Attacks (and S2 spikes unless LOR-D) poison target 3s (140/s arts, 280/s vs ranged).
 * T2: If 2s without active attack, +4%/s hp_regen_ratio.
 * S1: Duration 30s, +ATK.
 * S2: Duration 40s, +ATK/+DEF, no_attack; when hit (0.75s cd), 0.5s later fires
 *     spikes at up to 4 enemies in 3-1 for 0.8 * ATK physical.
 * S3: Toggle (attack SP), range 3-3, removes 0.8 penalty; 1st cast lasts 30s,
 *     2nd+ cast per deploy lasts INFINITY with 2x ATK/ASPD!
 * ========================================================================= */

static void thorns_apply_poison(ShKitRuntime *rt, ShBattle *b, ShUnit *u, OcUnitAux *aux, int32_t eslot) {
    if (!rt || !b || !u || !aux || !oc_valid_slot(b, eslot)) return;
    ShUnit *e = &b->units[eslot];
    if (!e->alive || e->side != SH_SIDE_ENEMY) return;
    double dps = e->is_ranged_enemy ? aux->f[1] : aux->f[0];
    double dur = aux->f[2];
    if (!(dps > 0.0) || !(dur > 0.0)) return;
    char ptag[48];
    if (aux->f[4] > 0.0) {
        snprintf(ptag, sizeof(ptag), "thorns:poison");
    } else {
        snprintf(ptag, sizeof(ptag), "thorns:poison:%d", u->id);
    }
    OcDotEntry *d = oc_dot_add(rt, b, b->hooks, u->slot, eslot,
                               sh_key_hash(ptag), true, aux->i[2], dur, 1.0);
    if (d) {
        if (d->stacks == 1) d->amount = dps;
        d->dmg_type = SH_DMG_ARTS;
        d->break_elem_mul = (aux->f[4] > 0.0);
        d->break_mul = aux->f[4];
    }
}

static void thorns_spike_cb(ShBattle *b, uint32_t sched_id, int32_t fire_count, void *ud) {
    (void)sched_id; (void)fire_count;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!rt || !aux || !oc_can_act(b, u) || !sh_kit_skill_active(rt, slot)) return;
    int32_t max_t = (int32_t)floor(sh_kit_bb(u, "max_target", 4.0));
    if (max_t < 1) max_t = 4;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_pick_n_targets(b, slot, OC_GRID_3_1, 10, SH_SORT_NEAREST_GOAL, max_t, true, false, foes);
    ShKitDmgOpts opts;
    sh_kit_dmg_opts_default(&opts, SH_DMG_PHYS, aux->f[5]);
    opts.is_skill = true;
    aux->bits |= 8u; /* mark spike damage so LOR-D stage 2+ skips poison in thorns_on_damaged */
    for (int32_t i = 0; i < fn; i++) {
        sh_kit_deal_damage(b, slot, foes[i], &opts);
    }
    aux->bits &= ~8u;
}

static void thorns_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt) return;

    /* Outgoing damage -> T1 poison (normal attacks + S2 spikes unless LOR-D stage 2+) + LOR-D neural rider */
    if (hc->source_slot == slot && oc_valid_slot(b, hc->target_slot) &&
        b->units[hc->target_slot].side == SH_SIDE_ENEMY) {
        if (hc->dmg_type == SH_DMG_PHYS && (aux->i[3] != 0 || !(aux->bits & 8u))) {
            thorns_apply_poison(rt, b, u, aux, hc->target_slot);
        }
        if (aux->f[6] > 0.0 && hc->dmg_type != SH_DMG_ELEMENTAL && hc->amount > 0.0) {
            sh_kit_deal_elem(b, slot, hc->target_slot, SH_ELEM_NEURAL,
                             hc->amount * aux->f[6], 0.0, SH_DMG_ELEMENTAL, NULL);
        }
    }

    /* Incoming damage during S2 -> trigger spikes (non-elemental enemy hits) */
    if (hc->target_slot == slot && aux->i[0] == 2 && sh_kit_skill_active(rt, slot) &&
        hc->dmg_type != SH_DMG_ELEMENTAL && oc_can_act(b, u) &&
        oc_valid_slot(b, hc->source_slot) && b->units[hc->source_slot].side == SH_SIDE_ENEMY) {
        double cd = sh_kit_bb(u, "cooldown", 0.75);
        if (b->time >= aux->f[8] + cd - 1e-9 && b->hooks) {
            aux->f[8] = b->time;
            sh_sched_after(b->hooks, b->time, 0.5, thorns_spike_cb,
                           (void *)(intptr_t)slot, slot, false);
        }
    }
}

static void thorns_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt || !sh_kit_unit_up(u)) return;

    if (aux->last_deploy_seq != u->deploy_seq) {
        aux->last_deploy_seq = u->deploy_seq;
        aux->i[1] = 0; /* S3 uses reset on deploy */
        aux->f[9] = -1e9;
    }

    /* Native attack tracker -> T2 timer only (T1 poison, LOR-D, and S2 spikes fire in thorns_on_damaged) */
    if (u->stat_attacks > aux->last_attacks) {
        aux->last_attacks = u->stat_attacks;
        aux->f[9] = b->time;
    }

    /* T2 故土潮声: +4%/s HP regen when >= 2s since last active attack */
    if (aux->f[3] > 0.0) {
        bool want = (b->time - aux->f[9] >= aux->f[7] - 1e-9);
        ShKitBuffSpec rg = {0};
        rg.hp_regen_ratio = aux->f[3];
        sh_kit_hold_buff(b, slot, slot, "talent:thorns:tide", want, &rg);
    }
}

static void thorns_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    oc_save_profile(b, u);
    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) p->no_attack = true;
}

static void thorns_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    oc_restore_profile(b, u);
}

static void thorns_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    oc_set_range(b, u, OC_GRID_3_3, 12);
    oc_save_profile(b, u);
    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) p->dmg_mul = 1.0;

    aux->i[1]++;
    bool again = (aux->i[1] >= 2);
    double atk = again ? sh_kit_bb(u, "thorns_s_3[b].atk", 2.0 * sh_kit_bb(u, "atk", 0.60))
                       : sh_kit_bb(u, "atk", 0.60);
    double aspd = again ? sh_kit_bb(u, "thorns_s_3[b].attack_speed", 2.0 * sh_kit_bb(u, "attack_speed", 25.0))
                        : sh_kit_bb(u, "attack_speed", 25.0);
    ShKitBuffSpec sb = {0};
    sb.atk_pct = atk;
    sb.aspd = aspd;
    sh_kit_add_buff(b, u->slot, u->slot, "skill:thorns:destreza", &sb);
    aux->f[10] = again ? INFINITY : oc_dur(u, 30.0);
    if (sk) sk->time_left = aux->f[10];
}

static void thorns_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)ud;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux || !isfinite(aux->f[10])) return;
    aux->f[10] -= dt;
    if (aux->f[10] <= 1e-9) sh_skill_rt_end(sk, b, u, SH_SK_END_DURATION);
}

static void thorns_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sh_kit_remove_buff_tag(b, u->slot, "skill:thorns:destreza");
    oc_restore_profile(b, u);
    oc_restore_range(b, u);
}

static bool kit_char_293_thorns(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = oc_sel_skill(ctx, "skcom_atk_up[3]", "skchr_thorns_2", "skchr_thorns_3", 3);
    OcUnitAux *aux = oc_aux_get(b, u, true);
    if (!aux) return false;
    aux->i[0] = sel;
    aux->last_attacks = u->stat_attacks;
    aux->last_taken = u->stat_taken;
    aux->last_deploy_seq = -1;
    aux->f[8] = -1e9;
    aux->f[9] = -1e9;

    bool mod_x = oc_has_mod(ctx, "uniequip_002_thorns", 1);
    bool mod_x2 = oc_has_mod(ctx, "uniequip_002_thorns", 2);
    bool mod_d = oc_has_mod(ctx, "uniequip_003_thorns", 1);
    bool mod_d2 = oc_has_mod(ctx, "uniequip_003_thorns", 2);

    aux->f[0] = sh_kit_talent_bb(u, 0, "damage[normal]", 140.0);
    aux->f[1] = sh_kit_talent_bb(u, 0, "damage[ranged]", 280.0);
    aux->f[2] = sh_kit_talent_bb(u, 0, "duration", 3.0);
    aux->f[3] = sh_kit_talent_bb(u, 1, "hp_recovery_per_sec_by_max_hp_ratio", 0.04);
    aux->f[4] = sh_kit_talent_bb(u, 0, "ep_break_multi", mod_d2 ? 2.5 : 0.0);
    aux->f[5] = sh_kit_trait_bb(u, "atk_scale", 0.80);
    aux->f[6] = sh_kit_trait_bb(u, "ep_damage_ratio", mod_d ? 0.10 : 0.0);
    aux->f[7] = sh_kit_talent_bb(u, 1, "delay", 2.0);
    aux->i[2] = (int32_t)floor(sh_kit_talent_bb(u, 0, "max_cnt", mod_x2 ? 4.0 : 1.0));
    aux->i[3] = (aux->f[4] > 0.0) ? 0 : 1; /* spikes poison unless LOR-D stage 2+ */

    double lor_x = sh_kit_trait_bb(u, "atk_scale_m", mod_x ? 0.10 : 0.0);
    if (lor_x > 0.0) sh_kit_install_lord_arts_addition(ctx->rt, u->slot, lor_x);

    oc_hook(ctx, SH_HOOK_DAMAGED, thorns_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_TICK, thorns_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.00);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 30.0), oc_init_sp(u, 15.0), oc_dur(u, 30.0), &sb,
            NULL, NULL, NULL, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.60);
        sb.def_pct = sh_kit_bb(u, "def", 0.80);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SKILL_RANGE, SH_SP_TIME,
            oc_sp_cost(u, 25.0), oc_init_sp(u, 12.0), oc_dur(u, 40.0), &sb,
            thorns_s2_start, thorns_s2_end, NULL, NULL);
        oc_set_trigger_grid(sk, OC_GRID_3_1, 10);
    } else {
        ShSkillRuntime *sk = sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_ATTACK,
            oc_sp_cost(u, 15.0), oc_init_sp(u, 0.0), 0.0, NULL,
            thorns_s3_start, thorns_s3_end, thorns_s3_tick, NULL);
        oc_set_trigger_grid(sk, OC_GRID_3_3, 12);
    }
    return true;
}

/* =========================================================================
 * 16/26. Thumpy (char_4235_thumpy) — op-thumpy.js
 * Primal Protector Defender (block 3, melee physical, Erosion element).
 * PRP-X: x1.15 elem dealt while blocking; T2 also +ATK flat per stack.
 * T1: Elem taken x0.80; physical HP dmg deals 12% ATK Erosion (or -1.2s burst cd).
 * T2: Marks damaged enemies; marked Erosion burst -> +DEF (+ATK) stack + barrier.
 * S1: Duration +ATK/+DEF, hits all blocked, pushes radially.
 * S2: Duration +ATK/+DEF, sprays glue on own+4 ground tiles; every 0.7s sluggish
 *     + phys dmg; other ops' phys dmg on glue adds Erosion from Thumpy.
 * S3: Duration +ATK/+DEF/+block, hits all blocked, 4-tile conveyor pulls unblocked
 *     ground enemies toward her (0.8/30*20 tiles/s), every 1s phys dmg; Erosion
 *     burst there permanently reduces DEF (-30).
 * ========================================================================= */

static void thumpy_t1_proc(ShBattle *b, ShUnit *u, OcUnitAux *aux, int32_t eslot) {
    if (!oc_valid_slot(b, eslot) || !b->units[eslot].alive || b->units[eslot].side != SH_SIDE_ENEMY) return;
    ShUnit *e = &b->units[eslot];
    /* Mark for T2 */
    bool found = false;
    for (int32_t i = 0; i < aux->mark_count; i++) {
        if (aux->marks[i].enemy_id == e->id) { found = true; break; }
    }
    if (!found && aux->mark_count < OC_MARK_CAP) aux->marks[aux->mark_count++].enemy_id = e->id;

    ShBuff *eb = oc_find_status_buff_mut(b, e, SH_STATUS_EROSION_BURST);
    if (eb) {
        if (aux->f[2] > 0.0) {
            eb->time_left -= aux->f[2];
            if (eb->time_left < 0.0) eb->time_left = 0.0;
        }
        return;
    }
    if (aux->f[1] > 0.0) {
        sh_kit_deal_elem(b, u->slot, eslot, SH_ELEM_EROSION,
                         sh_unit_stats_fast(b, u)->atk * aux->f[1], 0.0, SH_DMG_ELEMENTAL, NULL);
    }
}

static bool thumpy_has_tile(const OcUnitAux *aux, int32_t k) {
    for (int32_t i = 0; i < aux->tile_count; i++) {
        if (aux->tile_keys[i] == k) return true;
    }
    return false;
}

static void thumpy_on_elem_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    if (hc->target_slot == slot && aux->f[0] != 1.0) hc->mul *= aux->f[0];
    if (hc->source_slot == slot && aux->f[7] > 1.0 && u->blocking_count > 0) hc->mul *= aux->f[7];
}

static void thumpy_on_elem_burst(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->elem_id != SH_ELEM_EROSION || !oc_valid_slot(b, slot) || !oc_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt || !sh_kit_unit_up(u) || e->side != SH_SIDE_ENEMY) return;

    /* T2 marked check */
    bool marked = false;
    for (int32_t i = 0; i < aux->mark_count; i++) {
        if (aux->marks[i].enemy_id == e->id) { marked = true; break; }
    }
    if (marked) {
        if (aux->f[3] > 0.0 || aux->f[4] > 0.0) {
            ShKitBuffSpec sb = {0};
            sb.def_flat = aux->f[3];
            sb.atk_flat = aux->f[4];
            sb.stacks = 1;
            sb.max_stacks = aux->i[2] > 0 ? aux->i[2] : 5;
            sb.refresh = SH_REFRESH_STACK;
            sh_kit_add_buff(b, slot, slot, "talent:thumpy:sole", &sb);
        }
        if (aux->f[5] > 0.0) {
            double max_sh = aux->f[6] * sh_unit_stats_fast(b, u)->max_hp;
            ShBuff *cur = oc_find_buff_mut(b, u, "talent:thumpy:barrier");
            if (cur) {
                cur->shield = fmin(max_sh, cur->shield + aux->f[5]);
                sh_unit_mark_dirty(u);
            } else {
                sh_kit_add_shield(b, slot, slot, "talent:thumpy:barrier", fmin(max_sh, aux->f[5]), INFINITY, 0u);
            }
        }
    }

    /* S3 belt permanent DEF shred on erosion burst */
    if (aux->i[0] == 3 && sh_kit_skill_active(rt, slot) && aux->f[9] != 0.0) {
        int32_t ek = sh_js_round_i32(e->y) * SH_COLS + sh_js_round_i32(e->x);
        if (e->blocked_by == slot || (!sh_unit_is_flying_fast(b, e) && thumpy_has_tile(aux, ek))) {
            ShKitBuffSpec bd = {0};
            bd.def_flat = aux->f[9];
            bd.stacks = 1;
            bd.max_stacks = 99;
            bd.refresh = SH_REFRESH_STACK;
            sh_kit_add_buff(b, hc->target_slot, slot, "skill:thumpy:beltBreak", &bd);
        }
    }
}

static void thumpy_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot) || !oc_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt || !sh_kit_unit_up(u)) return;
    if (hc->dmg_type != SH_DMG_PHYS || !(hc->amount > 0.0)) return;
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY) return;

    if (hc->source_slot == slot) {
        thumpy_t1_proc(b, u, aux, hc->target_slot);
        if (aux->i[0] == 1 && sh_kit_skill_active(rt, slot) && e->alive) {
            sh_kit_push_from(b, slot, hc->target_slot, u->x, u->y,
                             (int32_t)lround(sh_kit_bb(u, "attack@force", 0.0)), false, false);
        }
    } else if (aux->i[0] == 2 && sh_kit_skill_active(rt, slot) && aux->f[8] > 0.0 &&
               oc_valid_slot(b, hc->source_slot) && b->units[hc->source_slot].side == SH_SIDE_ALLY &&
               b->units[hc->source_slot].kind == SH_KIND_OP && !sh_unit_is_flying_fast(b, e)) {
        int32_t ek = sh_js_round_i32(e->y) * SH_COLS + sh_js_round_i32(e->x);
        if (thumpy_has_tile(aux, ek)) {
            sh_kit_deal_elem(b, slot, hc->target_slot, SH_ELEM_EROSION,
                             sh_unit_stats_fast(b, u)->atk * aux->f[8], 0.0, SH_DMG_ELEMENTAL, NULL);
        }
    }
}

static void thumpy_on_death(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !oc_valid_slot(b, slot)) return;
    OcUnitAux *aux = oc_aux_get(b, &b->units[slot], false);
    if (aux) aux->mark_count = 0;
}

static void thumpy_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (aux && aux->last_deploy_seq != u->deploy_seq) {
        aux->last_deploy_seq = u->deploy_seq;
        aux->mark_count = 0;
    }
}

static void thumpy_glue_pulse(ShBattle *b, ShUnit *u, OcUnitAux *aux) {
    double slug = sh_kit_bb(u, "sluggish", 1.5);
    double sc = sh_kit_bb(u, "atk_scale", 1.15);
    ShKitDmgOpts opts;
    sh_kit_dmg_opts_default(&opts, SH_DMG_PHYS, sc);
    opts.is_skill = true;
    opts.ignore_select = true;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t es = b->enemy_slots[i];
        if (!oc_valid_slot(b, es)) continue;
        ShUnit *e = &b->units[es];
        if (!e->alive || e->hidden || sh_unit_is_flying_fast(b, e)) continue;
        uint64_t fl = sh_unit_stats_fast(b, e)->flags;
        if (fl & (SH_FLAG_STEALTH | SH_FLAG_INVULNERABLE)) continue;
        int32_t ek = sh_js_round_i32(e->y) * SH_COLS + sh_js_round_i32(e->x);
        if (!thumpy_has_tile(aux, ek)) continue;
        sh_kit_apply_status(b, es, u->slot, SH_STATUS_SLUGGISH, slug, 0.0);
        if (e->alive) sh_kit_deal_damage(b, u->slot, es, &opts);
    }
}

static void thumpy_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    oc_save_profile(b, u);
    oc_sync_hit_all_blocked(b, u);
}

static void thumpy_s1_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)dt; (void)ud;
    oc_sync_hit_all_blocked(b, u);
}

static void thumpy_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    oc_restore_profile(b, u);
}

static void thumpy_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    const ShGrid *g = sh_battle_grid_ro(b);
    aux->tile_count = 0;
    if (!g) return;

    int32_t max_cnt = (int32_t)lround(sh_kit_bb(u, "max_cnt", 5.0)) - 1;
    if (max_cnt < 0) max_cnt = 0;
    if (max_cnt > 16) max_cnt = 16;

    int32_t lr_list[20], lc_list[20];
    bool spread[20];
    int32_t list_n = 0;
    if (sh_grid_ground_passable(g, u->tile_r, u->tile_c, false) && aux->tile_count < OC_TILE_CAP) {
        aux->tile_keys[aux->tile_count++] = u->tile_r * SH_COLS + u->tile_c;
    }

    int32_t fr = 0, fc = 0;
    sh_rotate_offset(0, 1, (ShDir)u->dir, &fr, &fc);
    bool front_ok = sh_grid_ground_passable(g, u->tile_r + fr, u->tile_c + fc, false);
    static const int32_t k_front_dirs[4][2] = {{0, 1}, {-1, 1}, {1, 1}, {0, 2}};
    static const int32_t k_side_dirs[2][2] = {{1, 0}, {-1, 0}};
    static const int32_t k_spread_dirs[3][2] = {{-1, 0}, {1, 0}, {0, 1}};

    const int32_t (*init_dirs)[2] = front_ok ? k_front_dirs : k_side_dirs;
    int32_t init_n = front_ok ? 4 : 2;
    for (int32_t i = 0; i < init_n && list_n < max_cnt; i++) {
        int32_t lr = init_dirs[i][0], lc = init_dirs[i][1];
        int32_t rr = 0, cc = 0;
        sh_rotate_offset(lr, lc, (ShDir)u->dir, &rr, &cc);
        int32_t r = u->tile_r + rr, c = u->tile_c + cc;
        int32_t k = r * SH_COLS + c;
        if (!sh_grid_ground_passable(g, r, c, false) || thumpy_has_tile(aux, k)) continue;
        if (aux->tile_count < OC_TILE_CAP) aux->tile_keys[aux->tile_count++] = k;
        lr_list[list_n] = lr;
        lc_list[list_n] = lc;
        spread[list_n] = false;
        list_n++;
    }
    while (list_n < max_cnt) {
        int32_t at = -1;
        for (int32_t i = list_n - 1; i >= 0; i--) {
            if (!spread[i]) { at = i; break; }
        }
        if (at < 0) break;
        spread[at] = true;
        for (int32_t d = 0; d < 3 && list_n < max_cnt; d++) {
            int32_t lr = lr_list[at] + k_spread_dirs[d][0];
            int32_t lc = lc_list[at] + k_spread_dirs[d][1];
            int32_t rr = 0, cc = 0;
            sh_rotate_offset(lr, lc, (ShDir)u->dir, &rr, &cc);
            int32_t r = u->tile_r + rr, c = u->tile_c + cc;
            int32_t k = r * SH_COLS + c;
            if (!sh_grid_ground_passable(g, r, c, false) || thumpy_has_tile(aux, k)) continue;
            if (aux->tile_count < OC_TILE_CAP) aux->tile_keys[aux->tile_count++] = k;
            lr_list[list_n] = lr;
            lc_list[list_n] = lc;
            spread[list_n] = false;
            list_n++;
        }
    }
    aux->f[10] = 0.0;
    thumpy_glue_pulse(b, u, aux);
}

static void thumpy_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    double iv = sh_kit_bb(u, "interval", 0.7);
    if (iv < 0.05) iv = 0.05;
    aux->f[10] += dt;
    if (aux->f[10] + 1e-9 >= iv) {
        aux->f[10] -= iv;
        thumpy_glue_pulse(b, u, aux);
    }
}

static void thumpy_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (aux) aux->tile_count = 0;
}

static void thumpy_belt_pulse(ShBattle *b, ShUnit *u, OcUnitAux *aux) {
    ShKitDmgOpts opts;
    sh_kit_dmg_opts_default(&opts, SH_DMG_PHYS, sh_kit_bb(u, "atk_scale", 1.30));
    opts.is_skill = true;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t es = b->enemy_slots[i];
        if (!oc_valid_slot(b, es)) continue;
        ShUnit *e = &b->units[es];
        if (!e->alive || e->hidden) continue;
        int32_t ek = sh_js_round_i32(e->y) * SH_COLS + sh_js_round_i32(e->x);
        if (e->blocked_by == u->slot ||
            (sh_kit_can_target_enemy(b, u, e, false, true, false) && thumpy_has_tile(aux, ek))) {
            sh_kit_deal_damage(b, u->slot, es, &opts);
        }
    }
}

static void thumpy_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    oc_save_profile(b, u);
    oc_sync_hit_all_blocked(b, u);
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    const ShGrid *g = sh_battle_grid_ro(b);
    int32_t dr = 0, dc = 0;
    sh_dir_vec((ShDir)u->dir, &dr, &dc);
    aux->tile_count = 0;
    for (int32_t k = 0; k <= 4; k++) {
        int32_t r = u->tile_r + dr * k, c = u->tile_c + dc * k;
        if (g && sh_grid_in_rect(g, r, c) && aux->tile_count < OC_TILE_CAP) {
            aux->tile_keys[aux->tile_count++] = r * SH_COLS + c;
        }
    }
    aux->f[10] = 0.0;
    thumpy_belt_pulse(b, u, aux);
}

static void thumpy_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    oc_sync_hit_all_blocked(b, u);
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    const ShGrid *g = sh_battle_grid_ro(b);
    int32_t dr = 0, dc = 0;
    sh_dir_vec((ShDir)u->dir, &dr, &dc);
    double rate = sh_kit_bb(u, "conveyor_speed", 0.8) / 30.0 * 20.0;
    double step = rate * dt;
    double mass_cap = sh_kit_bb(u, "mass_level", 4.0);
    if (step > 0.0 && g) {
        for (int32_t i = 0; i < b->enemy_count; i++) {
            int32_t es = b->enemy_slots[i];
            if (!oc_valid_slot(b, es)) continue;
            ShUnit *e = &b->units[es];
            if (!e->alive || e->hidden || e->blocked_by >= 0 || sh_unit_is_flying_fast(b, e)) continue;
            const ShUnitStats *es_st = sh_unit_stats_fast(b, e);
            if ((es_st->flags & SH_FLAG_SELF_BOUND) || es_st->mass_level > mass_cap) continue;
            int32_t ek = sh_js_round_i32(e->y) * SH_COLS + sh_js_round_i32(e->x);
            if (ek == u->tile_r * SH_COLS + u->tile_c || !thumpy_has_tile(aux, ek)) continue;
            double nx = e->x - (double)dc * step;
            double ny = e->y - (double)dr * step;
            if (sh_grid_ground_passable(g, sh_js_round_i32(ny), sh_js_round_i32(nx), false)) {
                e->x = nx;
                e->y = ny;
                if (e->route_idx >= 0 && b->routes) {
                    b->routes[e->route_idx].plan_valid = false;
                    e->fast_walk_ready = false;
                }
            }
        }
    }
    double iv = sh_kit_bb(u, "interval", 1.0);
    if (iv < 0.05) iv = 0.05;
    aux->f[10] += dt;
    if (aux->f[10] + 1e-9 >= iv) {
        aux->f[10] -= iv;
        thumpy_belt_pulse(b, u, aux);
    }
}

static void thumpy_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    oc_restore_profile(b, u);
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (aux) aux->tile_count = 0;
}

static bool kit_char_4235_thumpy(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = oc_sel_skill(ctx, "skchr_thumpy_1", "skchr_thumpy_2", "skchr_thumpy_3", 3);
    OcUnitAux *aux = oc_aux_get(b, u, true);
    if (!aux) return false;
    aux->i[0] = sel;
    aux->last_attacks = u->stat_attacks;

    bool mod_x = oc_has_mod(ctx, "uniequip_002_thumpy", 1);
    bool mod_x3 = oc_has_mod(ctx, "uniequip_002_thumpy", 3);

    aux->f[0] = sh_kit_talent_bb(u, 0, "ep_damage_scale", 0.80);
    aux->f[1] = sh_kit_talent_bb(u, 0, "ep_damage_ratio[trigger]", 0.12);
    aux->f[2] = sh_kit_talent_bb(u, 0, "duration_dec", 1.2);
    aux->f[3] = sh_kit_talent_bb(u, 1, "def", 60.0);
    aux->f[4] = sh_kit_talent_bb(u, 1, "atk", mod_x3 ? 50.0 : 0.0);
    aux->f[5] = sh_kit_talent_bb(u, 1, "shield_value", 600.0);
    aux->f[6] = sh_kit_talent_bb(u, 1, "scale", 3.0);
    aux->f[7] = sh_kit_trait_bb(u, "ep_damage_scale", mod_x ? 1.15 : 1.0);
    aux->f[8] = sh_kit_bb(u, "ep_damage_ratio[damage]", 0.12);
    aux->f[9] = sh_kit_bb(u, "thumpy[ep_break_water].def", -30.0);
    aux->i[2] = (int32_t)floor(sh_kit_talent_bb(u, 1, "max_stack_cnt", 5.0));

    oc_hook(ctx, SH_HOOK_ELEMENT_HIT, thumpy_on_elem_hit, (void *)(intptr_t)u->slot, 20, false);
    oc_hook(ctx, SH_HOOK_ELEMENT_BURST, thumpy_on_elem_burst, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_DAMAGED, thumpy_on_damaged, (void *)(intptr_t)u->slot, -10, false);
    oc_hook(ctx, SH_HOOK_DEATH, thumpy_on_death, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_TICK, thumpy_on_tick, (void *)(intptr_t)u->slot, 0, false);

    static const int32_t k_thumpy_s2_trig[10] = { 0, 0, 0, 1, 1, 1, -1, 1, 0, 2 };
    static const int32_t k_thumpy_s3_trig[10] = { 0, 0, 0, 1, 0, 2, 0, 3, 0, 4 };
    ShKitBuffSpec sb = {0};
    sb.atk_pct = sh_kit_bb(u, "atk", 0.70);
    sb.def_pct = sh_kit_bb(u, "def", 0.70);
    if (sel == 1) {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 25.0), oc_init_sp(u, 10.0), oc_dur(u, 20.0), &sb,
            thumpy_s1_start, thumpy_s1_end, thumpy_s1_tick, NULL);
    } else if (sel == 2) {
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            oc_sp_cost(u, 30.0), oc_init_sp(u, 15.0), oc_dur(u, 20.0), &sb,
            thumpy_s2_start, thumpy_s2_end, thumpy_s2_tick, NULL);
        oc_set_trigger_grid(sk, k_thumpy_s2_trig, 5);
    } else {
        sb.block_cnt = sh_kit_bb(u, "block_cnt", 1.0);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            oc_sp_cost(u, 45.0), oc_init_sp(u, 25.0), oc_dur(u, 25.0), &sb,
            thumpy_s3_start, thumpy_s3_end, thumpy_s3_tick, NULL);
        oc_set_trigger_grid(sk, k_thumpy_s3_trig, 5);
    }
    return true;
}

/* =========================================================================
 * 17/26. Tocka (char_4244_tocka) — op-tocka.js
 * Support Ranger (ranged physical, trigger effects, no module).
 * T1: When her trigger effect fires: +2 SP + heals lowest-HP% op in range 100% ATK.
 * T2: Placing trigger arms next attack: AoE splash (r=1.3) + 20% weaken + 80% ATK/s
 *     arts DoT for 8s.
 * S1: Auto (when legal op in range), places trigger on up to 2 ops (lowest HP%):
 *     when holder takes damage, grants decaying barrier (160% Tocka ATK over 10s)
 *     + stuns attacker 3s.
 * S2: Auto, places trigger on latest-deployed other op with idle non-passive skill:
 *     when castable/starts, grants +25 ASPD for 15s and removes manual cooldown.
 * S3: Duration 20s, +ASPD, 2 targets x atk_scale + stun; fires existing S3 trigger
 *     or places on highest-SP-ratio other op; holder gains +1 SP/s during S3;
 *     when holder starts skill, both get decaying +70% ATK over 15s and trigger
 *     transfers to highest-SP-ratio other op in range.
 * ========================================================================= */

static void tocka_place_trig(ShBattle *b, ShUnit *tocka, int32_t holder_slot, int32_t kind, bool applied) {
    if (!b || !tocka || !oc_valid_slot(b, holder_slot) || !sh_kit_unit_up(&b->units[holder_slot])) return;
    int32_t free_idx = -1;
    for (int32_t i = 0; i < OC_TRIG_CAP; i++) {
        OcTockaTrig *tr = &g_oc_tocka_trigs[i];
        if (tr->active) {
            if (tr->battle == b && tr->tocka_slot == tocka->slot && tr->tocka_id == tocka->id &&
                tr->holder_slot == holder_slot && tr->kind == kind) {
                return;
            }
        } else if (free_idx < 0) {
            free_idx = i;
        }
    }
    if (free_idx < 0) return;
    OcTockaTrig *tr = &g_oc_tocka_trigs[free_idx];
    memset(tr, 0, sizeof(*tr));
    tr->active = true;
    tr->battle = b;
    tr->tocka_slot = tocka->slot;
    tr->tocka_id = tocka->id;
    tr->holder_slot = holder_slot;
    tr->holder_id = b->units[holder_slot].id;
    tr->kind = kind;
    tr->last_holder_taken = b->units[holder_slot].stat_taken;

    if (applied && sh_kit_unit_up(tocka)) {
        OcUnitAux *aux = oc_aux_get(b, tocka, false);
        if (aux) aux->bits |= 1u; /* T2 Snow armed */
    }
}

static int32_t tocka_pick_s3_target(ShBattle *b, ShUnit *tocka, int32_t exclude_slot) {
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, tocka->slot, NULL, 0, true, true, allies, SH_MAX_ALLIES);
    int32_t best = -1;
    double best_r = -1.0;
    for (int32_t i = 0; i < an; i++) {
        int32_t as = allies[i];
        if (as == exclude_slot) continue;
        double r = 0.0;
        ShSkillRuntime *sk = rt ? sh_kit_skill_rt(rt, as) : NULL;
        if (sk && sk->kind != SH_SK_PASSIVE && sk->sp_cost > 0.0) {
            double cap = (double)(sk->max_charges > 0 ? sk->max_charges : 1) * sk->sp_cost;
            r = sh_skill_rt_sp_total(sk, b, &b->units[as]) / cap;
        }
        if (best < 0 || r > best_r + 1e-9) {
            best_r = r;
            best = as;
        }
    }
    return best;
}

static void tocka_fire_trig(ShBattle *b, OcTockaTrig *tr, int32_t attacker_slot) {
    if (!b || !tr || !tr->active) return;
    tr->active = false;
    if (!oc_valid_slot(b, tr->holder_slot) || b->units[tr->holder_slot].id != tr->holder_id) return;
    if (!oc_valid_slot(b, tr->tocka_slot) || b->units[tr->tocka_slot].id != tr->tocka_id) return;
    ShUnit *tocka = &b->units[tr->tocka_slot];
    ShUnit *holder = &b->units[tr->holder_slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!sh_kit_unit_up(holder) || !rt) return;

    if (tr->kind == 1) {
        double sh = sh_unit_stats_fast(b, tocka)->atk * sh_kit_bb(tocka, "shield_atk_scale", 1.60);
        double dur = sh_kit_bb(tocka, "shield_time", 10.0);
        ShBuff *old = oc_find_buff_mut(b, holder, "tocka:s1:barrier");
        double total = old ? fmax(sh, old->shield) : sh;
        sh_kit_add_shield(b, holder->slot, tocka->slot, "tocka:s1:barrier", total, dur, 0u);
        if (oc_valid_slot(b, attacker_slot) && b->units[attacker_slot].side == SH_SIDE_ENEMY &&
            b->units[attacker_slot].alive) {
            sh_kit_apply_status(b, attacker_slot, tocka->slot, SH_STATUS_STUN,
                                sh_kit_bb(tocka, "stun", 3.0), 0.0);
        }
    } else if (tr->kind == 2) {
        double dur = sh_kit_bb(tocka, "buff_duration", 15.0);
        ShKitBuffSpec ab = {0};
        ab.aspd = sh_kit_bb(tocka, "attack_speed", 25.0);
        sh_kit_add_timed_buff(b, holder->slot, tocka->slot, "tocka:s2:aspd", dur, &ab);
        ShSkillRuntime *hsk = sh_kit_skill_rt(rt, holder->slot);
        if (hsk) hsk->manual = false;
    } else if (tr->kind == 3) {
        double init_atk = sh_kit_bb(tocka, "bonus_init_atk", 0.70);
        double dur = sh_kit_bb(tocka, "bonus_duration", 15.0);
        ShKitBuffSpec ab = {0};
        ab.atk_pct = init_atk;
        sh_kit_add_timed_buff(b, holder->slot, tocka->slot, "tocka:s3:atk", dur, &ab);
        if (sh_kit_unit_up(tocka)) {
            sh_kit_add_timed_buff(b, tocka->slot, tocka->slot, "tocka:s3:atk", dur, &ab);
            int32_t next = tocka_pick_s3_target(b, tocka, holder->slot);
            if (next >= 0) tocka_place_trig(b, tocka, next, 3, false);
        }
    }

    /* T1 Night: +sp SP and heal lowest-HP% ally op in range */
    if (sh_kit_unit_up(tocka)) {
        double sp = sh_kit_talent_bb(tocka, 0, "sp", 2.0);
        double hs = sh_kit_talent_bb(tocka, 0, "heal_scale", 1.0);
        if (sp > 0.0) sh_kit_grant_sp(rt, tocka->slot, sp, SH_SP_REASON_GRANT);
        if (hs > 0.0) {
            sh_kit_heal_lowest(b, tocka->slot, 0.0, true, 1,
                               sh_unit_stats_fast(b, tocka)->atk * hs,
                               false, 0.0, false, 1.0, NULL, NULL);
        }
    }
}

static void tocka_on_skill_start(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)ud;
    if (!b || !hc || !oc_valid_slot(b, hc->unit_slot)) return;
    for (int32_t i = 0; i < OC_TRIG_CAP; i++) {
        OcTockaTrig *tr = &g_oc_tocka_trigs[i];
        if (tr->active && tr->battle == b && tr->holder_slot == hc->unit_slot &&
            (tr->kind == 2 || tr->kind == 3)) {
            tocka_fire_trig(b, tr, -1);
        }
    }
}

static void tocka_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)ud;
    if (!b || !hc || hc->dmg_type == SH_DMG_ELEMENTAL || !oc_valid_slot(b, hc->target_slot)) return;
    for (int32_t i = 0; i < OC_TRIG_CAP; i++) {
        OcTockaTrig *tr = &g_oc_tocka_trigs[i];
        if (tr->active && tr->battle == b && tr->holder_slot == hc->target_slot && tr->kind == 1) {
            tocka_fire_trig(b, tr, hc->source_slot);
        }
    }
}

static void tocka_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt) return;
    double dt = hc->dt > 0.0 ? hc->dt : SH_TICK;

    /* Tick active Tocka triggers */
    for (int32_t i = 0; i < OC_TRIG_CAP; i++) {
        OcTockaTrig *tr = &g_oc_tocka_trigs[i];
        if (!tr->active || tr->battle != b || tr->tocka_slot != slot) continue;
        if (!oc_valid_slot(b, tr->holder_slot) || b->units[tr->holder_slot].id != tr->holder_id ||
            !sh_kit_unit_up(&b->units[tr->holder_slot])) {
            tr->active = false;
            continue;
        }
        ShUnit *h = &b->units[tr->holder_slot];
        if (tr->kind == 1 && h->stat_taken > tr->last_holder_taken + 1e-9) {
            tr->last_holder_taken = h->stat_taken;
            tocka_fire_trig(b, tr, -1);
            continue;
        }
        if (tr->kind == 2) {
            tr->poll_acc += dt;
            if (tr->poll_acc + 1e-9 >= 0.2) {
                tr->poll_acc = 0.0;
                ShSkillRuntime *hsk = sh_kit_skill_rt(rt, h->slot);
                if (hsk && hsk->kind != SH_SK_PASSIVE && !hsk->active &&
                    hsk->sp >= hsk->sp_cost - 1e-9 && oc_can_act(b, h)) {
                    tocka_fire_trig(b, tr, -1);
                }
            }
        }
    }

    if (!sh_kit_unit_up(u)) return;

    /* T2 Snow armed burst on next attack */
    if (u->stat_attacks > aux->last_attacks) {
        aux->last_attacks = u->stat_attacks;
        int32_t tgt = oc_primary_enemy(b, u, true, false);
        bool s3_on = (aux->i[0] == 3 && sh_kit_skill_active(rt, slot));
        if (s3_on && tgt >= 0) {
            sh_kit_apply_status(b, tgt, slot, SH_STATUS_STUN, sh_kit_bb(u, "attack@stun", 0.5), 0.0);
        }
        if ((aux->bits & 1u) && tgt >= 0) {
            aux->bits &= ~1u;
            double rad = sh_kit_talent_bb(u, 1, "attack@projectile_range", 1.3);
            double wv = fabs(sh_kit_talent_bb(u, 1, "attack@t2_atk", 0.20));
            double wd = sh_kit_talent_bb(u, 1, "attack@t2_buff_duration", 8.0);
            double dot_sc = sh_kit_talent_bb(u, 1, "attack@t2_magic_atk_scale", 0.80);
            int32_t foes[SH_MAX_ENEMIES];
            int32_t fn = sh_kit_enemies_in_radius(b, slot, b->units[tgt].x, b->units[tgt].y,
                                                  rad, true, false, false, foes, SH_MAX_ENEMIES);
            ShKitDmgOpts opts;
            sh_kit_dmg_opts_default(&opts, SH_DMG_PHYS, s3_on ? sh_kit_bb(u, "attack@atk_scale", 1.20) : 1.0);
            opts.is_attack = true;
            opts.is_splash = true;
            for (int32_t i = 0; i < fn; i++) {
                if (foes[i] != tgt) sh_kit_deal_damage(b, slot, foes[i], &opts);
                if (b->units[foes[i]].alive) {
                    if (wv > 0.0 && wd > 0.0) sh_kit_apply_status(b, foes[i], slot, SH_STATUS_WEAKEN, wd, wv);
                    if (dot_sc > 0.0 && wd > 0.0) {
                        OcDotEntry *d = oc_dot_add(rt, b, b->hooks, slot, foes[i],
                                                   sh_key_hash("tocka:snow"), true, 1, wd, 1.0);
                        if (d) {
                            d->amount = sh_unit_stats_fast(b, u)->atk * dot_sc;
                            d->dmg_type = SH_DMG_ARTS;
                        }
                    }
                    if (s3_on && foes[i] != tgt) {
                        sh_kit_apply_status(b, foes[i], slot, SH_STATUS_STUN, sh_kit_bb(u, "attack@stun", 0.5), 0.0);
                    }
                }
            }
        }
    }
}

static void tocka_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    int32_t max_t = (int32_t)floor(sh_kit_bb(u, "max_target", 2.0));
    if (max_t < 1) max_t = 2;
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, true, allies, SH_MAX_ALLIES);
    sh_kit_sort_targets(b, u->slot, allies, an, SH_SORT_LOWEST_HP_RATIO);
    int32_t take = an < max_t ? an : max_t;
    for (int32_t i = 0; i < take; i++) {
        tocka_place_trig(b, u, allies[i], 1, true);
    }
}

static void tocka_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    int32_t best = -1;
    int32_t best_seq = -1;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t as = b->ally_slots[i];
        if (as == u->slot || !oc_valid_slot(b, as) || b->units[as].kind != SH_KIND_OP ||
            !sh_kit_unit_up(&b->units[as])) continue;
        if (b->units[as].aggro_seq > best_seq) {
            best_seq = b->units[as].aggro_seq;
            best = as;
        }
    }
    if (best >= 0) tocka_place_trig(b, u, best, 2, true);
}

static void tocka_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    oc_save_profile(b, u);
    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) {
        int32_t mt = (int32_t)floor(sh_kit_bb(u, "attack@max_target", 2.0));
        p->max_targets = mt > 1 ? mt : 2;
        p->dmg_mul = sh_kit_bb(u, "attack@atk_scale", 1.20);
    }
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (aux) aux->f[8] = 0.0;
    for (int32_t i = 0; i < OC_TRIG_CAP; i++) {
        OcTockaTrig *tr = &g_oc_tocka_trigs[i];
        if (tr->active && tr->battle == b && tr->tocka_slot == u->slot && tr->kind == 3) {
            tocka_fire_trig(b, tr, -1);
            return;
        }
    }
    int32_t a = tocka_pick_s3_target(b, u, -1);
    if (a >= 0) tocka_place_trig(b, u, a, 3, true);
}

static void tocka_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt) return;
    aux->f[8] += dt;
    if (aux->f[8] + 1e-9 >= 1.0) {
        aux->f[8] -= 1.0;
        double bsp = sh_kit_bb(u, "bonus_sp", 1.0);
        for (int32_t i = 0; i < OC_TRIG_CAP; i++) {
            OcTockaTrig *tr = &g_oc_tocka_trigs[i];
            if (tr->active && tr->battle == b && tr->tocka_slot == u->slot && tr->kind == 3) {
                sh_kit_grant_sp(rt, tr->holder_slot, bsp, SH_SP_REASON_GRANT);
            }
        }
    }
}

static void tocka_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    oc_restore_profile(b, u);
}

static bool kit_char_4244_tocka(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = oc_sel_skill(ctx, "skchr_tocka_1", "skchr_tocka_2", "skchr_tocka_3", 3);
    OcUnitAux *aux = oc_aux_get(b, u, true);
    if (!aux) return false;
    aux->i[0] = sel;
    aux->last_attacks = u->stat_attacks;

    if (sh_kit_once(ctx->rt, "tocka:shared")) {
        sh_hooks_on(ctx->bus, SH_HOOK_SKILL_START, tocka_on_skill_start, NULL, 0, -1, false);
        sh_hooks_on(ctx->bus, SH_HOOK_DAMAGED, tocka_on_damaged, NULL, 0, -1, false);
    }
    oc_hook(ctx, SH_HOOK_TICK, tocka_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        int32_t ch = oc_is_synthetic_arena(ctx->rt, u->slot) ? 2 : 1;
        oc_setup_charges(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            oc_sp_cost(u, 15.0), oc_init_sp(u, 5.0), ch, false,
            tocka_s1_start, NULL, NULL, NULL);
    } else if (sel == 2) {
        int32_t ch = oc_is_synthetic_arena(ctx->rt, u->slot) ? 2 : 1;
        oc_setup_charges(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            oc_sp_cost(u, 18.0), oc_init_sp(u, 8.0), ch, false,
            tocka_s2_start, NULL, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.aspd = sh_kit_bb(u, "attack_speed", 35.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 38.0), oc_init_sp(u, 22.0), oc_dur(u, 20.0), &sb,
            tocka_s3_start, tocka_s3_end, tocka_s3_tick, NULL);
    }
    return true;
}

/* =========================================================================
 * 18/26. Typhon (char_2012_typhon) — op-typhon.js
 * Besieger Sniper (priority heaviest).
 * SIE-X: x1.15 vs weight >= 3; T1 12%/stack, 10s.
 * SIE-Y: distance scaling up to +12%; T2 first 2 hits x2.30.
 * ISW-A: roguelike-only (ignored).
 * T1: Consecutive attacks stack +10% (12%) def_ignore_pct (max 5), 8s (10s).
 * T2: During skill, first 1 (2) hits per enemy x1.70 (2.30) + 3s sluggish.
 * S1: Duration 35s, +ATK, +ASPD.
 * S2: Toggle (attack SP), +ATK, 2 arrows (2 targets or 2 at 1), stun chance;
 *     1st cast lasts 35s, 2nd+ cast per deploy lasts INFINITY.
 * S3: Ammo (8), +BAT, marks heaviest enemy (r=1.3 following target); each ammo
 *     attack fires 5 arrows 0.1s apart at random enemies in mark area + stun.
 * ========================================================================= */

static int32_t typhon_s3_area_foes(ShBattle *b, int32_t slot, double mx, double my, int32_t *out, int32_t cap) {
    /* Collider radius 1.3 (center distance <= 1.3 + enemy collider radius) */
    int32_t n = 0;
    ShUnit *u = &b->units[slot];
    for (int32_t i = 0; i < b->enemy_count && n < cap; i++) {
        int32_t es = b->enemy_slots[i];
        ShUnit *e = &b->units[es];
        if (!sh_kit_can_target_enemy(b, u, e, true, false, false)) continue;
        if (sh_body_dist(e, mx, my) <= 1.3 + 1e-9) {
            out[n++] = es;
        }
    }
    return n;
}

static void typhon_s3_arrow_cb(ShBattle *b, uint32_t sched_id, int32_t fire_count, void *ud) {
    (void)sched_id; (void)fire_count;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux || !sh_kit_unit_up(u)) return;
    double mx = 0.0, my = 0.0;
    if (aux->i[4] != 0) {
        mx = aux->f[10];
        my = aux->f[11];
    } else if (aux->i[7] == u->deploy_seq) {
        mx = aux->f[12];
        my = aux->f[13];
    } else {
        return;
    }
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = typhon_s3_area_foes(b, slot, mx, my, foes, SH_MAX_ENEMIES);
    if (fn <= 0) return;
    int32_t pick = sh_kit_pick_random_target(b, foes, fn);
    if (pick < 0) return;
    double sc = sh_kit_bb(u, "attack@s3_atk_scale", 1.50);
    double stun = sh_kit_bb(u, "attack@s3_stun", 0.5);
    ShKitDmgOpts opts;
    sh_kit_dmg_opts_default(&opts, SH_DMG_PHYS, sc);
    opts.is_skill = true;
    aux->bits |= 8u; /* S3 arrow rain skips SIE-X/SIE-Y attack-only riders */
    double dealt = sh_kit_deal_damage(b, slot, pick, &opts);
    aux->bits &= ~8u;
    if (dealt > 0.0 && b->units[pick].alive && stun > 0.0) {
        sh_kit_apply_status(b, pick, slot, SH_STATUS_STUN, stun, 0.0);
    }
}

static bool typhon_fire_s3_volley(ShKitRuntime *rt, ShBattle *b, ShUnit *u, OcUnitAux *aux) {
    if (!rt || !b || !u || !aux || aux->i[4] == 0) return false;
    int32_t slot = u->slot;
    int32_t foes[SH_MAX_ENEMIES];
    if (typhon_s3_area_foes(b, slot, aux->f[10], aux->f[11], foes, SH_MAX_ENEMIES) <= 0) return false;
    /* T1 Fang stack before attack */
    if (aux->f[5] > 0.0) {
        ShKitBuffSpec fb = {0};
        fb.def_ignore_pct = aux->f[5];
        fb.stacks = 1;
        fb.max_stacks = aux->i[3] > 0 ? aux->i[3] : 5;
        fb.refresh = SH_REFRESH_STACK;
        sh_kit_add_timed_buff(b, slot, slot, "talent:typhon:fang", aux->f[6], &fb);
    }
    u->atk_cd = sh_unit_stats_fast(b, u)->interval;
    u->last_attack_at = b->time;
    u->stat_attacks++;
    aux->last_attacks = u->stat_attacks;
    ShAllyKitData *ad = sh_kit_ally_data(rt, slot);
    if (ad) ad->last_stat_attacks = u->stat_attacks;
    aux->f[12] = aux->f[10];
    aux->f[13] = aux->f[11];
    aux->i[7] = u->deploy_seq;
    int32_t hits = (int32_t)floor(sh_kit_bb(u, "attack@s3_max_hit_num", 5.0));
    if (hits < 1) hits = 5;
    if (hits > 10) hits = 10;
    typhon_s3_arrow_cb(b, 0u, 0, (void *)(intptr_t)slot);
    if (b->hooks) {
        for (int32_t k = 1; k < hits; k++) {
            sh_sched_after(b->hooks, b->time, 0.1 * (double)k, typhon_s3_arrow_cb,
                           (void *)(intptr_t)slot, slot, false);
        }
    }
    sh_kit_consume_ammo(rt, slot);
    return true;
}

static void typhon_on_before_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->cancel || hc->source_slot != slot || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt || !sh_kit_unit_up(u)) return;
    /* When S3 activates on this attack, replace the native bullet with the first arrow rain immediately */
    if (aux->i[0] == 3 && sh_kit_skill_active(rt, slot) && aux->i[4] != 0) {
        hc->cancel = true;
        typhon_fire_s3_volley(rt, b, u, aux);
        return;
    }
    /* T1 stacking DEF ignore applies BEFORE the attack hits */
    if (aux->f[5] > 0.0) {
        ShKitBuffSpec fb = {0};
        fb.def_ignore_pct = aux->f[5];
        fb.stacks = 1;
        fb.max_stacks = aux->i[3] > 0 ? aux->i[3] : 5;
        fb.refresh = SH_REFRESH_STACK;
        sh_kit_add_timed_buff(b, slot, slot, "talent:typhon:fang", aux->f[6], &fb);
    }
}

static void typhon_on_skill_change(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !oc_valid_slot(b, slot)) return;
    OcUnitAux *aux = oc_aux_get(b, &b->units[slot], false);
    if (aux) aux->mark_count = 0;
}

static void typhon_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !oc_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY) return;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt) return;

    bool s3_rain = ((aux->bits & 8u) != 0u);
    /* S3 suppresses the native attack hit (5-arrow rain deals all damage) */
    if (aux->i[0] == 3 && sh_kit_skill_active(rt, slot) && !s3_rain) {
        hc->cancel = true;
        return;
    }

    /* SIE-X heavy ATK scale (PRE-DEF, attack hits only) */
    if (!s3_rain && aux->f[0] > 1.0 && sh_unit_stats_fast(b, e)->mass_level >= aux->f[1] - 1e-9) {
        hc->amount *= aux->f[0];
    }
    /* SIE-Y distance damage multiplier (attack hits only) */
    if (!s3_rain && aux->f[2] > 0.0) {
        double d = sh_hypot_fast(e->x - u->x, e->y - u->y);
        double t = (d - aux->f[3]) / fmax(1e-6, aux->f[4] - aux->f[3]);
        if (t < 0.0) t = 0.0;
        if (t > 1.0) t = 1.0;
        hc->mul *= (1.0 + aux->f[2] * t);
    }
    /* T2 重如沼泥: first N hits per enemy during skill x atk_scale (PRE-DEF) + sluggish */
    if (sh_kit_skill_active(rt, slot) && aux->f[7] > 1.0) {
        int32_t mi = -1;
        for (int32_t i = 0; i < aux->mark_count; i++) {
            if (aux->marks[i].enemy_id == e->id) { mi = i; break; }
        }
        if (mi < 0 && aux->mark_count < OC_MARK_CAP) {
            mi = aux->mark_count++;
            aux->marks[mi].enemy_id = e->id;
            aux->marks[mi].count = 0;
        }
        if (mi >= 0 && aux->marks[mi].count < aux->i[2]) {
            aux->marks[mi].count++;
            hc->amount *= aux->f[7];
            if (aux->f[8] > 0.0 && e->alive) {
                sh_kit_apply_status(b, hc->target_slot, slot, SH_STATUS_SLUGGISH, aux->f[8], 0.0);
            }
        }
    }
}

static void typhon_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt || !sh_kit_unit_up(u)) return;

    if (aux->last_deploy_seq != u->deploy_seq) {
        aux->last_deploy_seq = u->deploy_seq;
        aux->i[1] = 0; /* S2 cast count */
        aux->mark_count = 0;
    }

    if (u->stat_attacks > aux->last_attacks) {
        int32_t da = u->stat_attacks - aux->last_attacks;
        aux->last_attacks = u->stat_attacks;
        for (int32_t k = 0; k < da; k++) {
            /* S2 double arrow & stun */
            if (aux->i[0] == 2 && sh_kit_skill_active(rt, slot)) {
                int32_t foes[4];
                int32_t fn = sh_kit_pick_n_targets(b, slot, NULL, 0, SH_SORT_HIGHEST_WEIGHT, 2, true, false, foes);
                double prob = sh_kit_bb(u, "attack@prob", 0.30);
                double stun = sh_kit_bb(u, "attack@stun", 1.0);
                if (fn == 1) {
                    /* Extra second arrow at same target when only 1 enemy in range */
                    ShKitDmgOpts opts;
                    sh_kit_dmg_opts_default(&opts, SH_DMG_PHYS, 1.0);
                    opts.is_attack = true;
                    opts.is_skill = true;
                    sh_kit_deal_damage(b, slot, foes[0], &opts);
                }
                for (int32_t j = 0; j < fn; j++) {
                    if (b->units[foes[j]].alive && prob > 0.0 && sh_rng_next(&b->rng) < prob) {
                        sh_kit_apply_status(b, foes[j], slot, SH_STATUS_STUN, stun, 0.0);
                    }
                }
            }
        }
    }
    /* Follow S3 marked enemy and fire whole-field S3 arrow rains when atk_cd ready */
    if (aux->i[4] != 0) {
        if (oc_valid_slot(b, aux->i[5]) && b->units[aux->i[5]].id == aux->i[6] &&
            b->units[aux->i[5]].alive && !b->units[aux->i[5]].hidden) {
            aux->f[10] = b->units[aux->i[5]].x;
            aux->f[11] = b->units[aux->i[5]].y;
        }
        if (aux->i[0] == 3 && sh_kit_skill_active(rt, slot) && u->atk_cd <= 0.0) {
            const ShUnitStats *us = sh_unit_stats_fast(b, u);
            if (!(us->flags & (SH_FLAG_STUN | SH_FLAG_FREEZE | SH_FLAG_SLEEP | SH_FLAG_DISARM | SH_FLAG_FEAR))) {
                typhon_fire_s3_volley(rt, b, u, aux);
            }
        }
    }
}

static void typhon_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    aux->mark_count = 0;
    aux->i[1]++;
    oc_save_profile(b, u);
    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) p->max_targets = 2;
    aux->f[9] = (aux->i[1] > 1) ? INFINITY : sh_kit_bb(u, "first_duration", oc_dur(u, 20.0));
    if (sk) sk->time_left = aux->f[9];
}

static void typhon_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)ud;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux || !isfinite(aux->f[9])) return;
    aux->f[9] -= dt;
    if (aux->f[9] <= 1e-9) sh_skill_rt_end(sk, b, u, SH_SK_END_DURATION);
}

static void typhon_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    oc_restore_profile(b, u);
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (aux) aux->mark_count = 0;
}

static void typhon_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    aux->mark_count = 0;
    int32_t out[1];
    int32_t n = sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_HIGHEST_WEIGHT, 1, true, false, out);
    aux->i[4] = 1;
    if (n > 0) {
        aux->i[5] = out[0];
        aux->i[6] = b->units[out[0]].id;
        aux->f[10] = b->units[out[0]].x;
        aux->f[11] = b->units[out[0]].y;
    } else {
        aux->i[5] = -1;
        aux->f[10] = u->x;
        aux->f[11] = u->y;
    }
    oc_save_profile(b, u);
    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) p->no_attack = true;
}

static void typhon_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    oc_restore_profile(b, u);
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (aux) {
        aux->i[4] = 0;
        aux->mark_count = 0;
    }
}

static bool kit_char_2012_typhon(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = oc_sel_skill(ctx, "skcom_quickattack[3]", "skchr_typhon_2", "skchr_typhon_3", 3);
    OcUnitAux *aux = oc_aux_get(b, u, true);
    if (!aux) return false;
    aux->i[0] = sel;
    aux->last_attacks = u->stat_attacks;
    aux->last_deploy_seq = -1;

    bool mod_x = oc_has_mod(ctx, "uniequip_002_typhon", 1);
    bool mod_x2 = oc_has_mod(ctx, "uniequip_002_typhon", 2);
    bool mod_y = oc_has_mod(ctx, "uniequip_003_typhon", 1);
    bool mod_y2 = oc_has_mod(ctx, "uniequip_003_typhon", 2);

    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) { p->priority = SH_PRIO_HEAVIEST; p->can_hit_fly = true; }

    aux->f[0] = mod_x ? sh_kit_talent_bb(u, 0, "atk_scale", 1.15) : 1.0;
    aux->f[1] = sh_kit_talent_bb(u, 0, "value", 3.0);
    aux->f[2] = mod_y ? sh_kit_trait_bb(u, "damage_scale", 0.12) : 0.0;
    aux->f[3] = sh_kit_trait_bb(u, "min_dist", 1.0);
    aux->f[4] = sh_kit_trait_bb(u, "max_dist", 4.5);
    aux->f[5] = sh_kit_talent_bb(u, 0, "def_penetrate", mod_x2 ? 0.12 : 0.10);
    aux->f[6] = sh_kit_talent_bb(u, 0, "duration", mod_x2 ? 10.0 : 8.0);
    aux->f[7] = sh_kit_talent_bb(u, 1, "atk_scale", mod_y2 ? 2.30 : 1.70);
    aux->f[8] = sh_kit_talent_bb(u, 1, "sluggish", 3.0);
    aux->i[2] = (int32_t)floor(sh_kit_talent_bb(u, 1, "max_stack_cnt", mod_y2 ? 2.0 : 1.0));
    aux->i[3] = (int32_t)floor(sh_kit_talent_bb(u, 0, "max_stack_cnt", 5.0));

    oc_hook(ctx, SH_HOOK_BEFORE_ATTACK, typhon_on_before_attack, (void *)(intptr_t)u->slot, -20, false);
    oc_hook(ctx, SH_HOOK_SKILL_START, typhon_on_skill_change, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_SKILL_END, typhon_on_skill_change, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_HIT, typhon_on_hit, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_TICK, typhon_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.45);
        sb.aspd = sh_kit_bb(u, "attack_speed", 45.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 35.0), oc_init_sp(u, 15.0), oc_dur(u, 35.0), &sb,
            NULL, NULL, NULL, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.25);
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 51.0), oc_init_sp(u, 40.0), 0.0, &sb,
            typhon_s2_start, typhon_s2_end, typhon_s2_tick, NULL);
    } else {
        int32_t ammo = (int32_t)floor(sh_kit_bb(u, "attack@s3_trigger_time", 8.0));
        ShKitBuffSpec sb = {0};
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", 1.2), oc_unit_bat(b, u, 2.4), false);
        sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 45.0), oc_init_sp(u, 30.0), ammo > 0 ? ammo : 8, &sb,
            typhon_s3_start, typhon_s3_end, NULL, NULL);
    }
    return true;
}

/* =========================================================================
 * 19/26. Veen (char_4226_veen) — op-veen.js
 * Mystic Caster (ranged arts, energy storing when idle).
 * MSC-Y: +30 ASPD while holding stored energy; T2 DoT 120/s max 4.
 * T1: 3 stored energies merge into 1 Transposed Energy (max 3 = 9 total);
 *     holding transposed -> +12% ATK, holding none -> +15 ASPD.
 * T2: Hits apply stacking arts DoT (90/120 per stack for 5s, max 3/4).
 * S1: Auto SP_FULL 18s, +ASPD.
 * S2: Duration 28s, -0.5s BAT, each released shot stacks +ATK/+ASPD until end.
 * S3: Ammo (18), +ASPD; attacking spends bullets = stored + 3*transposed,
 *     turning them into chain bounces (0.5s gap, r=1.7, bounce_atk_scale arts).
 * ========================================================================= */

typedef struct VeenBounceTask {
    bool active;
    int32_t unit_slot;
    int32_t unit_id;
    int32_t cur_slot;
    int32_t cur_id;
    double cur_x;
    double cur_y;
    int32_t left;
    double cached_atk;
    double scale;
    int32_t hit_ids[16];
    int32_t hit_n;
} VeenBounceTask;

static VeenBounceTask g_veen_bounces[64];

static uint32_t veen_war_hash(const ShUnit *u) {
    char wtag[48];
    snprintf(wtag, sizeof(wtag), "veen:war:%d", u->id);
    return sh_key_hash(wtag);
}

static bool veen_enemy_marked(const ShBattle *b, const ShUnit *u, int32_t eslot) {
    if (!b || !u || !oc_valid_slot(b, eslot)) return false;
    uint32_t kh = veen_war_hash(u);
    int32_t eid = b->units[eslot].id;
    for (int32_t i = 0; i < OC_DOT_CAP; i++) {
        const OcDotEntry *d = &g_oc_dots[i];
        if (d->active && d->battle == b && d->dst_slot == eslot && d->dst_id == eid && d->tag_hash == kh) {
            return true;
        }
    }
    return false;
}

static void veen_apply_war(ShKitRuntime *rt, ShBattle *b, ShUnit *u, OcUnitAux *aux, int32_t eslot, int32_t stacks) {
    if (!rt || !b || !u || !aux || stacks <= 0 || !oc_valid_slot(b, eslot) || !b->units[eslot].alive) return;
    uint32_t kh = veen_war_hash(u);
    for (int32_t s = 0; s < stacks; s++) {
        OcDotEntry *d = oc_dot_add(rt, b, b->hooks, u->slot, eslot, kh, true, aux->i[5], aux->f[3], 1.0);
        if (d) {
            d->amount = aux->f[4];
            d->dmg_type = SH_DMG_ARTS;
        }
    }
}

static void veen_bounce_cb(ShBattle *b, uint32_t sched_id, int32_t fire_count, void *ud) {
    (void)sched_id; (void)fire_count;
    int32_t idx = (int32_t)(intptr_t)ud;
    if (idx < 0 || idx >= 64 || !g_veen_bounces[idx].active) return;
    VeenBounceTask *bt = &g_veen_bounces[idx];
    if (!b || !oc_valid_slot(b, bt->unit_slot) || b->units[bt->unit_slot].id != bt->unit_id) {
        bt->active = false;
        return;
    }
    ShUnit *u = &b->units[bt->unit_slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt || bt->left <= 0) { bt->active = false; return; }
    if (oc_valid_slot(b, bt->cur_slot) && b->units[bt->cur_slot].id == bt->cur_id && b->units[bt->cur_slot].alive) {
        bt->cur_x = b->units[bt->cur_slot].x;
        bt->cur_y = b->units[bt->cur_slot].y;
    }
    int32_t near[SH_MAX_ENEMIES];
    int32_t nn = sh_kit_enemies_in_radius(b, u->slot, bt->cur_x, bt->cur_y, 1.7, true, false, false, near, SH_MAX_ENEMIES);
    if (nn <= 0) { bt->active = false; return; }

    /* Priority: not yet hit > != cur > any; tie-break nearest, then lowest spawn_seq */
    int32_t best = -1;
    int32_t best_tier = 99;
    double best_d = 1e30;
    for (int32_t i = 0; i < nn; i++) {
        int32_t es = near[i];
        ShUnit *e = &b->units[es];
        bool seen = false;
        for (int32_t h = 0; h < bt->hit_n; h++) {
            if (bt->hit_ids[h] == e->id) { seen = true; break; }
        }
        int32_t tier = !seen ? 0 : ((es != bt->cur_slot || e->id != bt->cur_id) ? 1 : 2);
        double d = sh_hypot_fast(e->x - bt->cur_x, e->y - bt->cur_y);
        if (tier < best_tier ||
            (tier == best_tier && (d < best_d - 1e-9 ||
             (fabs(d - best_d) <= 1e-9 && best >= 0 && e->spawn_seq < b->units[best].spawn_seq)))) {
            best_tier = tier;
            best_d = d;
            best = es;
        }
    }
    if (best < 0) { bt->active = false; return; }
    ShUnit *nxt = &b->units[best];
    if (bt->hit_n < 16) bt->hit_ids[bt->hit_n++] = nxt->id;
    bt->cur_slot = best;
    bt->cur_id = nxt->id;
    bt->cur_x = nxt->x;
    bt->cur_y = nxt->y;

    ShKitDmgOpts bopts;
    sh_kit_dmg_opts_default(&bopts, SH_DMG_ARTS, 0.0);
    bopts.flat_amount = bt->cached_atk * bt->scale * sh_unit_stats_fast(b, u)->atk_scale_mul;
    bopts.is_attack = true;
    bopts.is_skill = true;
    bopts.is_chain = true;
    sh_kit_deal_damage(b, u->slot, best, &bopts);
    veen_apply_war(rt, b, u, aux, best, 1);

    bt->left--;
    if (bt->left > 0 && b->hooks) {
        sh_sched_after(b->hooks, b->time, 0.5, veen_bounce_cb, (void *)(intptr_t)idx, u->slot, false);
    } else {
        bt->active = false;
    }
}

static void veen_schedule_bounces(ShBattle *b, ShUnit *u, int32_t from_slot, int32_t bounces, double cached_atk, double scale) {
    if (!b || !b->hooks || bounces <= 0 || !oc_valid_slot(b, from_slot)) return;
    for (int32_t k = 0; k < 64; k++) {
        if (!g_veen_bounces[k].active) {
            VeenBounceTask *bt = &g_veen_bounces[k];
            memset(bt, 0, sizeof(*bt));
            bt->active = true;
            bt->unit_slot = u->slot;
            bt->unit_id = u->id;
            bt->cur_slot = from_slot;
            bt->cur_id = b->units[from_slot].id;
            bt->cur_x = b->units[from_slot].x;
            bt->cur_y = b->units[from_slot].y;
            bt->left = bounces;
            bt->cached_atk = cached_atk;
            bt->scale = scale;
            bt->hit_ids[0] = bt->cur_id;
            bt->hit_n = 1;
            sh_sched_after(b->hooks, b->time, 0.5, veen_bounce_cb, (void *)(intptr_t)k, u->slot, false);
            return;
        }
    }
}

static void veen_s2_stack(ShKitRuntime *rt, ShBattle *b, ShUnit *u, OcUnitAux *aux, int32_t add) {
    if (!rt || aux->i[0] != 2 || !sh_kit_skill_active(rt, u->slot) || aux->i[6] <= 0) return;
    aux->i[4] += add;
    if (aux->i[4] > aux->i[6]) aux->i[4] = aux->i[6];
    ShKitBuffSpec sb = {0};
    sb.atk_pct = aux->f[5] * (double)aux->i[4];
    sb.aspd = aux->f[6] * (double)aux->i[4];
    sh_kit_add_buff(b, u->slot, u->slot, "veen:s2stack", &sb);
}

static void veen_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt || !sh_kit_unit_up(u)) return;
    double dt = hc->dt > 0.0 ? hc->dt : SH_TICK;

    if (aux->last_deploy_seq != u->deploy_seq) {
        aux->last_deploy_seq = u->deploy_seq;
        aux->i[1] = 0; /* stored */
        aux->i[2] = 0; /* transposed */
    }

    /* T2: Veen never targets enemies already bearing her own war DoT — hold fire & store energy */
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
    int32_t tgt = -1;
    for (int32_t i = 0; i < fn; i++) {
        if (!veen_enemy_marked(b, u, foes[i])) { tgt = foes[i]; break; }
    }
    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) p->no_attack = (tgt < 0);

    /* Idle energy storing every attack interval when no valid unmarked enemy in range */
    if (tgt < 0 && oc_can_act(b, u) && aux->i[2] < 3) {
        aux->f[10] += dt;
        double iv = sh_unit_stats_fast(b, u)->interval;
        if (iv < 0.2) iv = 3.0;
        if (aux->f[10] + 1e-9 >= iv) {
            aux->f[10] -= iv;
            aux->i[1]++;
            if (aux->i[1] >= 3) {
                aux->i[1] -= 3;
                aux->i[2]++;
            }
        }
    } else {
        aux->f[10] = 0.0;
    }

    /* Release volley on attack */
    if (u->stat_attacks > aux->last_attacks) {
        aux->last_attacks = u->stat_attacks;
        int32_t t = aux->i[2], s = aux->i[1];
        aux->i[2] = 0;
        aux->i[1] = 0;
        bool s3_on = (aux->i[0] == 3 && sh_kit_skill_active(rt, slot));
        int32_t hit_tgt = tgt >= 0 ? tgt : oc_primary_enemy(b, u, true, false);
        if (hit_tgt >= 0) {
            if (!s3_on) {
                ShKitDmgOpts topts, sopts;
                sh_kit_dmg_opts_default(&topts, SH_DMG_ARTS, 3.0);
                topts.is_attack = true;
                sh_kit_dmg_opts_default(&sopts, SH_DMG_ARTS, 1.0);
                sopts.is_attack = true;
                for (int32_t i = 0; i < t && b->units[hit_tgt].alive; i++) {
                    sh_kit_deal_damage(b, slot, hit_tgt, &topts);
                    veen_apply_war(rt, b, u, aux, hit_tgt, 3);
                    veen_s2_stack(rt, b, u, aux, 3);
                }
                veen_apply_war(rt, b, u, aux, hit_tgt, 1);
                veen_s2_stack(rt, b, u, aux, 1);
                for (int32_t i = 0; i < s && b->units[hit_tgt].alive; i++) {
                    sh_kit_deal_damage(b, slot, hit_tgt, &sopts);
                    veen_apply_war(rt, b, u, aux, hit_tgt, 1);
                    veen_s2_stack(rt, b, u, aux, 1);
                }
            } else {
                int32_t bounces = s + 3 * t;
                veen_apply_war(rt, b, u, aux, hit_tgt, 1);
                if (bounces > 0) {
                    veen_schedule_bounces(b, u, hit_tgt, bounces,
                                          sh_unit_stats_fast(b, u)->atk,
                                          sh_kit_bb(u, "attack@bounce_atk_scale", 1.15));
                    ShSkillRuntime *sk = sh_kit_skill_rt(rt, slot);
                    if (sk && sk->active) {
                        for (int32_t k = 0; k < bounces && sk->active; k++) {
                            sh_skill_rt_consume_ammo(sk, b, u);
                        }
                    }
                }
            }
        }
    }

    /* T1 merged/unmerged & MSC-Y stored ASPD toggles */
    if (aux->f[0] > 0.0) {
        ShKitBuffSpec mb = {0};
        mb.atk_pct = aux->f[0];
        sh_kit_hold_buff(b, slot, slot, "talent:veen:merged", aux->i[2] > 0, &mb);
    }
    if (aux->f[1] > 0.0) {
        ShKitBuffSpec ub = {0};
        ub.aspd = aux->f[1];
        sh_kit_hold_buff(b, slot, slot, "talent:veen:unmerged", aux->i[2] == 0, &ub);
    }
    if (aux->f[2] > 0.0) {
        ShKitBuffSpec sb = {0};
        sb.aspd = aux->f[2];
        sh_kit_hold_buff(b, slot, slot, "trait:veen:stored", (aux->i[1] + aux->i[2]) > 0, &sb);
    }
}

static void veen_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (aux) aux->i[4] = 0;
    sh_kit_remove_buff_tag(b, u->slot, "veen:s2stack");
}

static void veen_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (aux) aux->i[4] = 0;
    sh_kit_remove_buff_tag(b, u->slot, "veen:s2stack");
}

static void veen_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) p->dmg_mul = sh_kit_bb(u, "attack@base_atk_scale", 1.80);
}

static void veen_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) p->dmg_mul = 1.0;
}

static void veen_s3_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)b; (void)u; (void)ud;
    if (io_no_ammo) *io_no_ammo = true; /* ammo consumed proportionally to stored energies in tick */
}

static bool kit_char_4226_veen(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = oc_sel_skill(ctx, "skchr_veen_1", "skchr_veen_2", "skchr_veen_3", 3);
    OcUnitAux *aux = oc_aux_get(b, u, true);
    if (!aux) return false;
    aux->i[0] = sel;
    aux->last_attacks = u->stat_attacks;
    aux->last_deploy_seq = -1;

    bool mod_y = oc_has_mod(ctx, "uniequip_002_veen", 1);
    bool mod_y3 = oc_has_mod(ctx, "uniequip_002_veen", 3);

    aux->f[0] = sh_kit_talent_bb(u, 0, "atk", 0.12);
    aux->f[1] = sh_kit_talent_bb(u, 0, "attack_speed", 15.0);
    aux->f[2] = opc_hidden_bb(ctx->rt, u, "attack_speed", mod_y ? 30.0 : 0.0);
    aux->f[3] = sh_kit_talent_bb(u, 1, "attack@duration", 5.0);
    aux->f[4] = sh_kit_talent_bb(u, 1, "attack@value", mod_y3 ? 120.0 : 90.0);
    aux->i[5] = (int32_t)floor(sh_kit_talent_bb(u, 1, "attack@max_stack_cnt", mod_y3 ? 4.0 : 3.0));
    aux->f[5] = sh_kit_bb(u, "attack@veen_s_2_buff[stack].atk", 0.06);
    aux->f[6] = sh_kit_bb(u, "attack@veen_s_2_buff[stack].attack_speed", 5.0);
    aux->i[6] = (int32_t)floor(sh_kit_bb(u, "attack@veen_s_2_buff[stack].max_stack_cnt", 15.0));

    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) { p->dmg_type = SH_DMG_ARTS; p->can_hit_fly = true; }

    oc_hook(ctx, SH_HOOK_TICK, veen_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.aspd = sh_kit_bb(u, "attack_speed", 60.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            oc_sp_cost(u, 25.0), oc_init_sp(u, 10.0), oc_dur(u, 18.0), &sb,
            NULL, NULL, NULL, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", -0.5), oc_unit_bat(b, u, 3.0), false);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 38.0), oc_init_sp(u, 20.0), oc_dur(u, 28.0), &sb,
            veen_s2_start, veen_s2_end, NULL, NULL);
    } else {
        int32_t ammo = (int32_t)floor(sh_kit_bb(u, "attack@trigger_time", 18.0));
        ShKitBuffSpec sb = {0};
        sb.aspd = sh_kit_bb(u, "attack_speed", 30.0);
        sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 40.0), oc_init_sp(u, 25.0), ammo > 0 ? ammo : 18, &sb,
            veen_s3_start, veen_s3_end, veen_s3_atk, NULL);
    }
    return true;
}

/* =========================================================================
 * 20/26. Viviana (char_4098_vvana) — op-vvana.js
 * Arts Fighter Guard (melee arts, block 1).
 * AFT-D: +15% ATK elemental dmg vs enemies in burnBurst; stage 3 arts dmg adds 9%*f Burn.
 * AFT-Y: blocked enemies get 10% artsFragile; stage 3 T2 27% prob, max 2 layers.
 * T1: +9%*f artsDealtMul, -9%*f phys/artsTakenMul (f=2 if elite/boss in range/blocked).
 * T2: Hitting elite/boss: 20% (27%, S3 x2) chance for 1 (2) melee-blocking shield layer.
 * S1: 2 charges, 2-hit arts; at 2 charges expands to 3-2 range & 3-hit spending all charges.
 * S2: Duration 30s, +ATK/+DEF/+block, hits all blocked, chance for 2-hit stealing enemy ASPD.
 * S3: Duration 15s (2nd+ cast per deploy: 25s, range 3-2, 3-hit), +BAT, +ATK/+DEF/+RES,
 *     priority elite, 2-hit (3 later), T2 prob x talent_scale.
 * ========================================================================= */

static void vvana_sync_candle(ShBattle *b, ShUnit *u, OcUnitAux *aux) {
    if (!sh_kit_unit_up(u)) return;
    bool has_elite = false;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
    for (int32_t i = 0; i < fn; i++) {
        if (sh_kit_is_elite_or_boss(b, &b->units[foes[i]])) { has_elite = true; break; }
    }
    if (!has_elite && u->ally_idx >= 0 && b->ally_ranges) {
        const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
        for (int32_t i = 0; i < u->blocking_count; i++) {
            int32_t es = ar->blocking[i];
            if (oc_valid_slot(b, es) && sh_kit_is_elite_or_boss(b, &b->units[es])) {
                has_elite = true;
                break;
            }
        }
    }
    double f = has_elite ? aux->f[2] : 1.0;
    if (fabs(aux->f[10] - f) > 1e-9 || !sh_kit_has_buff(b, u->slot, "talent:vvana:candle")) {
        aux->f[10] = f;
        ShKitBuffSpec cb = {0};
        cb.arts_dealt_mul = 1.0 + aux->f[0] * f;
        cb.phys_taken_mul = fmax(0.05, 1.0 - aux->f[1] * f);
        cb.arts_taken_mul = fmax(0.05, 1.0 - aux->f[1] * f);
        sh_kit_add_buff(b, u->slot, u->slot, "talent:vvana:candle", &cb);
    }
}

static void vvana_return_loot(ShBattle *b, ShUnit *u, OcUnitAux *aux) {
    sh_kit_remove_buff_tag(b, u->slot, "skill:vvana:loot");
    aux->f[11] = 0.0;
    for (int32_t i = 0; i < aux->mark_count; i++) {
        int32_t es = aux->marks[i].r;
        if (oc_valid_slot(b, es) && b->units[es].id == aux->marks[i].enemy_id && b->units[es].alive) {
            sh_kit_remove_buff_tag(b, es, "skill:vvana:stolen");
        }
    }
    aux->mark_count = 0;
}

static void vvana_roll_shield(ShBattle *b, ShUnit *u, OcUnitAux *aux, ShUnit *tgt) {
    if (!sh_kit_is_elite_or_boss(b, tgt)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    double prob = aux->f[4] * ((aux->i[0] == 3 && rt && sh_kit_skill_active(rt, u->slot)) ? aux->f[5] : 1.0);
    if (aux->i[3] >= aux->i[2]) return;
    if (prob > 0.0 && sh_rng_next(&b->rng) < prob) {
        aux->i[3]++;
    }
}

static void vvana_on_hp_dmg(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->cancel || hc->target_slot != slot || !oc_valid_slot(b, slot)) return;
    if (hc->dmg_type == SH_DMG_HEAL || hc->dmg_type == SH_DMG_ELEMENTAL || !(hc->amount > 0.0)) return;
    if (!oc_valid_slot(b, hc->source_slot)) return;
    ShUnit *src = &b->units[hc->source_slot];
    if (src->side != SH_SIDE_ENEMY || src->is_ranged_enemy) return;
    OcUnitAux *aux = oc_aux_get(b, &b->units[slot], false);
    if (aux && aux->i[3] > 0) {
        aux->i[3]--;
        hc->amount = 0.0;
        hc->cancel = true;
    }
}

static void vvana_on_before_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt) return;
    if (aux->i[0] == 2 && sh_kit_skill_active(rt, slot)) {
        double p2 = sh_kit_bb(u, "attack@prob_twice", 0.50);
        ShAttackProfile *p = oc_profile_mut(b, u);
        if (p2 > 0.0 && sh_rng_next(&b->rng) < p2) {
            aux->bits |= 4u;
            if (p) {
                p->multi_hit = 2;
                p->dmg_mul = sh_kit_bb(u, "attack@atk_scale_twice", 1.35);
            }
        } else {
            aux->bits &= ~4u;
            if (p) {
                p->multi_hit = 1;
                p->dmg_mul = 1.0;
            }
        }
    }
}

static void vvana_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt) return;
    if (hc->source_slot == slot || hc->target_slot == slot) vvana_sync_candle(b, u, aux);
    if (hc->source_slot == slot && oc_valid_slot(b, hc->target_slot) && b->units[hc->target_slot].side == SH_SIDE_ENEMY) {
        ShUnit *e = &b->units[hc->target_slot];
        vvana_roll_shield(b, u, aux, e);
        /* S2 double-hit proc steals ASPD */
        if (aux->i[0] == 2 && (aux->bits & 4u) && sh_kit_skill_active(rt, slot) && !(aux->bits & 8u)) {
            double st_val = sh_kit_bb(u, "attack@steal_atk_speed", 10.0);
            double st_cap = sh_kit_bb(u, "attack@steal_atk_speed_max", 40.0);
            if (st_val > 0.0 && e->alive) {
                aux->f[11] = fmin(st_cap, aux->f[11] + st_val);
                ShKitBuffSpec lb = {0};
                lb.aspd = aux->f[11];
                sh_kit_add_buff(b, slot, slot, "skill:vvana:loot", &lb);
                int32_t mi = -1;
                for (int32_t i = 0; i < aux->mark_count; i++) {
                    if (aux->marks[i].enemy_id == e->id) { mi = i; break; }
                }
                if (mi < 0 && aux->mark_count < OC_MARK_CAP) {
                    mi = aux->mark_count++;
                    aux->marks[mi].enemy_id = e->id;
                    aux->marks[mi].r = hc->target_slot;
                    aux->marks[mi].value = 0.0;
                }
                if (mi >= 0) {
                    aux->marks[mi].value = fmin(st_cap, aux->marks[mi].value + st_val);
                    ShKitBuffSpec eb = {0};
                    eb.aspd = -aux->marks[mi].value;
                    sh_kit_add_buff(b, hc->target_slot, slot, "skill:vvana:stolen", &eb);
                }
            }
        }
        /* AFT-D elemental rider vs burnBurst */
        if (aux->f[6] > 0.0 && !(aux->bits & 8u) && oc_has_status_buff(b, e, SH_STATUS_BURN_BURST)) {
            aux->bits |= 8u;
            ShKitDmgOpts opts;
            sh_kit_dmg_opts_default(&opts, SH_DMG_ELEMENTAL, aux->f[6]);
            opts.bypass_dodge = true;
            sh_kit_deal_damage(b, slot, hc->target_slot, &opts);
            aux->bits &= ~8u;
        }
    }
}

static void vvana_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !oc_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux || e->side != SH_SIDE_ENEMY) return;
    /* AFT-D stage 3: arts damage adds Burn element */
    if (aux->f[3] > 0.0 && hc->dmg_type == SH_DMG_ARTS && hc->amount > 0.0) {
        sh_kit_deal_elem(b, slot, hc->target_slot, SH_ELEM_BURN,
                         hc->amount * aux->f[3] * (aux->f[10] > 0.0 ? aux->f[10] : 1.0),
                         0.0, SH_DMG_ELEMENTAL, NULL);
    }
}

static void vvana_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt || !sh_kit_unit_up(u)) return;

    if (aux->last_deploy_seq != u->deploy_seq) {
        aux->last_deploy_seq = u->deploy_seq;
        aux->i[1] = 0; /* S3 casts */
        aux->i[3] = 0; /* T2 melee shield layers */
        aux->bits &= ~(1u | 4u); /* S1 charged / S2 twice */
        oc_restore_range(b, u);
        if (aux->i[0] == 3) {
            ShSkillRuntime *sk = sh_kit_skill_rt(rt, slot);
            if (sk) {
                sk->trigger = SH_TRIG_DEFAULT;
                sk->has_range_override = false;
            }
        }
    }

    vvana_sync_candle(b, u, aux);

    /* S1 charged mode range expand */
    if (aux->i[0] == 1) {
        ShSkillRuntime *sk = sh_kit_skill_rt(rt, slot);
        if (sk && sk->max_charges > 1 && sk->charges >= sk->max_charges && !(aux->bits & 1u)) {
            aux->bits |= 1u;
            oc_set_range(b, u, OC_GRID_3_2, 4);
        }
    }
}

static void vvana_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)io_no_ammo; (void)ud;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    bool charged = ((aux->bits & 1u) != 0u) || (sk && sk->max_charges > 1 && sk->charges >= sk->max_charges - 1);
    int32_t hits = charged ? 3 : 2;
    if (charged && sk) {
        sk->charges = 0;
        sk->sp = 0.0;
    }
    int32_t tgt = oc_primary_enemy(b, u, false, true);
    if (tgt >= 0) {
        ShKitDmgOpts opts;
        sh_kit_dmg_opts_default(&opts, SH_DMG_ARTS, sh_kit_bb(u, "atk_scale", 1.70));
        opts.is_attack = true;
        opts.is_skill = true;
        for (int32_t i = 0; i < hits && b->units[tgt].alive; i++) {
            sh_kit_deal_damage(b, u->slot, tgt, &opts);
        }
    }
    if (aux->bits & 1u) {
        aux->bits &= ~1u;
        oc_restore_range(b, u);
    }
}

static void vvana_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    oc_save_profile(b, u);
    oc_sync_hit_all_blocked(b, u);
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (aux) {
        aux->bits &= ~4u;
        vvana_return_loot(b, u, aux);
    }
}

static void vvana_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)dt; (void)ud;
    oc_sync_hit_all_blocked(b, u);
}

static void vvana_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    oc_restore_profile(b, u);
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (aux) {
        aux->bits &= ~4u;
        vvana_return_loot(b, u, aux);
    }
}

static void vvana_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    bool later = (aux->i[1] >= 1);
    aux->i[1]++;
    oc_save_profile(b, u);
    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) {
        p->priority = SH_PRIO_ELITE;
        p->multi_hit = later ? 3 : 2;
    }
    if (later) {
        oc_set_range(b, u, OC_GRID_3_2, 4);
        if (sk) sk->time_left = sh_kit_bb(u, "enhance_duration", 25.0);
    }
}

static void vvana_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)reason; (void)ud;
    oc_restore_profile(b, u);
    oc_restore_range(b, u);
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (aux && aux->i[1] >= 1 && sk) {
        sk->trigger = SH_TRIG_ACTIVE_RANGE;
        oc_set_trigger_grid(sk, OC_GRID_3_2, 4);
    }
}

static bool kit_char_4098_vvana(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = oc_sel_skill(ctx, "skchr_vvana_1", "skchr_vvana_2", "skchr_vvana_3", 3);
    OcUnitAux *aux = oc_aux_get(b, u, true);
    if (!aux) return false;
    aux->i[0] = sel;
    aux->last_attacks = u->stat_attacks;
    aux->last_deploy_seq = -1;

    bool mod_d = oc_has_mod(ctx, "uniequip_002_vvana", 1);
    bool mod_d3 = oc_has_mod(ctx, "uniequip_002_vvana", 3);
    bool mod_y = oc_has_mod(ctx, "uniequip_003_vvana", 1);
    bool mod_y3 = oc_has_mod(ctx, "uniequip_003_vvana", 3);

    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) { p->dmg_type = SH_DMG_ARTS; p->can_hit_fly = false; }

    aux->f[0] = sh_kit_talent_bb(u, 0, "damage_scale_m", 0.09);
    aux->f[1] = sh_kit_talent_bb(u, 0, "damage_resistance_pm", 0.09);
    aux->f[2] = sh_kit_talent_bb(u, 0, "super_scale", 2.0);
    aux->f[3] = sh_kit_talent_bb(u, 0, "ep_damage_ratio_m", mod_d3 ? 0.09 : 0.0);
    aux->f[4] = sh_kit_talent_bb(u, 1, "prob", mod_y3 ? 0.27 : 0.20);
    aux->f[5] = sh_kit_bb(u, "talent_scale", 2.0);
    aux->f[6] = sh_kit_trait_bb(u, "ep_damage_ratio", mod_d ? 0.15 : 0.0);
    aux->i[2] = (int32_t)floor(sh_kit_talent_bb(u, 1, "max_stack_cnt", mod_y3 ? 2.0 : 1.0));

    if (mod_y) {
        ShTraitModSpec tm = {0};
        tm.kind = SH_TRAIT_MOD_BLOCK_FRAGILE;
        tm.value = sh_kit_trait_bb(u, "damage_scale", 1.10) - 1.0;
        tm.status_id = SH_STATUS_ARTS_FRAGILE;
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }

    oc_hook(ctx, SH_HOOK_BEFORE_ATTACK, vvana_on_before_attack, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_HIT, vvana_on_hit, (void *)(intptr_t)u->slot, 100, false);
    oc_hook(ctx, SH_HOOK_HP_DAMAGE, vvana_on_hp_dmg, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_DAMAGED, vvana_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_TICK, vvana_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        oc_setup_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 6.0), oc_init_sp(u, 0.0), 2, true,
            NULL, NULL, vvana_s1_atk, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.10);
        sb.def_pct = sh_kit_bb(u, "def", 0.90);
        sb.block_cnt = sh_kit_bb(u, "block_cnt", 1.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 40.0), oc_init_sp(u, 20.0), oc_dur(u, 30.0), &sb,
            vvana_s2_start, vvana_s2_end, vvana_s2_tick, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.40);
        sb.def_pct = sh_kit_bb(u, "def", 1.00);
        sb.res_flat = sh_kit_bb(u, "magic_resistance", 15.0);
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", 0.25), oc_unit_bat(b, u, 1.25), false);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 25.0), oc_init_sp(u, 15.0), oc_dur(u, 15.0), &sb,
            vvana_s3_start, vvana_s3_end, NULL, NULL);
    }
    return true;
}

/* =========================================================================
 * 21/26. Wang (char_2027_wang) — op-wang.js
 * Trapmaster Specialist (ranged physical, hits air, stones + follower stones).
 * TRP-X: stone cost -1, deploy limit +1; T2 15% atk / 13 res pen per line stack.
 * T1: Stone stock (cap 8), places stones + adjacent follower stones; adjacent
 *     stones/followers activate each other; enemy stepping on active piece
 *     detonates it using picked skill passive.
 * T2: Line-length stacks (up to 3): +(1+n*per) dmg & n*pen flat RES ignore.
 * S1: Auto SP_FULL +2 stock (blocks SP at stock cap); detonated piece applies
 *     sluggish + precomputed arts DoT.
 * S2: Auto SP_FULL +2 stock (blocks SP at stock cap); detonated piece blasts
 *     connected horizontal/vertical +/-3 tile lines + stacking slow (floor 0.1).
 * S3: Ammo (20), no_attack, range 4-12, +stock with overflow placed immediately
 *     as followers on enemy/free tiles in range; detonated piece blasts x-6 area.
 * ========================================================================= */

static bool wang_tile_free(const ShBattle *b, const OcUnitAux *aux, int32_t r, int32_t c) {
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g || !sh_grid_in_rect(g, r, c)) return false;
    ShTile t = g->tiles[r * SH_COLS + c];
    if (t.build == SH_BUILD_NONE && !(t.height == SH_HEIGHT_LOW && t.pass == SH_PASS_ALL)) return false;
    if (oc_unit_at(b, r, c) >= 0) return false;
    for (int32_t i = 0; i < OC_STONE_CAP; i++) {
        if (aux->stones[i].active && aux->stones[i].r == r && aux->stones[i].c == c) return false;
    }
    return true;
}

static void wang_add_follower(OcUnitAux *aux, int32_t r, int32_t c) {
    for (int32_t i = 0; i < OC_STONE_CAP; i++) {
        if (!aux->stones[i].active) {
            memset(&aux->stones[i], 0, sizeof(OcStoneNode));
            aux->stones[i].active = true;
            aux->stones[i].is_follower = true;
            aux->stones[i].r = r;
            aux->stones[i].c = c;
            aux->stones[i].token_slot = -1;
            aux->stones[i].seq = ++aux->stone_seq;
            return;
        }
    }
}

static int32_t wang_drop_followers(const ShBattle *b, OcUnitAux *aux, int32_t r, int32_t c, int32_t n) {
    static const int32_t k_sides[4][2] = {{1, 0}, {0, 1}, {-1, 0}, {0, -1}};
    int32_t placed = 0;
    for (int32_t k = 0; k < n; k++) {
        bool did = false;
        for (int32_t d = 0; d < 4; d++) {
            int32_t rr = r + k_sides[d][0], cc = c + k_sides[d][1];
            if (wang_tile_free(b, aux, rr, cc)) {
                wang_add_follower(aux, rr, cc);
                placed++;
                did = true;
                break;
            }
        }
        if (!did) break;
    }
    return placed;
}

static void wang_spawn_stone(ShKitRuntime *rt, ShBattle *b, ShUnit *u, OcUnitAux *aux) {
    if (aux->i[1] <= 0) return;
    if (!oc_is_synthetic_arena(rt, u->slot)) return;
    int32_t tr = u->tile_r, tc = u->tile_c;
    if (!sh_kit_free_tile_around(b, u, false, true, &tr, &tc)) return;
    if (!wang_tile_free(b, aux, tr, tc)) return;
    ShTokenSpec ts;
    sh_token_spec_init(&ts, SH_TOK_INERT_MARKER);
    ts.untargetable = true;
    ts.leaves_with_owner = true;
    ts.deploy_limit = 8;
    ts.profile.no_attack = true;
    int32_t sslot = sh_kit_spawn_token(rt, u->slot, "token_10064_wang_stone1", tr, tc, SH_DIR_RIGHT, &ts);
    if (sslot >= 0) {
        aux->i[1]--;
        for (int32_t i = 0; i < OC_STONE_CAP; i++) {
            if (!aux->stones[i].active) {
                memset(&aux->stones[i], 0, sizeof(OcStoneNode));
                aux->stones[i].active = true;
                aux->stones[i].is_follower = false;
                aux->stones[i].r = tr;
                aux->stones[i].c = tc;
                aux->stones[i].token_slot = sslot;
                aux->stones[i].token_id = b->units[sslot].id;
                aux->stones[i].seq = ++aux->stone_seq;
                break;
            }
        }
        wang_drop_followers(b, aux, tr, tc, 1);
    }
}

static int32_t wang_find_stone_at(const OcUnitAux *aux, int32_t r, int32_t c) {
    for (int32_t i = 0; i < OC_STONE_CAP; i++) {
        if (aux->stones[i].active && aux->stones[i].r == r && aux->stones[i].c == c) return i;
    }
    return -1;
}

static bool wang_in_x6(int32_t sr, int32_t sc, int32_t er, int32_t ec) {
    int32_t dr = er - sr, dc = ec - sc;
    for (int32_t k = 0; k < 9; k++) {
        if (OC_GRID_X6[k * 2] == dr && OC_GRID_X6[k * 2 + 1] == dc) return true;
    }
    return false;
}

static int32_t wang_tile_class(const ShBattle *b, int32_t r, int32_t c) {
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g || !sh_grid_in_rect(g, r, c)) return 9;
    ShTile t = g->tiles[r * SH_COLS + c];
    if (t.build == SH_BUILD_NONE) return 0; /* unbuildable ground */
    if (t.height == SH_HEIGHT_LOW) return 1; /* buildable ground */
    return 2; /* high ground */
}

static void wang_fire_stone(ShKitRuntime *rt, ShBattle *b, ShUnit *u, OcUnitAux *aux, OcStoneNode *st) {
    int32_t sel = aux->i[0];
    double per = aux->f[0], pen = aux->f[1];
    double dmg_mul = 1.0 + per * (double)st->stacks;
    double res_pen = pen * (double)st->stacks;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);

    if (sel == 1) {
        int32_t first_es = -1;
        for (int32_t i = 0; i < b->enemy_count; i++) {
            int32_t es = b->enemy_slots[i];
            if (!oc_valid_slot(b, es) || !b->units[es].alive || b->units[es].hidden) continue;
            int32_t er = sh_js_round_i32(b->units[es].y), ec = sh_js_round_i32(b->units[es].x);
            if (er == st->r && ec == st->c) { first_es = es; break; }
        }
        if (first_es >= 0) {
            double dur = sh_kit_bb(u, "attack@sluggish", 4.0);
            sh_kit_apply_status(b, first_es, u->slot, SH_STATUS_SLUGGISH, dur, 0.0);
            OcDotEntry *d = oc_dot_add(rt, b, b->hooks, u->slot, first_es,
                                       sh_key_hash("wang:qushi"), false, 1, dur, 1.0);
            if (d) {
                d->amount = us->atk * sh_kit_bb(u, "attack@atk_scale", 1.15) * dmg_mul;
                d->dmg_type = SH_DMG_ARTS;
                d->res_ign_flat = res_pen;
                d->sourceless = true;
            }
        }
    } else if (sel == 2) {
        double sc = sh_kit_bb(u, "attack@atk_scale", 2.20);
        double slow_v = fabs(sh_kit_bb(u, "attack@move_speed", -0.30));
        double slow_d = sh_kit_bb(u, "attack@duration", 5.0);
        ShKitDmgOpts opts;
        sh_kit_dmg_opts_default(&opts, SH_DMG_ARTS, sc);
        opts.mul = dmg_mul;
        opts.res_ignore_flat = res_pen;
        opts.is_skill = true;
        for (int32_t i = 0; i < b->enemy_count; i++) {
            int32_t es = b->enemy_slots[i];
            if (!oc_valid_slot(b, es) || !b->units[es].alive || b->units[es].hidden) continue;
            int32_t er = sh_js_round_i32(b->units[es].y), ec = sh_js_round_i32(b->units[es].x);
            bool on_h = st->h_conn && (er == st->r && abs(ec - st->c) <= 3);
            bool on_v = st->v_conn && (ec == st->c && abs(er - st->r) <= 3);
            if (!on_h && !on_v) continue;
            sh_kit_deal_damage(b, u->slot, es, &opts);
            if (b->units[es].alive && slow_d > 0.0) {
                ShKitBuffSpec sb = {0};
                sb.move_mul = fmax(0.1, 1.0 - slow_v);
                sh_kit_add_timed_buff(b, es, u->slot, "wang:slow", slow_d, &sb);
            }
        }
    } else {
        double sc = sh_kit_bb(u, "atk_scale", 2.80);
        ShKitDmgOpts opts;
        sh_kit_dmg_opts_default(&opts, SH_DMG_ARTS, sc);
        opts.mul = dmg_mul;
        opts.res_ignore_flat = res_pen;
        opts.is_skill = true;
        for (int32_t i = 0; i < b->enemy_count; i++) {
            int32_t es = b->enemy_slots[i];
            if (!oc_valid_slot(b, es) || !b->units[es].alive || b->units[es].hidden) continue;
            uint64_t fl = sh_unit_stats_fast(b, &b->units[es])->flags;
            if (fl & (SH_FLAG_STEALTH | SH_FLAG_INVULNERABLE)) continue;
            int32_t er = sh_js_round_i32(b->units[es].y), ec = sh_js_round_i32(b->units[es].x);
            if (wang_in_x6(st->r, st->c, er, ec)) {
                sh_kit_deal_damage(b, u->slot, es, &opts);
            }
        }
    }

    if (!st->is_follower && oc_valid_slot(b, st->token_slot) && b->units[st->token_slot].id == st->token_id) {
        sh_token_retreat(&rt->tokens, b, st->token_slot, true);
        if (aux->i[1] < aux->i[2]) aux->i[1]++;
    }
    st->active = false;
}

static void wang_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt || !sh_kit_unit_up(u)) return;
    double dt = hc->dt > 0.0 ? hc->dt : SH_TICK;

    /* Deploy initial / returning stones from stock periodically */
    aux->f[8] += dt;
    if (aux->f[8] + 1e-9 >= 1.0) {
        aux->f[8] = 0.0;
        if (aux->i[1] > 0) wang_spawn_stone(rt, b, u, aux);
    }

    /* S1 / S2 noSp while stock full */
    if (aux->i[0] == 1 || aux->i[0] == 2) {
        ShKitBuffSpec ns = {0};
        ns.flags = SH_FLAG_NO_SP;
        sh_kit_hold_buff(b, slot, slot, "wang:stockFull", aux->i[1] >= aux->i[2], &ns);
    }

    /* Update adjacency activation & line-length stacks */
    static const int32_t k_adj[4][2] = {{1, 0}, {0, 1}, {-1, 0}, {0, -1}};
    for (int32_t i = 0; i < OC_STONE_CAP; i++) {
        OcStoneNode *n = &aux->stones[i];
        if (!n->active) continue;
        for (int32_t d = 0; d < 4; d++) {
            if (wang_find_stone_at(aux, n->r + k_adj[d][0], n->c + k_adj[d][1]) >= 0) {
                n->activated = true;
                if (k_adj[d][0] != 0) n->v_conn = true;
                else n->h_conn = true;
            }
        }
    }
    for (int32_t i = 0; i < OC_STONE_CAP; i++) {
        OcStoneNode *n = &aux->stones[i];
        if (!n->active || !n->activated) continue;
        int32_t run_h = 1, run_v = 1;
        for (int32_t k = 1; wang_find_stone_at(aux, n->r, n->c + k) >= 0; k++) run_h++;
        for (int32_t k = 1; wang_find_stone_at(aux, n->r, n->c - k) >= 0; k++) run_h++;
        for (int32_t k = 1; wang_find_stone_at(aux, n->r + k, n->c) >= 0; k++) run_v++;
        for (int32_t k = 1; wang_find_stone_at(aux, n->r - k, n->c) >= 0; k++) run_v++;
        int32_t best = run_h > run_v ? run_h : run_v;
        if (best >= 2) {
            if (best > aux->i[3]) best = aux->i[3];
            if (best > n->stacks) n->stacks = best;
        }
    }
    /* Trigger active pieces when an enemy enters their trigger area (x-6 for S3, own tile for S1/S2) */
    for (int32_t i = 0; i < OC_STONE_CAP; i++) {
        OcStoneNode *n = &aux->stones[i];
        if (!n->active || !n->activated) continue;
        bool triggered = false;
        for (int32_t j = 0; j < b->enemy_count; j++) {
            int32_t es = b->enemy_slots[j];
            if (!oc_valid_slot(b, es) || !b->units[es].alive || b->units[es].hidden) continue;
            uint64_t fl = sh_unit_stats_fast(b, &b->units[es])->flags;
            if (fl & (SH_FLAG_STEALTH | SH_FLAG_INVULNERABLE)) continue;
            int32_t er = sh_js_round_i32(b->units[es].y), ec = sh_js_round_i32(b->units[es].x);
            if ((aux->i[0] == 3) ? wang_in_x6(n->r, n->c, er, ec) : (er == n->r && ec == n->c)) {
                triggered = true;
                break;
            }
        }
        if (triggered) {
            wang_fire_stone(rt, b, u, aux, n);
        }
    }
}

static void wang_s12_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    int32_t add = (int32_t)floor(sh_kit_bb(u, "cnt", 2.0));
    aux->i[1] += add;
    if (aux->i[1] > aux->i[2]) aux->i[1] = aux->i[2];
}

static void wang_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    oc_set_range(b, u, OC_GRID_4_12, (int32_t)(sizeof(OC_GRID_4_12) / (2 * sizeof(int32_t))));
    oc_save_profile(b, u);
    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) p->no_attack = true;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    int32_t add = (int32_t)floor(sh_kit_bb(u, "cnt", 5.0));
    int32_t total = aux->i[1] + add;
    int32_t over = total - aux->i[2];
    aux->i[1] = total < aux->i[2] ? total : aux->i[2];
    int32_t cur_followers = 0;
    for (int32_t i = 0; i < OC_STONE_CAP; i++) {
        if (aux->stones[i].active && aux->stones[i].is_follower) cur_followers++;
    }
    int32_t follow_cap = 20;
    int32_t need = over;
    if (need > follow_cap - cur_followers) need = follow_cap - cur_followers;
    if (need > 0 && u->ally_idx >= 0 && b->ally_ranges) {
        const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
        int32_t foes[SH_MAX_ENEMIES];
        int32_t fn = sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, SH_MAX_ENEMIES, true, false, foes);
        typedef struct { int32_t r, c, k, foe, cls, fi, d; } WangCand;
        WangCand cands[64];
        int32_t cn = 0;
        for (int32_t i = 0; i < ar->range_key_count && cn < 64; i++) {
            int32_t k = ar->range_keys[i];
            int32_t r = k / SH_COLS, c = k % SH_COLS;
            if (!wang_tile_free(b, aux, r, c)) continue;
            int32_t fi = -1;
            for (int32_t j = 0; j < fn; j++) {
                ShUnit *e = &b->units[foes[j]];
                if (e->alive && sh_js_round_i32(e->y) == r && sh_js_round_i32(e->x) == c) { fi = j; break; }
            }
            int32_t dr = abs(r - u->tile_r), dc = abs(c - u->tile_c);
            cands[cn].r = r;
            cands[cn].c = c;
            cands[cn].k = k;
            cands[cn].foe = (fi >= 0) ? 0 : 1;
            cands[cn].cls = wang_tile_class(b, r, c);
            cands[cn].fi = (fi >= 0) ? fi : 0;
            cands[cn].d = dr > dc ? dr : dc;
            cn++;
        }
        for (int32_t i = 0; i < cn; i++) {
            for (int32_t j = i + 1; j < cn; j++) {
                const WangCand *a = &cands[i], *z = &cands[j];
                bool swap = false;
                if (z->foe != a->foe) swap = (z->foe < a->foe);
                else if (z->cls != a->cls) swap = (z->cls < a->cls);
                else if (z->fi != a->fi) swap = (z->fi < a->fi);
                else if (z->d != a->d) swap = (z->d < a->d);
                else swap = (z->k < a->k);
                if (swap) { WangCand tmp = cands[i]; cands[i] = cands[j]; cands[j] = tmp; }
            }
        }
        for (int32_t i = 0; i < cn && i < need; i++) {
            wang_add_follower(aux, cands[i].r, cands[i].c);
        }
    }
}

static void wang_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    oc_restore_profile(b, u);
    oc_restore_range(b, u);
}

static bool kit_char_2027_wang(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = oc_sel_skill(ctx, "skchr_wang_1", "skchr_wang_2", "skchr_wang_3", 3);
    OcUnitAux *aux = oc_aux_get(b, u, true);
    if (!aux) return false;
    aux->i[0] = sel;
    aux->i[1] = (int32_t)floor(sh_kit_talent_bb(u, 0, "cnt", 4.0));
    aux->i[2] = 8; /* stock cap */
    aux->i[3] = (int32_t)floor(sh_kit_talent_bb(u, 1, "attack@max_trigger_cnt", 3.0));
    aux->f[8] = 1.0; /* deploy stone immediately */

    bool mod_x2 = oc_has_mod(ctx, "uniequip_002_wang", 2);
    aux->f[0] = sh_kit_talent_bb(u, 1, "attack@per_atk_scale", mod_x2 ? 0.15 : 0.10);
    aux->f[1] = sh_kit_talent_bb(u, 1, "attack@per_magic_resist_penetrate_fixed", mod_x2 ? 13.0 : 8.0);

    oc_hook(ctx, SH_HOOK_TICK, wang_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1 || sel == 2) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            oc_sp_cost(u, 16.0), oc_init_sp(u, 8.0), false, wang_s12_start, NULL, NULL);
    } else {
        int32_t ammo = (int32_t)floor(sh_kit_bb(u, "trigger_time", 20.0));
        ShSkillRuntime *sk = sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            oc_sp_cost(u, 35.0), oc_init_sp(u, 20.0), ammo > 0 ? ammo : 20, NULL,
            wang_s3_start, wang_s3_end, NULL, NULL);
        oc_set_trigger_grid(sk, OC_GRID_4_12, (int32_t)(sizeof(OC_GRID_4_12) / (2 * sizeof(int32_t))));
    }
    return true;
}

/* =========================================================================
 * 22/26. Weedy (char_400_weedy) — op-weedy.js
 * Pusher Specialist (block 2, hitAllBlocked).
 * PUS-X: half DP refund on ranged redeploy; T2 +20% ATK & SP every 2s beside cannon.
 * PUS-Y: +1 push force when blocking >= 2; cannon respawn 27s.
 * T1/T2: Water Cannon (token_10009_weedy_cannon, untargetable, 20s life, pushes
 *        ground enemies ahead, grants Weedy +1 SP every 3s/2s when adjacent).
 * S1: Instant next-attack atk_scale phys + stun + directional push.
 * S2: Toggle +ATK, +220% BAT, +range, ranged splash 0.9 hitting air + push.
 * S3: Instant Liquid Nitrogen (4-1, r=1.2 splash): arts dmg + Rupture (true dmg
 *     proportional to distance moved) + directional push; adjacent cannon fires too!
 * ========================================================================= */

static void weedy_rupture_tick_all(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)ud;
    if (!b || !hc) return;
    double dt = hc->dt > 0.0 ? hc->dt : SH_TICK;
    for (int32_t i = 0; i < OC_RUPTURE_CAP; i++) {
        OcRuptureEntry *r = &g_oc_ruptures[i];
        if (!r->active || r->battle != b) continue;
        if (!oc_valid_slot(b, r->dst_slot) || b->units[r->dst_slot].id != r->dst_id ||
            !b->units[r->dst_slot].alive) {
            r->active = false;
            continue;
        }
        ShUnit *e = &b->units[r->dst_slot];
        r->moved += sh_hypot_fast(e->x - r->last_x, e->y - r->last_y);
        r->last_x = e->x;
        r->last_y = e->y;
        r->time_left -= dt;
        r->acc += dt;
        bool expired = (r->time_left <= 1e-9);
        if (expired || r->acc + 1e-9 >= r->interval) {
            if (!expired) r->acc -= r->interval;
            double m = r->moved;
            r->moved = 0.0;
            if (m > 1e-9 && m <= 4.0) {
                int32_t src = (oc_valid_slot(b, r->src_slot) && b->units[r->src_slot].id == r->src_id)
                                  ? r->src_slot : -1;
                ShKitDmgOpts opts;
                sh_kit_dmg_opts_default(&opts, SH_DMG_TRUE, 0.0);
                opts.flat_amount = m * r->per_tile;
                opts.bypass_dodge = true;
                opts.is_skill = true;
                opts.is_dot = true;
                sh_kit_deal_damage(b, src, r->dst_slot, &opts);
            }
            if (expired) r->active = false;
        }
    }
}

static void weedy_apply_rupture(ShKitRuntime *rt, ShBattle *b, int32_t src_slot, int32_t dst_slot,
                                double dur, double per_tile, double iv) {
    if (!rt || !b || !(dur > 0.0) || !(per_tile > 0.0) || !oc_valid_slot(b, dst_slot) || !b->units[dst_slot].alive) return;
    if (sh_kit_once(rt, "weedy:rupture_driver") && b->hooks) {
        sh_hooks_on(b->hooks, SH_HOOK_TICK, weedy_rupture_tick_all, NULL, -12, -1, false);
    }
    int32_t dst_id = b->units[dst_slot].id;
    int32_t free_idx = -1;
    for (int32_t i = 0; i < OC_RUPTURE_CAP; i++) {
        OcRuptureEntry *r = &g_oc_ruptures[i];
        if (r->active) {
            if (r->battle == b && r->dst_slot == dst_slot && r->dst_id == dst_id) {
                if (dur > r->time_left) r->time_left = dur;
                return;
            }
        } else if (free_idx < 0) {
            free_idx = i;
        }
    }
    if (free_idx < 0) free_idx = (dst_slot & (OC_RUPTURE_CAP - 1));
    OcRuptureEntry *r = &g_oc_ruptures[free_idx];
    memset(r, 0, sizeof(*r));
    r->active = true;
    r->battle = b;
    r->src_slot = src_slot;
    r->src_id = oc_valid_slot(b, src_slot) ? b->units[src_slot].id : -1;
    r->dst_slot = dst_slot;
    r->dst_id = dst_id;
    r->last_x = b->units[dst_slot].x;
    r->last_y = b->units[dst_slot].y;
    r->interval = iv > 0.0 ? iv : 0.066;
    r->per_tile = per_tile;
    r->time_left = dur;
}

static void weedy_fire_nitro(ShKitRuntime *rt, ShBattle *b, ShUnit *shooter, ShUnit *owner, int32_t force) {
    int32_t out[1];
    int32_t n = sh_kit_pick_n_targets(b, shooter->slot, OC_GRID_4_1, 5,
                                      shooter == owner ? SH_SORT_NEAREST_GOAL : SH_SORT_NEAREST_SRC,
                                      1, true, false, out);
    if (n <= 0) return;
    ShUnit *tgt = &b->units[out[0]];
    double tx = tgt->x, ty = tgt->y;
    double amt = sh_unit_stats_fast(b, owner)->atk * sh_kit_bb(owner, "atk_scale", 3.50);
    double rdur = sh_kit_bb(owner, "duration", 8.0);
    double per_tile = sh_kit_bb(owner, "value", 1200.0) * sh_kit_bb(owner, "dist", 1.0);
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_radius(b, shooter->slot, tx, ty, 1.2, true, false, false, foes, SH_MAX_ENEMIES);
    ShKitDmgOpts opts;
    sh_kit_dmg_opts_default(&opts, SH_DMG_ARTS, 0.0);
    opts.flat_amount = amt;
    opts.is_skill = true;
    for (int32_t i = 0; i < fn; i++) {
        sh_kit_deal_damage(b, owner->slot, foes[i], &opts);
        if (b->units[foes[i]].alive) {
            weedy_apply_rupture(rt, b, owner->slot, foes[i], rdur, per_tile, 0.066);
            sh_kit_push_from(b, shooter->slot, foes[i], shooter->x, shooter->y, force, true, false);
        }
    }
}

static void weedy_spawn_cannon(ShKitRuntime *rt, ShBattle *b, ShUnit *u, OcUnitAux *aux) {
    if (!oc_is_synthetic_arena(rt, u->slot)) return;
    static const int32_t k_adj[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    int32_t tr = -1, tc = -1;
    const ShGrid *g = sh_battle_grid_ro(b);
    for (int32_t i = 0; i < 4; i++) {
        int32_t r = u->tile_r + k_adj[i][0], c = u->tile_c + k_adj[i][1];
        if (g && sh_grid_in_rect(g, r, c) && g->tiles[r * SH_COLS + c].build != SH_BUILD_NONE &&
            oc_unit_at(b, r, c) < 0) {
            tr = r; tc = c; break;
        }
    }
    if (tr < 0 && !sh_kit_free_tile_around(b, u, false, false, &tr, &tc)) return;
    ShTokenSpec ts;
    sh_token_spec_init(&ts, SH_TOK_TURRET_SUMMON);
    ts.untargetable = true;
    ts.countdown = true;
    ts.leaves_with_owner = true;
    ts.life_sec = 20.0;
    ts.deploy_limit = 1;
    ts.copy_owner_stats = true;
    ts.owner_atk_scale = 0.6;
    ts.base.bat = 3.0;
    memcpy(ts.rel_range_rc, OC_GRID_3_2, sizeof(OC_GRID_3_2));
    ts.rel_range_count = 4;
    int32_t cslot = sh_kit_spawn_token(rt, u->slot, "token_10009_weedy_cannon", tr, tc, (ShDir)u->dir, &ts);
    if (cslot >= 0) {
        aux->i[1] = cslot;
        aux->i[2] = b->units[cslot].id;
        aux->f[8] = b->time + 20.0;
        aux->f[9] = 0.0;
        ShKitBuffSpec nh = {0};
        nh.flags = SH_FLAG_NO_HEAL;
        nh.persist = true;
        sh_kit_add_buff(b, cslot, u->slot, "trait:weedyCannon", &nh);
    }
}

static void weedy_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt || !sh_kit_unit_up(u)) return;
    double dt = hc->dt > 0.0 ? hc->dt : SH_TICK;

    /* Cannon spawn / expiry / adjacent SP + ATK aura */
    if (aux->i[1] < 0 && b->time + 1e-9 >= aux->f[10]) {
        weedy_spawn_cannon(rt, b, u, aux);
    } else if (aux->i[1] >= 0) {
        int32_t cs = aux->i[1];
        bool up = oc_valid_slot(b, cs) && b->units[cs].id == aux->i[2] && sh_kit_unit_up(&b->units[cs]);
        if (!up || b->time + 1e-9 >= aux->f[8]) {
            if (up) sh_token_retreat(&rt->tokens, b, cs, true);
            aux->i[1] = -1;
            aux->f[10] = b->time + aux->f[4];
            sh_kit_remove_buff_tag(b, slot, "talent:weedy:cannonAtk");
        } else {
            ShUnit *c = &b->units[cs];
            bool beside = (abs(c->tile_r - u->tile_r) + abs(c->tile_c - u->tile_c) == 1);
            if (aux->f[3] > 0.0) {
                ShKitBuffSpec cb = {0};
                cb.atk_pct = aux->f[3];
                sh_kit_hold_buff(b, slot, cs, "talent:weedy:cannonAtk", beside, &cb);
            }
            if (beside && aux->f[2] > 0.0) {
                aux->f[9] += dt;
                if (aux->f[9] + 1e-9 >= aux->f[2]) {
                    aux->f[9] -= aux->f[2];
                    sh_kit_grant_sp(rt, slot, 1.0, SH_SP_REASON_GRANT);
                }
            }
        }
    }

    /* S2 ranged splash push on native attacks */
    if (aux->i[0] == 2 && sh_kit_skill_active(rt, slot) && u->stat_attacks > aux->last_attacks) {
        aux->last_attacks = u->stat_attacks;
        int32_t tgt = oc_primary_enemy(b, u, true, false);
        if (tgt >= 0) {
            int32_t bonus = (aux->i[3] > 0 && u->blocking_count >= aux->i[3]) ? aux->i[4] : 0;
            int32_t force = (int32_t)lround(sh_kit_bb(u, "base_force_level", 0.0)) + bonus;
            int32_t foes[SH_MAX_ENEMIES];
            int32_t fn = sh_kit_enemies_in_radius(b, slot, b->units[tgt].x, b->units[tgt].y,
                                                  0.9, true, false, false, foes, SH_MAX_ENEMIES);
            for (int32_t i = 0; i < fn; i++) {
                if (b->units[foes[i]].alive) sh_kit_push_from(b, slot, foes[i], u->x, u->y, force, true, false);
            }
        }
    }
}

static void weedy_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    int32_t bonus = (aux->i[3] > 0 && u->blocking_count >= aux->i[3]) ? aux->i[4] : 0;
    int32_t force = (int32_t)lround(sh_kit_bb(u, "force", 1.0)) + bonus;
    double stun = sh_kit_bb(u, "stun", 1.2);
    ShKitDmgOpts opts;
    sh_kit_dmg_opts_default(&opts, SH_DMG_PHYS, sh_kit_bb(u, "atk_scale", 2.00));
    opts.is_attack = true;
    opts.is_skill = true;

    int32_t targets[SH_MAX_ENEMIES];
    int32_t tn = 0;
    if (u->ally_idx >= 0 && b->ally_ranges && u->blocking_count > 0) {
        const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
        for (int32_t i = 0; i < u->blocking_count && tn < SH_MAX_ENEMIES; i++) {
            int32_t es = ar->blocking[i];
            if (oc_valid_slot(b, es) && b->units[es].alive) targets[tn++] = es;
        }
    }
    if (tn == 0) {
        int32_t tgt = oc_primary_enemy(b, u, false, true);
        if (tgt >= 0) targets[tn++] = tgt;
    }
    for (int32_t i = 0; i < tn; i++) {
        int32_t es = targets[i];
        sh_kit_deal_damage(b, u->slot, es, &opts);
        if (b->units[es].alive) {
            sh_kit_apply_status(b, es, u->slot, SH_STATUS_STUN, stun, 0.0);
            sh_kit_push_from(b, u->slot, es, u->x, u->y, force, true, false);
        }
    }
}

static void weedy_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    oc_save_profile(b, u);
    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) {
        p->ranged = true;
        p->splash_radius = 0.9;
        p->can_hit_fly = true;
        p->ground_only = false;
        p->all_in_range = false;
        p->range_aoe = false;
        p->max_targets = 1;
    }
}

static void weedy_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    oc_restore_profile(b, u);
}

static void weedy_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!rt || !aux) return;
    int32_t bonus = (aux->i[3] > 0 && u->blocking_count >= aux->i[3]) ? aux->i[4] : 0;
    int32_t f = (int32_t)lround(sh_kit_bb(u, "force", 2.0)) + bonus;
    weedy_fire_nitro(rt, b, u, u, f);
    if (aux->i[1] >= 0 && oc_valid_slot(b, aux->i[1]) && b->units[aux->i[1]].id == aux->i[2] &&
        sh_kit_unit_up(&b->units[aux->i[1]])) {
        ShUnit *c = &b->units[aux->i[1]];
        if (abs(c->tile_r - u->tile_r) + abs(c->tile_c - u->tile_c) == 1) {
            weedy_fire_nitro(rt, b, c, u, (int32_t)lround(sh_kit_bb(u, "force", 2.0)) + 1);
        }
    }
}

static bool kit_char_400_weedy(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = oc_sel_skill(ctx, "skchr_weedy_1", "skchr_weedy_2", "skchr_weedy_3", 3);
    OcUnitAux *aux = oc_aux_get(b, u, true);
    if (!aux) return false;
    aux->i[0] = sel;
    aux->i[1] = -1;
    aux->last_attacks = u->stat_attacks;

    bool mod_x2 = oc_has_mod(ctx, "uniequip_002_weedy", 2);
    bool mod_y = oc_has_mod(ctx, "uniequip_003_weedy", 1);
    bool mod_y3 = oc_has_mod(ctx, "uniequip_003_weedy", 3);

    aux->f[2] = mod_x2 ? 2.0 : 3.0; /* cannon SP interval */
    aux->f[3] = mod_x2 ? 0.20 : 0.0; /* cannon adjacent ATK */
    aux->f[4] = mod_y3 ? 27.0 : 35.0; /* cannon respawn */
    aux->i[3] = (int32_t)floor(sh_kit_trait_bb(u, "cnt", mod_y ? 2.0 : 0.0));
    aux->i[4] = (int32_t)floor(sh_kit_trait_bb(u, "base_force_level", mod_y ? 1.0 : 0.0));

    oc_hook(ctx, SH_HOOK_TICK, weedy_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 5.0), oc_init_sp(u, 0.0), true, NULL, weedy_s1_atk, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.25);
        sb.bat_pct = sh_kit_bb(u, "base_attack_time", 2.20);
        sb.range_extend = sh_kit_bb(u, "ability_range_forward_extend", 2.0);
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            oc_sp_cost(u, 60.0), oc_init_sp(u, 0.0), 0.0, &sb,
            weedy_s2_start, weedy_s2_end, NULL, NULL);
    } else {
        ShSkillRuntime *sk = sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_CUSTOM_RANGE, SH_SP_TIME,
            oc_sp_cost(u, 35.0), oc_init_sp(u, 20.0), false, weedy_s3_start, NULL, NULL);
        oc_set_trigger_grid(sk, OC_GRID_4_1, 5);
    }
    return true;
}

/* =========================================================================
 * 23/26. Wis'adel (char_1035_wisdel) — op-wisdel.js
 * Flinger Sniper (ground-only splash 0.9 + 1 aftershock, BOM-X: 2 aftershocks).
 * BOM-X: 2 aftershocks; stage 3 T1 main_atk_scale 1.25, bomb_atk_scale 1.85.
 * T1: Main target x1.15 (1.25) & attaches Afterimage mark (wisdel:mark); each
 *     aftershock on surviving marked enemy rolls 15% (S3 100%) to detonate:
 *     removes mark, 1.60 (1.85) ATK phys AoE (r=1.1, hits air) + 1s stun.
 * T2: On deploy summons 1 Revenant's Shadow (token_10035_wisdel_wward, max 3,
 *     no-heal, no normal attack, grants Wis'adel camou while on x-5; shadow's
 *     5 SP auto skill blasts unmarked ground enemy in Wis'adel's range for arts
 *     + 1s sluggish + attaches mark + gains 0..2 SP).
 * S1: Charges, next attack splash 1.1, +2 extra aftershocks, stuns all hit.
 * S2: Overdrive duration 25s, +ATK, -BAT, 3 targets; at 50% enters Overdrive
 *     (each attack fires 4 random rounds at atk_scale_ol with aftershocks).
 * S3: SP_FULL, 6 ammo: immediately summons 2 shadows (1st with +3 SP), +ATK,
 *     +BAT, can_hit_fly, splash 2.5, atk_scale_3, aftershocks 100% detonate mark!
 * ========================================================================= */

typedef struct WisdelShockTask {
    bool active;
    int32_t unit_slot;
    int32_t unit_id;
    int32_t main_slot;
    int32_t main_id;
    double x;
    double y;
    double radius;
    double atk_scale;
    double shock_scale;
    double prob;
    double stun;
} WisdelShockTask;

#define WISDEL_SHOCK_CAP 256
static WisdelShockTask g_wisdel_shocks[WISDEL_SHOCK_CAP];

static void wisdel_mark_key(const ShUnit *host, char *buf, size_t cap) {
    snprintf(buf, cap, "wisdel:mark:%d", host->id);
}

static void wisdel_mark_enemy(ShBattle *b, ShUnit *host, int32_t eslot) {
    if (!b || !sh_kit_unit_up(host) || !oc_valid_slot(b, eslot) || !b->units[eslot].alive) return;
    char mtag[48];
    wisdel_mark_key(host, mtag, sizeof(mtag));
    if (!sh_kit_has_buff(b, eslot, mtag)) {
        ShKitBuffSpec mk = {0};
        sh_kit_add_buff(b, eslot, host->slot, mtag, &mk);
    }
}

static void wisdel_detonate(ShBattle *b, ShUnit *u, OcUnitAux *aux, int32_t eslot) {
    char mtag[48];
    wisdel_mark_key(u, mtag, sizeof(mtag));
    sh_kit_remove_buff_tag(b, eslot, mtag);
    ShUnit *e = &b->units[eslot];
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_radius(b, u->slot, e->x, e->y, aux->f[4], true, false, false, foes, SH_MAX_ENEMIES);
    ShKitDmgOpts opts;
    sh_kit_dmg_opts_default(&opts, SH_DMG_PHYS, aux->f[2]);
    opts.is_splash = true;
    aux->bits |= 8u;
    for (int32_t i = 0; i < fn; i++) {
        sh_kit_deal_damage(b, u->slot, foes[i], &opts);
        if (b->units[foes[i]].alive && aux->f[3] > 0.0) {
            sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_STUN, aux->f[3], 0.0);
        }
    }
    aux->bits &= ~8u;
}

static void wisdel_shock_cb(ShBattle *b, uint32_t sched_id, int32_t fire_count, void *ud) {
    (void)sched_id; (void)fire_count;
    int32_t idx = (int32_t)(intptr_t)ud;
    if (idx < 0 || idx >= WISDEL_SHOCK_CAP || !g_wisdel_shocks[idx].active) return;
    WisdelShockTask t = g_wisdel_shocks[idx];
    g_wisdel_shocks[idx].active = false;
    if (!b || !oc_valid_slot(b, t.unit_slot) || b->units[t.unit_slot].id != t.unit_id) return;
    ShUnit *u = &b->units[t.unit_slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux || !sh_kit_unit_up(u)) return;

    char mtag[48];
    wisdel_mark_key(u, mtag, sizeof(mtag));
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_radius(b, u->slot, t.x, t.y, t.radius, false, true, false, foes, SH_MAX_ENEMIES);
    aux->bits |= 8u;
    for (int32_t i = 0; i < fn; i++) {
        int32_t es = foes[i];
        double boost = (es == t.main_slot && b->units[es].id == t.main_id) ? aux->f[1] : 1.0;
        ShKitDmgOpts opts;
        sh_kit_dmg_opts_default(&opts, SH_DMG_PHYS, t.atk_scale * t.shock_scale * boost);
        opts.is_splash = true;
        sh_kit_deal_damage(b, u->slot, es, &opts);
        if (!b->units[es].alive) continue;
        if (t.stun > 0.0) sh_kit_apply_status(b, es, u->slot, SH_STATUS_STUN, t.stun, 0.0);
        if (t.prob > 0.0 && sh_kit_has_buff(b, es, mtag) &&
            (t.prob >= 1.0 || sh_rng_next(&b->rng) < t.prob)) {
            wisdel_detonate(b, u, aux, es);
        }
    }
    aux->bits &= ~8u;
}

static void wisdel_schedule_shocks(ShBattle *b, ShUnit *u, int32_t main_slot,
                                   int32_t count, double atk_scale, double shock_scale,
                                   double radius, double prob, double stun) {
    if (!b || !b->hooks || !oc_valid_slot(b, main_slot)) return;
    double x = b->units[main_slot].x, y = b->units[main_slot].y;
    int32_t mid = b->units[main_slot].id;
    for (int32_t i = 1; i <= count; i++) {
        for (int32_t k = 0; k < WISDEL_SHOCK_CAP; k++) {
            if (!g_wisdel_shocks[k].active) {
                g_wisdel_shocks[k].active = true;
                g_wisdel_shocks[k].unit_slot = u->slot;
                g_wisdel_shocks[k].unit_id = u->id;
                g_wisdel_shocks[k].main_slot = main_slot;
                g_wisdel_shocks[k].main_id = mid;
                g_wisdel_shocks[k].x = x;
                g_wisdel_shocks[k].y = y;
                g_wisdel_shocks[k].radius = radius;
                g_wisdel_shocks[k].atk_scale = atk_scale;
                g_wisdel_shocks[k].shock_scale = shock_scale;
                g_wisdel_shocks[k].prob = prob;
                g_wisdel_shocks[k].stun = stun;
                sh_sched_after(b->hooks, b->time, 0.3 * (double)i, wisdel_shock_cb,
                               (void *)(intptr_t)k, u->slot, false);
                break;
            }
        }
    }
}

static bool wisdel_pick_shadow_tile(const ShBattle *b, const ShUnit *u, int32_t *out_r, int32_t *out_c) {
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g || u->ally_idx < 0 || !b->ally_ranges) return false;
    const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    int32_t best_r = -1, best_c = -1;
    double best_d = 1e30;
    for (int32_t i = 0; i < ar->range_key_count; i++) {
        int32_t k = ar->range_keys[i];
        int32_t r = k / SH_COLS, c = k % SH_COLS;
        if (!sh_grid_in_rect(g, r, c)) continue;
        ShTile t = g->tiles[k];
        if (t.build != SH_BUILD_RANGED && t.build != SH_BUILD_ALL) continue;
        if (oc_unit_at(b, r, c) >= 0) continue;
        double d = sh_hypot_fast((double)(r - u->tile_r), (double)(c - u->tile_c));
        if (d < best_d - 1e-9 ||
            (fabs(d - best_d) <= 1e-9 && (best_r < 0 || r < best_r || (r == best_r && c < best_c)))) {
            best_d = d;
            best_r = r;
            best_c = c;
        }
    }
    if (best_r >= 0) { *out_r = best_r; *out_c = best_c; return true; }
    return false;
}

static void wisdel_summon_shadows(ShKitRuntime *rt, ShBattle *b, ShUnit *u, int32_t n, double first_sp) {
    if (!rt || !b || !u) return;
    ShOpKitState *st = sh_kit_state(rt, u->slot);
    if (!st) return;
    sh_kit_prune_linked(b, st);
    for (int32_t i = 0; i < n; i++) {
        if (st->linked_count >= 3) return;
        int32_t tr = u->tile_r, tc = u->tile_c;
        if (!wisdel_pick_shadow_tile(b, u, &tr, &tc) &&
            !sh_kit_free_tile_around(b, u, true, false, &tr, &tc) &&
            !sh_kit_free_tile_around(b, u, false, false, &tr, &tc)) {
            return;
        }
        ShTokenSpec ts;
        sh_token_spec_init(&ts, SH_TOK_SUMMON_RANGED);
        ts.ground = false;
        ts.deploy_limit = 3;
        ts.leaves_with_owner = false;
        ts.copy_owner_stats = true;
        ts.owner_hp_scale = 1.0;
        ts.owner_atk_scale = 0.75;
        ts.profile.no_attack = true;
        int32_t sslot = sh_kit_spawn_token(rt, u->slot, "token_10035_wisdel_wward", tr, tc, (ShDir)u->dir, &ts);
        if (sslot < 0) return;
        ShKitBuffSpec nh = {0};
        nh.flags = SH_FLAG_NO_HEAL;
        nh.persist = true;
        sh_kit_add_buff(b, sslot, u->slot, "wisdel:shadow:noheal", &nh);
        sh_kit_link_unit(st, sslot);
        /* Store shadow SP in its own ShOpKitState.f[0] */
        ShOpKitState *sst = sh_kit_state(rt, sslot);
        if (sst) sst->f[0] = (i == 0 && first_sp > 0.0) ? first_sp : 0.0;
    }
}

static void wisdel_on_before_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt) return;
    aux->i[2] = -1;
    aux->i[3] = -1;
    aux->i[4] = -1;
    bool s2_on = (aux->i[0] == 2 && sh_kit_skill_active(rt, slot) && !sh_kit_skill_overdrive(rt, slot));
    bool s3_on = (aux->i[0] == 3 && sh_kit_skill_active(rt, slot));
    if (s2_on) {
        int32_t foes[4];
        int32_t fn = sh_kit_pick_n_targets(b, slot, NULL, 0, SH_SORT_NEAREST_GOAL, 3, false, true, foes);
        if (fn > 0) aux->i[2] = foes[0];
        if (fn > 1) aux->i[3] = foes[1];
        if (fn > 2) aux->i[4] = foes[2];
    } else {
        aux->i[2] = (hc->target_slot >= 0) ? hc->target_slot : oc_primary_enemy(b, u, s3_on, !s3_on);
    }
}

static void wisdel_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !oc_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt || (aux->bits & 8u)) return;
    if (b->units[hc->target_slot].side != SH_SIDE_ENEMY) return;
    /* Overdrive suppresses native attack hit (4 random rounds dealt in wisdel_on_tick) */
    if (aux->i[0] == 2 && sh_kit_skill_overdrive(rt, slot)) {
        hc->cancel = true;
        return;
    }
    /* T1 main_atk_scale applies PRE-DEF to main target(s) only (not splash targets) */
    if (aux->f[1] > 1.0 &&
        (hc->target_slot == aux->i[2] || hc->target_slot == aux->i[3] || hc->target_slot == aux->i[4])) {
        hc->amount *= aux->f[1];
    }
}

static void wisdel_on_death(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !oc_valid_slot(b, slot)) return;
    char mtag[48];
    wisdel_mark_key(&b->units[slot], mtag, sizeof(mtag));
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t es = b->enemy_slots[i];
        if (oc_valid_slot(b, es)) sh_kit_remove_buff_tag(b, es, mtag);
    }
}

static void wisdel_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt || !sh_kit_unit_up(u)) return;
    double dt = hc->dt > 0.0 ? hc->dt : SH_TICK;

    /* T2 on-deploy shadow */
    if (aux->last_deploy_seq != u->deploy_seq) {
        aux->last_deploy_seq = u->deploy_seq;
        wisdel_summon_shadows(rt, b, u, 1, 0.0);
    }

    char mtag[48];
    wisdel_mark_key(u, mtag, sizeof(mtag));

    /* Shadow camouflage + 5 SP shadow skill ticks */
    ShOpKitState *st = sh_kit_state(rt, slot);
    bool has_camo = false;
    if (st) {
        sh_kit_prune_linked(b, st);
        for (int32_t i = 0; i < st->linked_count; i++) {
            int32_t ss = st->linked_units[i];
            if (!oc_valid_slot(b, ss) || !sh_kit_unit_up(&b->units[ss])) continue;
            ShUnit *sh = &b->units[ss];
            if (abs(sh->tile_r - u->tile_r) + abs(sh->tile_c - u->tile_c) <= 1) has_camo = true;
            ShOpKitState *sst = sh_kit_state(rt, ss);
            if (sst && oc_can_act(b, sh)) {
                sst->f[0] += dt;
                if (sst->f[0] + 1e-9 >= 5.0) {
                    int32_t foes[SH_MAX_ENEMIES];
                    int32_t fn = sh_kit_enemies_in_range(b, slot, NULL, 0, false, true, false, foes, SH_MAX_ENEMIES);
                    if (fn > 0) {
                        int32_t pick = foes[0];
                        for (int32_t j = 0; j < fn; j++) {
                            if (!sh_kit_has_buff(b, foes[j], mtag)) { pick = foes[j]; break; }
                        }
                        sst->f[0] = (double)sh_rng_int(&b->rng, 3); /* 0..2 SP back */
                        ShKitDmgOpts sopts;
                        sh_kit_dmg_opts_default(&sopts, SH_DMG_ARTS, 1.0);
                        sopts.is_skill = true;
                        sh_kit_deal_damage(b, ss, pick, &sopts);
                        if (b->units[pick].alive) {
                            sh_kit_apply_status(b, pick, ss, SH_STATUS_SLUGGISH, 1.0, 0.0);
                            wisdel_mark_enemy(b, u, pick);
                        }
                    }
                }
            }
        }
    }
    ShKitBuffSpec cm = {0};
    cm.flags = SH_FLAG_CAMOU;
    sh_kit_hold_buff(b, slot, slot, "wisdel:camou", has_camo, &cm);

    /* Attack detection -> attach mark + schedule aftershocks (+ S2 overdrive 4 random shots) */
    if (u->stat_attacks > aux->last_attacks) {
        aux->last_attacks = u->stat_attacks;
        bool s2_ol = (aux->i[0] == 2 && sh_kit_skill_overdrive(rt, slot));
        bool s3_on = (aux->i[0] == 3 && sh_kit_skill_active(rt, slot));
        if (s2_ol) {
            int32_t foes[SH_MAX_ENEMIES];
            int32_t fn = sh_kit_enemies_in_range(b, slot, NULL, 0, false, true, false, foes, SH_MAX_ENEMIES);
            double ol_sc = sh_kit_bb(u, "attack@atk_scale_ol", 1.25);
            aux->bits |= 8u;
            for (int32_t r = 0; r < 4 && fn > 0; r++) {
                int32_t pick = sh_kit_pick_random_target(b, foes, fn);
                if (pick < 0 || !b->units[pick].alive) continue;
                ShKitDmgOpts opts;
                sh_kit_dmg_opts_default(&opts, SH_DMG_PHYS, ol_sc * aux->f[1]);
                opts.is_attack = true;
                opts.is_skill = true;
                sh_kit_deal_damage(b, slot, pick, &opts);
                wisdel_mark_enemy(b, u, pick);
                wisdel_schedule_shocks(b, u, pick, aux->i[1], ol_sc, aux->f[0], 0.9, aux->f[5], 0.0);
            }
            aux->bits &= ~8u;
        } else {
            int32_t tgt = aux->i[2] >= 0 ? aux->i[2] : oc_primary_enemy(b, u, s3_on, !s3_on);
            if (tgt >= 0) {
                wisdel_mark_enemy(b, u, tgt);
                double asc = s3_on ? sh_kit_bb(u, "attack@atk_scale_3", 2.20) : 1.0;
                double rad = s3_on ? 2.5 : 0.9;
                double prob = s3_on ? sh_kit_bb(u, "attack@prob", 1.0) : aux->f[5];
                wisdel_schedule_shocks(b, u, tgt, aux->i[1], asc, aux->f[0], rad, prob, 0.0);
            }
        }
    }
}

static void wisdel_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    int32_t tgt = oc_primary_enemy(b, u, false, true);
    if (!aux || tgt < 0) return;
    double stun = sh_kit_bb(u, "stun_duration", 1.5);
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_radius(b, u->slot, b->units[tgt].x, b->units[tgt].y, 1.1, false, true, false, foes, SH_MAX_ENEMIES);
    aux->bits |= 8u;
    for (int32_t i = 0; i < fn; i++) {
        int32_t es = foes[i];
        double sc = (es == tgt) ? aux->f[1] : 1.0;
        ShKitDmgOpts opts;
        sh_kit_dmg_opts_default(&opts, SH_DMG_PHYS, sc);
        opts.is_attack = true;
        opts.is_skill = true;
        opts.is_splash = (es != tgt);
        sh_kit_deal_damage(b, u->slot, es, &opts);
        if (stun > 0.0 && b->units[es].alive) sh_kit_apply_status(b, es, u->slot, SH_STATUS_STUN, stun, 0.0);
    }
    aux->bits &= ~8u;
    wisdel_mark_enemy(b, u, tgt);
    wisdel_schedule_shocks(b, u, tgt, aux->i[1] + 2, 1.0,
                           sh_kit_bb(u, "append_atk_scale", aux->f[0]), 1.1, aux->f[5], stun);
}

static void wisdel_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    oc_save_profile(b, u);
    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) p->max_targets = 3;
}

static void wisdel_s2_overdrive(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) {
        /* Overdrive replaces normal 3-target attack with 4 random rounds in wisdel_on_tick */
        p->max_targets = 1;
        p->dmg_mul = 0.0;
        p->splash_radius = 0.0;
    }
}

static void wisdel_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    oc_restore_profile(b, u);
}

static void wisdel_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) {
        int32_t cnt = (int32_t)floor(sh_kit_bb(u, "max_cnt", 2.0));
        wisdel_summon_shadows(rt, b, u, cnt > 0 ? cnt : 2, sh_kit_bb(u, "sp", 3.0));
    }
    oc_save_profile(b, u);
    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) {
        p->can_hit_fly = true;
        p->ground_only = false;
        p->splash_radius = 2.5;
        p->dmg_mul = sh_kit_bb(u, "attack@atk_scale_3", 2.20);
    }
}

static void wisdel_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    oc_restore_profile(b, u);
}

static bool kit_char_1035_wisdel(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = oc_sel_skill(ctx, "skchr_wisdel_1", "skchr_wisdel_2", "skchr_wisdel_3", 3);
    OcUnitAux *aux = oc_aux_get(b, u, true);
    if (!aux) return false;
    aux->i[0] = sel;
    aux->last_attacks = u->stat_attacks;
    aux->last_deploy_seq = -1;

    bool mod_x = oc_has_mod(ctx, "uniequip_002_wisdel", 1);
    bool mod_x3 = oc_has_mod(ctx, "uniequip_002_wisdel", 3);

    aux->i[1] = (mod_x || sh_kit_trait_bb(u, "attack@enable_third_attack", 0.0) > 0.0) ? 2 : 1;
    aux->f[0] = sh_kit_trait_bb(u, "attack@append_atk_scale", 0.50);
    aux->f[1] = sh_kit_talent_bb(u, 0, "attack@main_atk_scale", mod_x3 ? 1.25 : 1.15);
    aux->f[2] = sh_kit_talent_bb(u, 0, "attack@bomb_atk_scale", mod_x3 ? 1.85 : 1.60);
    aux->f[3] = sh_kit_talent_bb(u, 0, "attack@stun", 1.0);
    aux->f[4] = sh_kit_talent_bb(u, 0, "attack@range_radius", 1.1);
    aux->f[5] = sh_kit_talent_bb(u, 0, "attack@prob", 0.15);

    ShAttackProfile *p = oc_profile_mut(b, u);
    if (p) {
        p->splash_radius = 0.9;
        p->can_hit_fly = false;
        p->ground_only = true;
    }

    oc_hook(ctx, SH_HOOK_BEFORE_ATTACK, wisdel_on_before_attack, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_HIT, wisdel_on_hit, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_DEATH, wisdel_on_death, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_TICK, wisdel_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        int32_t ch = oc_is_synthetic_arena(ctx->rt, u->slot) ? 2 : 1;
        oc_setup_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            oc_sp_cost(u, 4.0), oc_init_sp(u, 0.0), ch, true,
            NULL, NULL, wisdel_s1_atk, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.65);
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", -0.7), oc_unit_bat(b, u, 2.1), false);
        sh_kit_setup_skill_overdrive(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 30.0), oc_init_sp(u, 15.0), oc_dur(u, 25.0), &sb,
            wisdel_s2_start, wisdel_s2_overdrive, wisdel_s2_end, NULL, NULL);
    } else {
        int32_t ammo = (int32_t)floor(sh_kit_bb(u, "attack@trigger_time", 6.0));
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.80);
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", 1.3), oc_unit_bat(b, u, 2.1), false);
        sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            oc_sp_cost(u, 50.0), oc_init_sp(u, 35.0), ammo > 0 ? ammo : 6, &sb,
            wisdel_s3_start, wisdel_s3_end, NULL, NULL);
    }
    return true;
}

/* =========================================================================
 * 24/26. Kirin R Yato (char_1029_yato2) — op-yato2.js
 * Executor Specialist. All 3 skills are timed on-deploy skills!
 * EXE-X: T2 +18% ATK + extra skill ATK.
 * EXE-Y: lonely +10% ATK; stage 2+ T1 25% arts rider, stacking arts dmg up,
 *        first death 0 respawn time.
 * T1: Every phys attack deals 20% (25%) ATK arts (x talent_scale in S2, x atk_scale in S3).
 * T2: +16% (18%) ATK during skill and for 10s after skill ends.
 * S1: On deploy 20s, +ASPD, 2-hit attacks (every 3rd on same target: 4-hit + 2-hit).
 * S2: On deploy 3.433s, +taunt, immune stun/freeze/sleep, no_attack, 16 timed slashes in 1-1.
 * S3: On deploy, invulnerable + untargetable + block 0 + immune stun/freeze/sleep,
 *     1s windup then dashes forward at 8 tiles/s (r=0.51, ground+air) slashing each
 *     enemy once & extending reach +0.3 per hit (min 2 -> max 5), ends 0.667s after.
 * ========================================================================= */

static const double YATO2_S2_HITS[16] = {
    0.4, 1.067, 1.133, 1.4, 1.667, 1.933, 2.0, 2.2,
    2.267, 2.633, 2.7, 2.767, 2.8, 2.867, 2.9, 2.967
};

static void yato2_deal_t1_arts(ShBattle *b, ShUnit *u, OcUnitAux *aux, int32_t eslot, double scale_mul) {
    if (!oc_valid_slot(b, eslot) || !b->units[eslot].alive || !(aux->f[0] > 0.0)) return;
    double art_mul = (aux->f[4] > 0.0 && aux->i[3] > 0) ? (1.0 + aux->f[4] * (double)aux->i[3]) : 1.0;
    ShKitDmgOpts opts;
    sh_kit_dmg_opts_default(&opts, SH_DMG_ARTS, aux->f[0] * scale_mul);
    opts.mul = art_mul;
    opts.is_talent = true;
    sh_kit_deal_damage(b, u->slot, eslot, &opts);
    if (aux->i[4] > 0 && aux->i[3] < aux->i[4]) aux->i[3]++;
}

static void yato2_end_deploy_skill(ShBattle *b, ShUnit *u, OcUnitAux *aux) {
    if (!(aux->bits & 1u)) return;
    aux->bits &= ~1u;
    oc_restore_profile(b, u);
    sh_kit_remove_buff_tag(b, u->slot, "yato2:skill");
    sh_kit_remove_buff_tag(b, u->slot, "yato2:t2");
    if (sh_kit_unit_up(u) && aux->f[1] > 0.0 && aux->f[2] > 0.0) {
        ShKitBuffSpec af = {0};
        af.atk_pct = aux->f[1];
        sh_kit_add_timed_buff(b, u->slot, u->slot, "yato2:t2:after", aux->f[2], &af);
    }
}

static void yato2_start_deploy_skill(ShBattle *b, ShUnit *u, OcUnitAux *aux) {
    aux->bits |= 1u;
    aux->i[3] = 0; /* EXE-Y arc stacks reset on deploy */
    aux->f[8] = b->time;
    aux->i[2] = 0; /* S2 slash index */
    aux->mark_count = 0;

    /* T2 skill ATK buff */
    sh_kit_remove_buff_tag(b, u->slot, "yato2:t2:after");
    if (aux->f[1] + aux->f[3] > 0.0) {
        ShKitBuffSpec t2 = {0};
        t2.atk_pct = aux->f[1] + aux->f[3];
        sh_kit_add_buff(b, u->slot, u->slot, "yato2:t2", &t2);
    }

    int32_t sel = aux->i[0];
    if (sel == 1) {
        aux->f[9] = b->time + oc_dur(u, 20.0);
        ShKitBuffSpec sb = {0};
        sb.aspd = sh_kit_bb(u, "attack_speed", 45.0);
        sh_kit_add_buff(b, u->slot, u->slot, "yato2:skill", &sb);
        oc_save_profile(b, u);
        ShAttackProfile *p = oc_profile_mut(b, u);
        if (p) p->multi_hit = 2;
    } else if (sel == 2) {
        aux->f[9] = b->time + 3.433;
        ShKitBuffSpec sb = {0};
        sb.taunt = sh_kit_bb(u, "taunt_level", 1.0);
        sh_kit_add_buff(b, u->slot, u->slot, "yato2:skill", &sb);
        oc_save_profile(b, u);
        ShAttackProfile *p = oc_profile_mut(b, u);
        if (p) p->no_attack = true;
    } else {
        aux->f[9] = b->time + 10.0;
        ShKitBuffSpec sb = {0};
        sb.flags = SH_FLAG_INVULNERABLE | SH_FLAG_UNTARGETABLE;
        sb.block_cnt = -99.0;
        sh_kit_add_buff(b, u->slot, u->slot, "yato2:skill", &sb);
        oc_release_all_blocked(b, u);
        oc_save_profile(b, u);
        ShAttackProfile *p = oc_profile_mut(b, u);
        if (p) p->no_attack = true;
        aux->bits &= ~(2u | 4u); /* launched, done */
        aux->f[10] = b->time + 1.0; /* launch_at */
        aux->f[11] = 0.0; /* travel */
        aux->f[12] = sh_kit_bb(u, "min_dist", 2.0); /* reach */
        aux->f[13] = INFINITY; /* end_at */
    }
}

static void yato2_on_before_status(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->target_slot != slot) return;
    OcUnitAux *aux = oc_aux_get(b, &b->units[slot], false);
    if (!aux || !(aux->bits & 1u) || (aux->i[0] != 2 && aux->i[0] != 3)) return;
    if (hc->status == SH_STATUS_STUN || hc->status == SH_STATUS_FREEZE || hc->status == SH_STATUS_SLEEP) {
        hc->cancel = true;
    }
}

static void yato2_on_death(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    yato2_end_deploy_skill(b, u, aux);
    if ((aux->bits & 16u) && !(aux->bits & 32u)) {
        aux->bits |= 32u;
        u->respawn_at = b->time; /* EXE-Y stage 2+ first death 0 respawn */
    }
}

static void yato2_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux || !sh_kit_unit_up(u)) return;
    double dt = hc->dt > 0.0 ? hc->dt : SH_TICK;

    if (aux->last_deploy_seq != u->deploy_seq) {
        aux->last_deploy_seq = u->deploy_seq;
        yato2_start_deploy_skill(b, u, aux);
    }

    if (aux->f[5] > 0.0) {
        ShKitBuffSpec lb = {0};
        lb.atk_pct = aux->f[5];
        sh_kit_hold_buff(b, slot, slot, "trait:yato2:lonely", oc_no_operator_beside(b, u), &lb);
    }

    /* Native attack -> T1 arts rider + S1 3rd-attack 4-hit cycle */
    if (u->stat_attacks > aux->last_attacks) {
        aux->last_attacks = u->stat_attacks;
        int32_t tgt = oc_primary_enemy(b, u, false, true);
        if (tgt >= 0) {
            int32_t mult = 1;
            if ((aux->bits & 1u) && aux->i[0] == 1) {
                aux->i[5]++;
                if (aux->i[5] % 3 == 0) {
                    /* Extra 2 hits for 4-hit burst */
                    ShKitDmgOpts popts;
                    sh_kit_dmg_opts_default(&popts, SH_DMG_PHYS, 1.0);
                    popts.is_attack = true;
                    sh_kit_deal_damage(b, slot, tgt, &popts);
                    sh_kit_deal_damage(b, slot, tgt, &popts);
                    mult = 4;
                } else {
                    mult = 2;
                }
            }
            for (int32_t k = 0; k < mult && b->units[tgt].alive; k++) {
                yato2_deal_t1_arts(b, u, aux, tgt, 1.0);
            }
        }
    }

    if (!(aux->bits & 1u)) return;

    if (aux->i[0] == 1) {
        if (b->time + 1e-9 >= aux->f[9]) yato2_end_deploy_skill(b, u, aux);
    } else if (aux->i[0] == 2) {
        double elapsed = b->time - aux->f[8] + 1e-9;
        double sc = sh_kit_bb(u, "atk_scale", 1.15);
        double tsc = sh_kit_bb(u, "talent_scale", 1.15);
        while (aux->i[2] < 16 && YATO2_S2_HITS[aux->i[2]] <= elapsed) {
            aux->i[2]++;
            int32_t foes[SH_MAX_ENEMIES];
            int32_t fn = sh_kit_enemies_in_range(b, slot, NULL, 0, false, true, false, foes, SH_MAX_ENEMIES);
            ShKitDmgOpts opts;
            sh_kit_dmg_opts_default(&opts, SH_DMG_PHYS, sc);
            opts.is_attack = true;
            opts.is_skill = true;
            for (int32_t i = 0; i < fn; i++) {
                if (!b->units[foes[i]].alive) continue;
                sh_kit_deal_damage(b, slot, foes[i], &opts);
                yato2_deal_t1_arts(b, u, aux, foes[i], tsc);
            }
        }
        if (b->time + 1e-9 >= aux->f[9]) yato2_end_deploy_skill(b, u, aux);
    } else if (aux->i[0] == 3) {
        if (!(aux->bits & 2u) && b->time + 1e-9 >= aux->f[10]) {
            aux->bits |= 2u;
        } else if ((aux->bits & 2u) && !(aux->bits & 4u)) {
            int32_t dr = 0, dc = 0;
            sh_dir_vec((ShDir)u->dir, &dr, &dc);
            double max_d = sh_kit_bb(u, "max_dist", 5.0);
            double unit_d = sh_kit_bb(u, "dist_unit", 0.3);
            double sc = sh_kit_bb(u, "atk_scale", 3.50);
            aux->f[11] = fmin(aux->f[12], aux->f[11] + 8.0 * dt);
            double x = u->x + (double)dc * aux->f[11];
            double y = u->y + (double)dr * aux->f[11];
            const ShGrid *g = sh_battle_grid_ro(b);
            bool off = g && (x < (double)g->rect.c0 - 0.5 || y < (double)g->rect.r0 - 0.5 ||
                             x > (double)g->rect.c1 + 0.5 || y > (double)g->rect.r1 + 0.5);
            if (!off) {
                int32_t foes[SH_MAX_ENEMIES];
                int32_t fn = sh_kit_enemies_in_radius(b, slot, x, y, 0.61, true, false, false, foes, SH_MAX_ENEMIES);
                ShKitDmgOpts opts;
                sh_kit_dmg_opts_default(&opts, SH_DMG_PHYS, sc);
                opts.is_attack = true;
                opts.is_skill = true;
                for (int32_t i = 0; i < fn; i++) {
                    int32_t eid = b->units[foes[i]].id;
                    bool seen = false;
                    for (int32_t m = 0; m < aux->mark_count; m++) {
                        if (aux->marks[m].enemy_id == eid) { seen = true; break; }
                    }
                    if (seen) continue;
                    if (aux->mark_count < OC_MARK_CAP) aux->marks[aux->mark_count++].enemy_id = eid;
                    sh_kit_deal_damage(b, slot, foes[i], &opts);
                    yato2_deal_t1_arts(b, u, aux, foes[i], sc);
                    aux->f[12] = fmin(max_d, aux->f[12] + unit_d);
                }
            }
            if (off || aux->f[11] >= aux->f[12] - 1e-9) {
                aux->bits |= 4u;
                aux->f[13] = b->time + 0.667;
            }
        }
        if (((aux->bits & 4u) && b->time + 1e-9 >= aux->f[13]) || b->time + 1e-9 >= aux->f[9]) {
            yato2_end_deploy_skill(b, u, aux);
        }
    }
}

static bool kit_char_1029_yato2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = oc_sel_skill(ctx, "skchr_yato2_1", "skchr_yato2_2", "skchr_yato2_3", 3);
    OcUnitAux *aux = oc_aux_get(b, u, true);
    if (!aux) return false;
    aux->i[0] = sel;
    aux->last_attacks = u->stat_attacks;
    aux->last_deploy_seq = -1;

    bool mod_x2 = oc_has_mod(ctx, "uniequip_002_yato2", 2);
    bool mod_y = oc_has_mod(ctx, "uniequip_003_yato2", 1);
    bool mod_y2 = oc_has_mod(ctx, "uniequip_003_yato2", 2);

    aux->f[0] = sh_kit_talent_bb(u, 0, "attack@atk_scale_1", mod_y2 ? 0.25 : 0.20);
    aux->f[1] = sh_kit_talent_bb(u, 1, "atk", mod_x2 ? 0.18 : 0.16);
    aux->f[2] = sh_kit_talent_bb(u, 1, "duration", 10.0);
    aux->f[3] = sh_kit_talent_bb(u, 1, "yato2_e_002[atk].atk", mod_x2 ? 0.10 : 0.0);
    aux->f[4] = opc_hidden_bb(ctx->rt, u, "damage_up", mod_y2 ? 0.05 : 0.0);
    aux->i[4] = (int32_t)floor(opc_hidden_bb(ctx->rt, u, "max_stack_cnt", mod_y2 ? 10.0 : 0.0));
    aux->f[5] = sh_kit_trait_bb(u, "atk", mod_y ? 0.10 : 0.0);
    if (mod_y2) aux->bits |= 16u; /* free first respawn */

    oc_hook(ctx, SH_HOOK_BEFORE_STATUS, yato2_on_before_status, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_DEATH, yato2_on_death, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_TICK, yato2_on_tick, (void *)(intptr_t)u->slot, 0, false);

    sh_kit_setup_skill_passive(ctx->rt, u->slot, NULL, NULL, NULL, NULL);
    return true;
}

/* =========================================================================
 * 25/26. Eunectes (char_416_zumama) — op-zumama.js
 * Duelist Defender (block 1, melee physical; noSp while blocking 0 unless module).
 * HES-X: sp_recover_ratio -0.80 instead of noSp; T2 +0.55 SP/s while blocking.
 * HES-Y: sp_recover_ratio -0.999, +15% ATK/DEF while blocking; T1 125%/30%.
 * RA-A: sandbox parts ignored; trait sp_recover_ratio -1.0.
 * T1: Polled 0.1s: HP > 50% -> atk_scale_mul 1.15 (1.25); HP <= 50% -> protect 20% (30%).
 * T2: +0.2 (0.55) SP/s while blocking.
 * S1: Passive permanent +ATK/+DEF.
 * S2: Duration, +ATK, +0.4s BAT, continuously stuns blocked enemies.
 * S3: Duration, +ATK/+DEF/+block, +hp_regen_ratio; stuns self 5s on end.
 * ========================================================================= */

static void zumama_sync_toggles(ShBattle *b, ShUnit *u, OcUnitAux *aux) {
    if (!b || !u || !aux || !sh_kit_unit_up(u)) return;
    int32_t slot = u->slot;
    bool blocking = (u->blocking_count > 0);
    /* Trait: Duelist SP restriction when not blocking (explicit mul_mask so 0.0x is applied) */
    if (aux->i[1] == 0) {
        ShKitBuffSpec ns = {0};
        ns.flags = SH_FLAG_NO_SP;
        sh_kit_hold_buff(b, slot, slot, "trait:zumama:duel", !blocking, &ns);
    } else {
        if (!blocking) {
            ShKitBuffSpec sm = {0};
            ShBuff bf;
            sh_kit_buff_spec_to_buff(&sm, "trait:zumama:duel", INFINITY, slot, &bf);
            bf.mul_mask |= (1u << SH_MUL_SP_RECOVERY);
            bf.mul_vals[SH_MUL_SP_RECOVERY] = fmax(0.0, 1.0 + aux->f[4]);
            sh_unit_add_buff(b, u, &bf);
        } else {
            sh_kit_remove_buff_tag(b, slot, "trait:zumama:duel");
        }
    }
    /* HES-Y blocking ATK/DEF */
    if (aux->f[5] > 0.0 || aux->f[6] > 0.0) {
        ShKitBuffSpec bb_sp = {0};
        bb_sp.atk_pct = aux->f[5];
        bb_sp.def_pct = aux->f[6];
        sh_kit_hold_buff(b, slot, slot, "trait:zumama:block", blocking, &bb_sp);
    }
    /* T2 blocking SP recovery */
    if (aux->f[3] > 0.0) {
        ShKitBuffSpec t2 = {0};
        t2.sp_recovery_flat = aux->f[3];
        sh_kit_hold_buff(b, slot, slot, "talent:zumama:fight", blocking, &t2);
    }
}

static void zumama_check_t1(ShBattle *b, ShUnit *u, OcUnitAux *aux) {
    if (!b || !u || !aux || !sh_kit_unit_up(u)) return;
    int32_t slot = u->slot;
    bool high = oc_hp_ratio(b, u) > aux->f[0] + 1e-9;
    ShKitBuffSpec vl = {0};
    vl.atk_scale_mul = aux->f[1];
    sh_kit_hold_buff(b, slot, slot, "talent:zumama:valor", high && aux->f[1] > 1.0, &vl);
    if (!high && aux->f[2] > 0.0) sh_kit_apply_protect(b, slot, aux->f[2], 0.15, slot);
}

static void zumama_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    zumama_sync_toggles(b, u, aux);
    zumama_check_t1(b, u, aux);
}

static void zumama_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux || !sh_kit_unit_up(u)) return;
    double dt = hc->dt > 0.0 ? hc->dt : SH_TICK;

    zumama_sync_toggles(b, u, aux);
    /* T1 polled every 0.1s */
    aux->f[8] += dt;
    if (aux->f[8] + 1e-9 >= 0.1) {
        aux->f[8] -= 0.1;
        if (aux->f[8] < 0.0) aux->f[8] = 0.0;
        zumama_check_t1(b, u, aux);
    }
}

static void zumama_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)dt; (void)ud;
    if (u->ally_idx < 0 || !b->ally_ranges) return;
    const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    for (int32_t i = 0; i < u->blocking_count; i++) {
        int32_t es = ar->blocking[i];
        if (oc_valid_slot(b, es) && b->units[es].alive && b->units[es].blocked_by == u->slot) {
            sh_kit_apply_status(b, es, u->slot, SH_STATUS_STUN, 0.1, 0.0);
        }
    }
}

static void zumama_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    double st = sh_kit_bb(u, "stun", 5.0);
    if (sh_kit_unit_up(u) && st > 0.0) {
        sh_kit_apply_status(b, u->slot, u->slot, SH_STATUS_STUN, st, 0.0);
    }
}

static bool kit_char_416_zumama(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = oc_sel_skill(ctx, "skchr_zumama_1", "skchr_zumama_2", "skchr_zumama_3", 3);
    OcUnitAux *aux = oc_aux_get(b, u, true);
    if (!aux) return false;
    aux->i[0] = sel;

    bool mod_x = oc_has_mod(ctx, "uniequip_002_zumama", 1);
    bool mod_x3 = oc_has_mod(ctx, "uniequip_002_zumama", 3);
    bool mod_y = oc_has_mod(ctx, "uniequip_003_zumama", 1);
    bool mod_y3 = oc_has_mod(ctx, "uniequip_003_zumama", 3);
    bool mod_ra = oc_has_mod(ctx, "uniequip_004_zumama", 1);

    aux->i[1] = (mod_x || mod_y || mod_ra) ? 1 : 0;
    aux->f[0] = sh_kit_talent_bb(u, 0, "hp_ratio", 0.50);
    aux->f[1] = sh_kit_talent_bb(u, 0, "atk_scale", mod_y3 ? 1.25 : 1.15);
    aux->f[2] = sh_kit_talent_bb(u, 0, "damage_resistance", mod_y3 ? 0.30 : 0.20);
    /* RA-A sandbox talent upgrade (+0.4) does not apply outside sandbox mode */
    aux->f[3] = mod_ra ? 0.20 : sh_kit_talent_bb(u, 1, "sp_recovery_per_sec", mod_x3 ? 0.55 : 0.20);
    aux->f[4] = sh_kit_trait_bb(u, "sp_recover_ratio", mod_ra ? -1.0 : (mod_y ? -0.999 : (mod_x ? -0.80 : 0.0)));
    aux->f[5] = sh_kit_trait_bb(u, "atk", mod_y ? 0.15 : 0.0);
    aux->f[6] = sh_kit_trait_bb(u, "def", mod_y ? 0.15 : 0.0);
    aux->f[8] = 0.1;

    oc_hook(ctx, SH_HOOK_DEPLOY, zumama_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_TICK, zumama_on_tick, (void *)(intptr_t)u->slot, 0, false);
    zumama_sync_toggles(b, u, aux);
    zumama_check_t1(b, u, aux);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.35);
        sb.def_pct = sh_kit_bb(u, "def", 0.35);
        sh_kit_setup_skill_passive(ctx->rt, u->slot, &sb, NULL, NULL, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.10);
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", 0.4), oc_unit_bat(b, u, 1.6), false);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 30.0), oc_init_sp(u, 15.0), oc_dur(u, 18.0), &sb,
            NULL, NULL, zumama_s2_tick, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 2.30);
        sb.def_pct = sh_kit_bb(u, "def", 1.80);
        sb.block_cnt = sh_kit_bb(u, "block_cnt", 2.0);
        sb.hp_regen_ratio = sh_kit_bb(u, "hp_recovery_per_sec_by_max_hp_ratio", 0.07);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 45.0), oc_init_sp(u, 25.0), oc_dur(u, 35.0), &sb,
            NULL, zumama_s3_end, NULL, NULL);
    }
    return true;
}

/* =========================================================================
 * 26/26. Zuo Le (char_4121_zuole) — op-zuole.js
 * Soloblade Guard (unhealable by others; heals self 70 per damage dealt).
 * SBL-X: protect 25% when HP < 50% (reset 0.1s on S2); T1 +70 ASPD / +2.3 SP/s at 50%.
 * SBL-Y: once-per-deploy fatal revive +30% HP; T2 85% prob <50% + x1.20 dmg on proc.
 * T1: Berserk scaling ASPD (+50/+70) & SP recovery (+2.0/+2.3/s) with lost HP.
 * T2: On damage dealt, 23% (75%/85% if HP < 50%) chance to gain +1 SP (+ SBL-Y x1.20).
 * S1: 2 charges, atk_scale phys; HP < 80% +1 extra strike, HP < 50% +2 extra strikes.
 * S2: Duration 12s, +ATK, +block, hitAllBlocked; loses 50% current HP (min 1 HP),
 *     gains barrier (capped at max_scale * maxHP), decays -200/s after S2 ends.
 * S3: Instant 7 slashes in 3-2 (up to 3 enemies, air ok), last slash x bonus + stun;
 *     trait heal turns into barrier (heal_val * shield_scale per hit, 15s).
 * ========================================================================= */

static void zuole_gain_s3_barrier(ShBattle *b, ShUnit *u, const OcUnitAux *aux) {
    double cap = sh_unit_stats_fast(b, u)->max_hp * sh_kit_bb(u, "max_scale", 2.0);
    double add = aux->f[0] * sh_kit_bb(u, "shield_scale", 1.80);
    double dur = sh_kit_bb(u, "shield_duration", 15.0);
    ShBuff *cur = oc_find_buff_mut(b, u, "skill:zuole:barrier3");
    double val = fmin(cap, (cur ? cur->shield : 0.0) + add);
    if (!(val > 0.0)) return;
    if (cur) {
        cur->shield = val;
        cur->time_left = dur;
        cur->duration = dur;
        sh_unit_mark_dirty(u);
    } else {
        sh_kit_add_shield(b, u->slot, u->slot, "skill:zuole:barrier3", val, dur, 0u);
    }
}

static void zuole_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !oc_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    if (b->units[hc->target_slot].side != SH_SIDE_ENEMY || hc->dmg_type == SH_DMG_ELEMENTAL) return;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt) return;

    double prob = (oc_hp_ratio(b, u) < aux->f[6]) ? aux->f[5] : aux->f[4];
    if (prob > 0.0 && sh_rng_next(&b->rng) < prob) {
        sh_kit_grant_sp(rt, slot, 1.0, SH_SP_REASON_GRANT);
        if (aux->f[7] > 1.0) hc->amount *= aux->f[7];
    }
}

static void zuole_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !oc_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    if (!sh_kit_unit_up(u) || b->units[hc->target_slot].side != SH_SIDE_ENEMY) return;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    if (aux->bits & 1u) {
        zuole_gain_s3_barrier(b, u, aux);
    } else if (aux->f[0] > 0.0) {
        sh_kit_heal(b, slot, slot, aux->f[0], false, 0.0, true);
    }
}

static void zuole_on_fatal(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || hc->prevented) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux || !(aux->f[10] > 0.0) || aux->i[1] == u->deploy_seq) return;
    hc->prevented = true;
    aux->i[1] = u->deploy_seq;
    double heal = sh_unit_stats_fast(b, u)->max_hp * aux->f[10];
    sh_kit_heal(b, slot, slot, heal, false, 0.0, true);
}

static void zuole_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !oc_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OcUnitAux *aux = oc_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt || !sh_kit_unit_up(u)) return;
    double dt = hc->dt > 0.0 ? hc->dt : SH_TICK;

    /* T1 Berserk scaling */
    double hr = oc_hp_ratio(b, u);
    double denom = fmax(1e-6, 1.0 - aux->f[3]);
    double f = (1.0 - hr) / denom;
    if (f < 0.0) f = 0.0;
    if (f > 1.0) f = 1.0;
    if (f > 1e-6) {
        ShKitBuffSpec bk = {0};
        bk.aspd = aux->f[1] * f;
        bk.sp_recovery_flat = aux->f[2] * f;
        sh_kit_add_buff(b, slot, slot, "talent:zuole:berserk", &bk);
    } else {
        sh_kit_remove_buff_tag(b, slot, "talent:zuole:berserk");
    }

    /* SBL-X Protect below hp_ratio (except 0.1s after S2 start) */
    if (aux->f[8] > 0.0 && aux->f[9] > 0.0 && b->time >= aux->f[12] - 1e-9 && hr < aux->f[8]) {
        sh_kit_apply_protect(b, slot, aux->f[9], SH_KIT_PROTECT_TICK_HOLD, slot);
    }

    /* S2 barrier decay after S2 ends */
    if (!(aux->i[0] == 2 && sh_kit_skill_active(rt, slot))) {
        ShBuff *b2 = oc_find_buff_mut(b, u, "skill:zuole:barrier2");
        if (b2) {
            aux->f[11] += dt;
            if (aux->f[11] + 1e-9 >= 1.0) {
                aux->f[11] -= 1.0;
                double dec = sh_kit_bb(u, "shield_decrease", -200.0);
                b2->shield = fmax(0.0, b2->shield + dec);
                sh_unit_mark_dirty(u);
                if (b2->shield <= 1e-9) sh_kit_remove_buff_tag(b, slot, "skill:zuole:barrier2");
            }
        }
    }
}

static void zuole_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t tgt = oc_primary_enemy(b, u, false, true);
    if (tgt < 0) return;
    double r = oc_hp_ratio(b, u);
    int32_t extra = (r < sh_kit_bb(u, "hp_ratio_double", 0.80) ? 1 : 0) +
                    (r < sh_kit_bb(u, "hp_ratio_tripple", 0.50) ? 1 : 0);
    ShKitDmgOpts opts;
    sh_kit_dmg_opts_default(&opts, SH_DMG_PHYS, sh_kit_bb(u, "atk_scale", 1.75));
    opts.is_attack = true;
    opts.is_skill = true;
    for (int32_t i = 0; i < 1 + extra && b->units[tgt].alive; i++) {
        sh_kit_deal_damage(b, u->slot, tgt, &opts);
    }
}

static void zuole_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    oc_save_profile(b, u);
    oc_sync_hit_all_blocked(b, u);

    double loss = fmin(u->hp * sh_kit_bb(u, "hp_ratio", 0.50), u->hp - 1.0);
    if (loss > 0.0) sh_deal_hp_lose(b, u->slot, u->slot, loss);

    double max_hp = sh_unit_stats_fast(b, u)->max_hp;
    double cap = max_hp * sh_kit_bb(u, "max_scale", 2.0);
    double add = max_hp * sh_kit_bb(u, "scale", 0.65);
    ShBuff *cur = oc_find_buff_mut(b, u, "skill:zuole:barrier2");
    if (cur) {
        cur->shield = fmin(cap, cur->shield + add);
        sh_unit_mark_dirty(u);
    } else if (add > 0.0) {
        sh_kit_add_shield(b, u->slot, u->slot, "skill:zuole:barrier2", fmin(cap, add), INFINITY, 0u);
    }
    if (aux) {
        aux->f[11] = 0.0;
        aux->f[12] = b->time + 0.1; /* SBL-X protect reset */
    }
    ShBuff *held = oc_find_buff_mut(b, u, "protect");
    if (held && held->source_uid == u->slot) {
        sh_kit_remove_buff_tag(b, u->slot, "protect");
    }
}

static void zuole_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)dt; (void)ud;
    oc_sync_hit_all_blocked(b, u);
}

static void zuole_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    oc_restore_profile(b, u);
}

static void zuole_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    OcUnitAux *aux = oc_aux_get(b, u, false);
    if (!aux) return;
    int32_t times = (int32_t)floor(sh_kit_bb(u, "times", 7.0));
    if (times < 1) times = 7;
    if (times > 12) times = 12;
    double sc = sh_kit_bb(u, "atk_scale", 1.80);
    double last_mul = sh_kit_bb(u, "last_atk_bonus", 1.60);
    double stun = sh_kit_bb(u, "stun", 4.0);

    aux->bits |= 1u; /* S3 active: trait heal turns into barrier */
    for (int32_t i = 1; i <= times && sh_kit_unit_up(u); i++) {
        bool last = (i == times);
        int32_t foes[SH_MAX_ENEMIES];
        int32_t fn = sh_kit_pick_n_targets(b, u->slot, OC_GRID_3_2, 4, SH_SORT_NEAREST_GOAL, 3, true, false, foes);
        ShKitDmgOpts opts;
        sh_kit_dmg_opts_default(&opts, SH_DMG_PHYS, sc * (last ? last_mul : 1.0));
        opts.is_skill = true;
        for (int32_t k = 0; k < fn; k++) {
            if (!b->units[foes[k]].alive) continue;
            sh_kit_deal_damage(b, u->slot, foes[k], &opts);
            if (last && b->units[foes[k]].alive && stun > 0.0) {
                sh_kit_apply_status(b, foes[k], u->slot, SH_STATUS_STUN, stun, 0.0);
            }
        }
    }
    aux->bits &= ~1u;
}

static bool kit_char_4121_zuole(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = oc_sel_skill(ctx, "skchr_zuole_1", "skchr_zuole_2", "skchr_zuole_3", 3);
    OcUnitAux *aux = oc_aux_get(b, u, true);
    if (!aux) return false;
    aux->i[0] = sel;
    aux->i[1] = -1;
    aux->last_attacks = u->stat_attacks;

    bool mod_x = oc_has_mod(ctx, "uniequip_002_zuole", 1);
    bool mod_x3 = oc_has_mod(ctx, "uniequip_002_zuole", 3);
    bool mod_y = oc_has_mod(ctx, "uniequip_003_zuole", 1);
    bool mod_y3 = oc_has_mod(ctx, "uniequip_003_zuole", 3);

    /* Musha trait: cannot be healed by others */
    ShKitBuffSpec nh = {0};
    nh.flags = SH_FLAG_NO_HEAL;
    nh.persist = true;
    sh_kit_add_buff(b, u->slot, u->slot, "trait:zuole:musha", &nh);

    aux->f[0] = sh_kit_trait_bb(u, "value", 70.0);
    aux->f[1] = sh_kit_talent_bb(u, 0, "min_attack_speed", mod_x3 ? 70.0 : 50.0);
    aux->f[2] = sh_kit_talent_bb(u, 0, "min_sp_recovery_per_sec", mod_x3 ? 2.3 : 2.0);
    aux->f[3] = sh_kit_talent_bb(u, 0, "min_hp_ratio", mod_x3 ? 0.50 : 0.30);
    aux->f[4] = sh_kit_talent_bb(u, 1, "prob_1", 0.23);
    aux->f[5] = sh_kit_talent_bb(u, 1, "prob_2", mod_y3 ? 0.85 : 0.75);
    aux->f[6] = sh_kit_talent_bb(u, 1, "hp_ratio", 0.50);
    aux->f[7] = sh_kit_talent_bb(u, 1, "atk_scale", mod_y3 ? 1.20 : 1.0);
    aux->f[8] = mod_x ? sh_kit_talent_bb(u, 0, "hp_ratio", 0.50) : 0.0;
    aux->f[9] = mod_x ? sh_kit_talent_bb(u, 0, "damage_resistance", 0.25) : 0.0;
    aux->f[10] = mod_y ? sh_kit_trait_bb(u, "hp_ratio", 0.30) : 0.0;
    aux->f[12] = -1e9;

    oc_hook(ctx, SH_HOOK_HIT, zuole_on_hit, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_DAMAGED, zuole_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    oc_hook(ctx, SH_HOOK_FATAL, zuole_on_fatal, (void *)(intptr_t)u->slot, -60, false);
    oc_hook(ctx, SH_HOOK_TICK, zuole_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        oc_setup_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 6.0), oc_init_sp(u, 0.0), 2, true,
            NULL, NULL, zuole_s1_atk, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.90);
        sb.block_cnt = sh_kit_bb(u, "block_cnt", 1.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            oc_sp_cost(u, 12.0), oc_init_sp(u, 5.0), oc_dur(u, 12.0), &sb,
            zuole_s2_start, zuole_s2_end, zuole_s2_tick, NULL);
    } else {
        ShSkillRuntime *sk = sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_CUSTOM_RANGE, SH_SP_TIME,
            oc_sp_cost(u, 32.0), oc_init_sp(u, 20.0), false, zuole_s3_start, NULL, NULL);
        if (sk) {
            sk->no_range_extend = true;
            oc_set_trigger_grid(sk, OC_GRID_3_2, 4);
        }
    }
    return true;
}

/* =========================================================================
 * Section 27: Master Registration Entry Point (26/26 Batch 3 6-Star Kits)
 * ========================================================================= */

static void oc_reset_battle(const ShBattle *b, const ShKitRuntime *rt) {
    (void)rt;
    if (!b) return;
    for (int32_t i = 0; i < OC_AUX_CAP; i++)     if (g_oc_aux[i].in_use && g_oc_aux[i].battle == b) g_oc_aux[i].in_use = false;
    for (int32_t i = 0; i < OC_DOT_CAP; i++)     if (g_oc_dots[i].active && g_oc_dots[i].battle == b) g_oc_dots[i].active = false;
    for (int32_t i = 0; i < OC_RUPTURE_CAP; i++) if (g_oc_ruptures[i].active && g_oc_ruptures[i].battle == b) g_oc_ruptures[i].active = false;
    for (int32_t i = 0; i < OC_TRIG_CAP; i++)    if (g_oc_tocka_trigs[i].active && g_oc_tocka_trigs[i].battle == b) g_oc_tocka_trigs[i].active = false;
    for (int32_t i = 0; i < OC_CAGE_CAP; i++)    if (g_oc_cages[i].active && g_oc_cages[i].battle == b) g_oc_cages[i].active = false;
    for (int32_t i = 0; i < SAGA_EXEC_CAP; i++)  if (g_saga_execs[i].active && g_saga_execs[i].battle == b) g_saga_execs[i].active = false;
    memset(g_phenxi_blasts, 0, sizeof(g_phenxi_blasts));
    memset(g_wisdel_shocks, 0, sizeof(g_wisdel_shocks));
}

SH_API void sh_opkits_register_op_c(ShOpKitRegistry *reg) {
    sh_kit_register_reset_cb(oc_reset_battle);
    static const ShOpKitEntry k_entries[26] = {
        { "char_485_pallas",   NULL, 0, kit_char_485_pallas,   "skchr_pallas_3"  },
        { "char_1042_phatm2",  NULL, 0, kit_char_1042_phatm2,  "skchr_phatm2_3"  },
        { "char_250_phatom",   NULL, 0, kit_char_250_phatom,   "skchr_phatom_2"  },
        { "char_300_phenxi",   NULL, 0, kit_char_300_phenxi,   "skchr_phenxi_3"  },
        { "char_197_poca",     NULL, 0, kit_char_197_poca,     "skchr_poca_3"    },
        { "char_4195_radian",  NULL, 0, kit_char_4195_radian,  "skchr_radian_3"  },
        { "char_4117_ray",     NULL, 0, kit_char_4117_ray,     "skchr_ray_3"     },
        { "char_362_saga",     NULL, 0, kit_char_362_saga,     "skchr_saga_2"    },
        { "char_147_shining",  NULL, 0, kit_char_147_shining,  "skchr_shining_3" },
        { "char_2025_shu",     NULL, 0, kit_char_2025_shu,     "skchr_shu_3"     },
        { "char_340_shwaz",    NULL, 0, kit_char_340_shwaz,    "skchr_shwaz_3"   },
        { "char_112_siege",    NULL, 0, kit_char_112_siege,    "skchr_siege_2"   },
        { "char_479_sleach",   NULL, 0, kit_char_479_sleach,   "skchr_sleach_3"  },
        { "char_1031_slent2",  NULL, 0, kit_char_1031_slent2,  "skchr_slent2_3"  },
        { "char_293_thorns",   NULL, 0, kit_char_293_thorns,   "skchr_thorns_3"  },
        { "char_4235_thumpy",  NULL, 0, kit_char_4235_thumpy,  "skchr_thumpy_3"  },
        { "char_4244_tocka",   NULL, 0, kit_char_4244_tocka,   "skchr_tocka_3"   },
        { "char_2012_typhon",  NULL, 0, kit_char_2012_typhon,  "skchr_typhon_3"  },
        { "char_4226_veen",    NULL, 0, kit_char_4226_veen,    "skchr_veen_3"    },
        { "char_4098_vvana",   NULL, 0, kit_char_4098_vvana,   "skchr_vvana_3"   },
        { "char_2027_wang",    NULL, 0, kit_char_2027_wang,    "skchr_wang_3"    },
        { "char_400_weedy",    NULL, 0, kit_char_400_weedy,    "skchr_weedy_3"   },
        { "char_1035_wisdel",  NULL, 0, kit_char_1035_wisdel,  "skchr_wisdel_3"  },
        { "char_1029_yato2",   NULL, 0, kit_char_1029_yato2,   "skchr_yato2_3"   },
        { "char_416_zumama",   NULL, 0, kit_char_416_zumama,   "skchr_zumama_3"  },
        { "char_4121_zuole",   NULL, 0, kit_char_4121_zuole,   "skchr_zuole_3"   },
    };
    sh_opkit_register_batch(reg, k_entries, 26);
}
