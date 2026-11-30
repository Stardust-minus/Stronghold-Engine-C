/* src/core/kits/kits_op_b.c — Pure-C23 1:1 Port of 6-Star DIY Operator Kits Batch 2
 * (28 operators: char_1044_hsgma2 through char_4247_oxi).
 *
 * Zero-per-tick-malloc, deterministic IEEE-754 implementation using sh_kits_shared.h.
 * Registers all 28 operator kits via sh_opkits_register_op_b().
 */

#include "stronghold/sh_kits_shared.h"
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

extern void sh_battle_kill_unit(ShBattle *b, int32_t unit_slot, int32_t killer_slot);

/* =========================================================================
 * Section 0: Shared Internal Constants, Grids & Zero-Malloc Auxiliary Pools
 * ========================================================================= */

#define OPB_AUX_CAP        128
#define OPB_PROJ_CAP       512
#define OPB_STEAL_CAP      128
#define OPB_FEVER_CAP       16
#define OPB_FOOTPRINT_CAP   32
#define OPB_TRAIL_CAP       32
#define OPB_BURN_CAP        64
#define OPB_SEEN_CAP        64
#define OPB_MANTRA_CAP      64
#define OPB_NECRAS_Q_CAP    32
#define OPB_LIN_GLASS_CAP   64
#define OPB_PI         3.14159265358979323846
#define OPB_DEG        (OPB_PI / 180.0)

/* Standard relative grids [dr, dc] pairs */
static const int32_t OPB_GRID_FRONT1[4] = { 0, 0, 0, 1 };
static const int32_t OPB_GRID_2_2[6]    = { 0, 0, 0, 1, 0, 2 };
static const int32_t OPB_GRID_1_3[8]    = { 1, 1, 0, 0, 0, 1, -1, 1 };
static const int32_t OPB_GRID_X5[10]    = { 1, 0, 0, -1, 0, 0, 0, 1, -1, 0 };
static const int32_t OPB_GRID_X4[18]    = {
    1, -1, 1, 0, 1, 1, 0, -1, 0, 0, 0, 1, -1, -1, -1, 0, -1, 1
};
static const int32_t OPB_GRID_3_6[18]   = {
    1, 0, 1, 1, 1, 2, 0, 0, 0, 1, 0, 2, -1, 0, -1, 1, -1, 2
};
static const int32_t OPB_GRID_3_12[16]  = {
    1, 0, 1, 1, 0, 0, 0, 1, 0, 2, 0, 3, -1, 0, -1, 1
};
static const int32_t OPB_GRID_X1[26]    = {
    2, 0, 1, -1, 1, 0, 1, 1, 0, -2, 0, -1, 0, 0, 0, 1, 0, 2, -1, -1, -1, 0, -1, 1, -2, 0
};
static const int32_t OPB_GRID_X2[42]    = {
    2, -1, 2, 0, 2, 1, 1, -2, 1, -1, 1, 0, 1, 1, 1, 2,
    0, -2, 0, -1, 0, 0, 0, 1, 0, 2,
   -1, -2, -1, -1, -1, 0, -1, 1, -1, 2, -2, -1, -2, 0, -2, 1
};
static const int32_t OPB_GRID_X6[18]    = {
    2, 0, 1, 0, 0, -2, 0, -1, 0, 0, 0, 1, 0, 2, -1, 0, -2, 0
};
static const int32_t OPB_GRID_3_19[20]  = {
    3, 0, 2, 0, 1, 0, 0, 0, 0, 1, 0, 2, 0, 3, -1, 0, -2, 0, -3, 0
};
static const int32_t OPB_GRID_2_1[18]   = {
    2, 0, 1, 0, 1, 1, 0, 0, 0, 1, 0, 2, -1, 0, -1, 1, -2, 0
};
static const int32_t OPB_GRID_4_4[18]   = {
    1, 2, 1, 3, 1, 4, 0, 2, 0, 3, 0, 4, -1, 2, -1, 3, -1, 4
};
static const int32_t OPB_GRID_3_3[24]   = {
    1, 0, 1, 1, 1, 2, 1, 3, 0, 0, 0, 1, 0, 2, 0, 3, -1, 0, -1, 1, -1, 2, -1, 3
};
static const int32_t OPB_GRID_3_17[30]  = {
    2, 1, 2, 2, 1, 0, 1, 1, 1, 2, 1, 3,
    0, 0, 0, 1, 0, 2, 0, 3, 0, 4,
   -1, 0, -1, 1, -1, 2, -1, 3
};
static const int32_t OPB_GRID_S1_ARM0[8] = { 0, 0, 0, 1, 0, 2, 0, 3 };
static const int32_t OPB_GRID_S1_ARM1[8] = { 0, 0, 1, 0, 2, 0, 3, 0 };
static const int32_t OPB_GRID_S1_ARM2[8] = { 0, 0, -1, 0, -2, 0, -3, 0 };
static const int32_t OPB_GRID_LEIZI2_S1[20] = {
    3, 0,  2, 0,  1, 0,  0, 0,  0, 1,  0, 2,  0, 3, -1, 0, -2, 0, -3, 0
};
static const int32_t OPB_GRID_JESCA2_S2[14] = {
    1, 1,  1, 2,  0, 0,  0, 1,  0, 2, -1, 1, -1, 2
};
static const int32_t OPB_GRID_KALTS2_S2[38] = {
    2, 0,  2, 1,
    1,-1,  1, 0,  1, 1,  1, 2,  1, 3,
    0,-1,  0, 0,  0, 1,  0, 2,  0, 3,
   -1,-1, -1, 0, -1, 1, -1, 2, -1, 3,
   -2, 0, -2, 1
};
static const int32_t OPB_GRID_LOGOS_S3[36] = {
    2, 0,  2, 1,  2, 2,
    1, 0,  1, 1,  1, 2,  1, 3,
    0, 0,  0, 1,  0, 2,  0, 3,
   -1, 0, -1, 1, -1, 2, -1, 3,
   -2, 0, -2, 1, -2, 2
};
static const int32_t OPB_GRID_MANTRA_S3[36] = {
    2, 1,  2, 2,  2, 3,
    1, 0,  1, 1,  1, 2,  1, 3,
    0, 0,  0, 1,  0, 2,  0, 3,
   -1, 0, -1, 1, -1, 2, -1, 3,
   -2, 1, -2, 2, -2, 3
};
static const int32_t OPB_GRID_MONSTR_S2[24] = {
    1,-1,  1, 0,  1, 1,  1, 2,
    0,-1,  0, 0,  0, 1,  0, 2,
   -1,-1, -1, 0, -1, 1, -1, 2
};

/* Unified custom moving projectile / wave / shell / note pool (zero-malloc) */
typedef enum OpbProjKind {
    OPB_PROJ_NONE = 0,
    OPB_PROJ_JESCA_BOMB,
    OPB_PROJ_LEIZI_CURRENT,
    OPB_PROJ_OBLVNS_NOTE,
    OPB_PROJ_ORCHD_DRAGON,
    OPB_PROJ_OXI_HEATWAVE,
    OPB_PROJ_NARANT_DASH,
    OPB_PROJ_MCNIST_S1,
    OPB_PROJ_MCNIST_S3,
    OPB_PROJ_LEIZI_STRIKE,
    OPB_PROJ_KALTS2_S2
} OpbProjKind;

typedef struct OpbProj {
    bool active;
    OpbProjKind kind;
    const ShBattle *battle;
    int32_t owner_slot;
    int32_t owner_id;
    int32_t deploy_seq;
    int32_t target_slot;
    int32_t target_id;
    double x, y;
    double tx, ty;
    double vx, vy;
    double speed;
    double radius;
    double blast_radius;
    double life;
    double age;
    double left;
    double wait;
    double atk;
    double scale1;
    double scale2;
    double param1;
    double param2;
    int32_t iparam1;
    int32_t iparam2;
    bool flag1;
    bool flag2;
    /* Per-projectile hit/cooldown table */
    int32_t hit_ids[16];
    double hit_times[16];
    int32_t hit_count;
} OpbProj;

/* Footprint / Trail / Burning structures for oxi T2 */
typedef struct OpbFootprint {
    int32_t key;
    double until;
} OpbFootprint;

typedef struct OpbTrail {
    int32_t enemy_slot;
    int32_t enemy_id;
    int32_t last_key;
    double until;
    double next_lease;
} OpbTrail;

typedef struct OpbBurnRec {
    int32_t enemy_slot;
    int32_t enemy_id;
    double next_tick;
    double until;
} OpbBurnRec;

/* Mantra S3 overflow tracker */
typedef struct OpbMantraRec {
    bool active;
    int32_t enemy_slot;
    int32_t enemy_id;
    int32_t overflow;
    double next_at;
} OpbMantraRec;

/* Necras T1 summon queue entry */
typedef struct OpbNecrasQ {
    bool has_hint;
    int32_t r;
    int32_t c;
} OpbNecrasQ;

/* Per-unit auxiliary zero-malloc state */
typedef struct OpbUnitAux {
    bool in_use;
    const ShBattle *battle;
    int32_t unit_slot;
    int32_t unit_id;

    bool has_saved_prof;
    ShAttackProfile saved_prof;

    bool has_saved_range;
    int8_t saved_rel_rc[SH_MAX_RANGE_CELLS * 2];
    int16_t saved_rel_count;

    bool has_saved_dir;
    ShDir saved_dir;

    int32_t home_r;
    int32_t home_c;
    ShDir home_dir;

    /* General-purpose extra registers */
    double af[16];
    int32_t ai[16];
    bool ab[16];

    /* ID/key set & parallel timestamps/counters */
    int32_t ids[OPB_SEEN_CAP];
    double id_vals[OPB_SEEN_CAP];
    int32_t id_ints[OPB_SEEN_CAP];
    int32_t id_count;

    /* Secondary ID set (e.g. spared / inside / executed) */
    int32_t ids2[OPB_SEEN_CAP];
    int32_t id2_count;

    /* Linked/owned summon slots + metadata */
    int32_t tok_slots[8];
    int32_t tok_meta[8];
    double tok_timers[8];
    int32_t tok_count;

    /* Dollkeeper state (makoto) */
    ShDollState doll;

    /* Necras queue */
    OpbNecrasQ nq[OPB_NECRAS_Q_CAP];
    int32_t nq_head;
    int32_t nq_count;

    /* Mantra S3 overflow table */
    OpbMantraRec mantra_recs[OPB_MANTRA_CAP];
    int32_t mantra_count;

    /* Oxi T2 footprints & trails */
    OpbFootprint fp[OPB_FOOTPRINT_CAP];
    int32_t fp_count;
    OpbTrail trails[OPB_TRAIL_CAP];
    int32_t trail_count;
    OpbBurnRec burns[OPB_BURN_CAP];
    int32_t burn_count;
} OpbUnitAux;

/* Narantuya T1 ATK/DEF steal table */
typedef struct OpbStealRec {
    bool active;
    const ShBattle *battle;
    int32_t thief_slot;
    int32_t thief_id;
    int32_t enemy_slot;
    int32_t enemy_id;
    double atk_stolen;
    double def_stolen;
} OpbStealRec;

/* Oblvns battle-wide Fever state */
typedef struct OpbFeverState {
    bool active;
    const ShBattle *battle;
    double last_time;
    double gauge;
    double until;
    bool undying;
    int32_t saved_ids[16];
    int32_t saved_count;
    int32_t paused_slots[16];
    double paused_left[16];
    int32_t paused_count;
} OpbFeverState;

/* Lin glass shield holders */
typedef struct OpbLinGlass {
    bool active;
    const ShBattle *battle;
    int32_t lin_slot;
    int32_t lin_id;
    int32_t holder_slot;
    int32_t holder_id;
    int32_t holder_seq;
    double regen_at;
    bool waiting_regen;
    bool shatter_pending;
} OpbLinGlass;

#define OPB_NBOOM_CAP 64

typedef struct OpbNarantBoom {
    bool active;
    const ShBattle *battle;
    int32_t owner_slot;
    int32_t owner_id;
    int32_t deploy_seq;
    int32_t phase;       /* 0=idle, 1=out, 2=s1_bounce, 3=s2_dash, 4=return */
    int32_t mode;        /* 0=normal, 1=S1, 2=S2, 3=S3 */
    bool is_skill;
    int32_t target_slot;
    int32_t target_id;
    double x, y;
    double tx, ty;
    double speed;
    double dmg_scale;
    int32_t s3_cnt;
    int32_t bounces_left;
    int32_t on_slot;
    int32_t seen_slots[16];
    int32_t seen_count;
    int32_t passed_ids[32];
    int32_t passed_count;
} OpbNarantBoom;

static OpbUnitAux    g_opb_aux[OPB_AUX_CAP];
static OpbProj       g_opb_proj[OPB_PROJ_CAP];
static OpbStealRec   g_opb_steal[OPB_STEAL_CAP];
static OpbFeverState g_opb_fever[OPB_FEVER_CAP];
static OpbLinGlass   g_opb_glass[OPB_LIN_GLASS_CAP];
static OpbNarantBoom g_opb_nboom[OPB_NBOOM_CAP];

static inline bool opb_valid_slot(const ShBattle *b, int32_t slot) {
    return b != NULL && slot >= 0 && slot < b->unit_count;
}

static inline bool opb_is_synthetic_arena(ShKitRuntime *rt, int32_t slot) {
    const ShOpKitState *st = sh_kit_state(rt, slot);
    return !st || st->chess_id[0] == '\0';
}

/* Read hidden module talent blackboard (stored in talents[2]/talents[3] in full battles,
 * and in mod_bb in synthetic unit-test arenas). Never leaks traitBb from mod_bb in full battles. */
static inline double opb_hidden_bb(ShKitRuntime *rt, const ShUnit *u, const char *key, double fallback) {
    if (!u || !key) return fallback;
    double v = sh_kit_talent_bb(u, 2, key, NAN);
    if (!isnan(v)) return v;
    v = sh_kit_talent_bb(u, 3, key, NAN);
    if (!isnan(v)) return v;
    if (opb_is_synthetic_arena(rt, u->slot)) {
        return sh_kit_module_bb(u, key, fallback);
    }
    return fallback;
}

static inline ShSkillRuntime *opb_setup_charges(ShKitRuntime *rt, int32_t slot,
                                                ShSkillTrigger trig, ShSkillSpType sp_type,
                                                double sp_cost, double init_sp, int32_t def_ch,
                                                bool has_atk_override,
                                                ShSkillStartFn on_start, ShSkillEndFn on_end,
                                                ShSkillAttackFn on_atk, void *ud) {
    ShSkillRuntime *sk = sh_kit_setup_skill_charges(rt, slot, trig, sp_type, sp_cost, init_sp,
                                                    def_ch, has_atk_override, on_start, on_end, on_atk, ud);
    if (sk && !opb_is_synthetic_arena(rt, slot)) {
        sk->max_charges = 1;
    }
    return sk;
}

static void opb_set_trigger_grid(ShSkillRuntime *sk, const int32_t *rel_rc, int32_t count) {
    if (!sk || !rel_rc || count <= 0) return;
    int32_t cnt = count > SH_MAX_RANGE_CELLS ? SH_MAX_RANGE_CELLS : count;
    sk->has_range_override = true;
    sk->range_override_count = cnt;
    for (int32_t i = 0; i < cnt * 2; i++) {
        sk->range_override_rc[i] = (int8_t)rel_rc[i];
    }
}

static inline void opb_sync_hit_all_blocked(ShBattle *b, ShUnit *u) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges) return;
    int32_t blk = sh_unit_stats_fast(b, u)->block_cnt;
    b->ally_ranges[u->ally_idx].profile.max_targets = (blk > 1) ? blk : 1;
}

static inline double opb_clamp01(double v) {
    return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v);
}

static inline bool opb_can_act(const ShBattle *b, ShUnit *u) {
    if (!b || !u || !sh_kit_unit_up(u)) return false;
    const ShUnitStats *s = sh_unit_stats_fast(b, u);
    return (s->flags & (SH_FLAG_STUN | SH_FLAG_FREEZE | SH_FLAG_SLEEP | SH_FLAG_LEVITATE)) == 0u;
}

static inline double opb_hp_ratio(const ShBattle *b, ShUnit *u) {
    if (!b || !u) return 1.0;
    const ShUnitStats *s = sh_unit_stats_fast(b, u);
    return s->max_hp > 0.0 ? (u->hp / s->max_hp) : 1.0;
}

static inline bool opb_adj4(const ShUnit *a, const ShUnit *u) {
    if (!a || !u) return false;
    int32_t dr = a->tile_r - u->tile_r;
    int32_t dc = a->tile_c - u->tile_c;
    if (dr < 0) dr = -dr;
    if (dc < 0) dc = -dc;
    return (dr + dc) == 1;
}

static inline bool opb_is_abnormal(ShStatusId st) {
    return st == SH_STATUS_STUN || st == SH_STATUS_FREEZE || st == SH_STATUS_COLD ||
           st == SH_STATUS_SLEEP || st == SH_STATUS_BIND || st == SH_STATUS_SILENCE ||
           st == SH_STATUS_FEAR || st == SH_STATUS_TREMBLE || st == SH_STATUS_LEVITATE ||
           st == SH_STATUS_PALSY || st == SH_STATUS_ATTRACT || st == SH_STATUS_SLUGGISH ||
           st == SH_STATUS_SLOW || st == SH_STATUS_DISARM;
}

static void opb_cleanse_abnormal(ShBattle *b, ShUnit *u) {
    if (!b || !u) return;
    for (int32_t i = u->buff_count - 1; i >= 0; i--) {
        int16_t bid = u->buff_ids[i];
        if (bid < 0 || bid >= b->buff_pool_count) continue;
        const ShBuff *bf = &b->buff_pool[bid];
        if (opb_is_abnormal((ShStatusId)bf->status)) {
            sh_unit_remove_buff_idx(b, u, i);
        }
    }
}

static void opb_gc_pools(const ShBattle *cur_b) {
    for (int32_t i = 0; i < OPB_AUX_CAP; i++) {
        if (g_opb_aux[i].in_use && g_opb_aux[i].battle != cur_b &&
            sh_kit_runtime_for_battle(g_opb_aux[i].battle) == NULL) {
            g_opb_aux[i].in_use = false;
        }
    }
    for (int32_t i = 0; i < OPB_PROJ_CAP; i++) {
        if (g_opb_proj[i].active && g_opb_proj[i].battle != cur_b &&
            sh_kit_runtime_for_battle(g_opb_proj[i].battle) == NULL) {
            g_opb_proj[i].active = false;
        }
    }
    for (int32_t i = 0; i < OPB_STEAL_CAP; i++) {
        if (g_opb_steal[i].active && g_opb_steal[i].battle != cur_b &&
            sh_kit_runtime_for_battle(g_opb_steal[i].battle) == NULL) {
            g_opb_steal[i].active = false;
        }
    }
    for (int32_t i = 0; i < OPB_FEVER_CAP; i++) {
        if (g_opb_fever[i].active && g_opb_fever[i].battle != cur_b &&
            sh_kit_runtime_for_battle(g_opb_fever[i].battle) == NULL) {
            g_opb_fever[i].active = false;
        }
    }
    for (int32_t i = 0; i < OPB_LIN_GLASS_CAP; i++) {
        if (g_opb_glass[i].active && g_opb_glass[i].battle != cur_b &&
            sh_kit_runtime_for_battle(g_opb_glass[i].battle) == NULL) {
            g_opb_glass[i].active = false;
        }
    }
}

static OpbUnitAux *opb_aux_init(const ShBattle *b, const ShUnit *u) {
    if (!b || !u) return NULL;
    opb_gc_pools(b);
    /* Purge any stale per-unit pool records for this (battle, slot) on fresh attach */
    for (int32_t i = 0; i < OPB_PROJ_CAP; i++) {
        if (g_opb_proj[i].active && g_opb_proj[i].battle == b && g_opb_proj[i].owner_slot == u->slot) {
            g_opb_proj[i].active = false;
        }
    }
    for (int32_t i = 0; i < OPB_STEAL_CAP; i++) {
        if (g_opb_steal[i].active && g_opb_steal[i].battle == b && g_opb_steal[i].thief_slot == u->slot) {
            g_opb_steal[i].active = false;
        }
    }
    for (int32_t i = 0; i < OPB_LIN_GLASS_CAP; i++) {
        if (g_opb_glass[i].active && g_opb_glass[i].battle == b && g_opb_glass[i].lin_slot == u->slot) {
            g_opb_glass[i].active = false;
        }
    }

    int32_t idx = -1;
    int32_t free_idx = -1;
    for (int32_t i = 0; i < OPB_AUX_CAP; i++) {
        if (g_opb_aux[i].in_use) {
            if (g_opb_aux[i].battle == b && g_opb_aux[i].unit_slot == u->slot) {
                idx = i;
                break;
            }
        } else if (free_idx < 0) {
            free_idx = i;
        }
    }
    if (idx < 0) idx = (free_idx >= 0) ? free_idx : (u->slot % OPB_AUX_CAP);
    memset(&g_opb_aux[idx], 0, sizeof(OpbUnitAux));
    g_opb_aux[idx].in_use = true;
    g_opb_aux[idx].battle = b;
    g_opb_aux[idx].unit_slot = u->slot;
    g_opb_aux[idx].unit_id = u->id;
    return &g_opb_aux[idx];
}

static OpbUnitAux *opb_aux_get(const ShBattle *b, const ShUnit *u, bool create) {
    if (!b || !u) return NULL;
    int32_t free_idx = -1;
    for (int32_t i = 0; i < OPB_AUX_CAP; i++) {
        if (g_opb_aux[i].in_use) {
            if (g_opb_aux[i].battle == b && g_opb_aux[i].unit_slot == u->slot) {
                if (g_opb_aux[i].unit_id != u->id) {
                    memset(&g_opb_aux[i], 0, sizeof(OpbUnitAux));
                    g_opb_aux[i].in_use = true;
                    g_opb_aux[i].battle = b;
                    g_opb_aux[i].unit_slot = u->slot;
                    g_opb_aux[i].unit_id = u->id;
                }
                return &g_opb_aux[i];
            }
        } else if (free_idx < 0) {
            free_idx = i;
        }
    }
    if (!create) return NULL;
    if (free_idx < 0) {
        opb_gc_pools(b);
        for (int32_t i = 0; i < OPB_AUX_CAP; i++) {
            if (!g_opb_aux[i].in_use) { free_idx = i; break; }
        }
    }
    if (free_idx < 0) free_idx = u->slot % OPB_AUX_CAP;
    memset(&g_opb_aux[free_idx], 0, sizeof(OpbUnitAux));
    g_opb_aux[free_idx].in_use = true;
    g_opb_aux[free_idx].battle = b;
    g_opb_aux[free_idx].unit_slot = u->slot;
    g_opb_aux[free_idx].unit_id = u->id;
    return &g_opb_aux[free_idx];
}

static OpbProj *opb_proj_alloc(const ShBattle *b, OpbProjKind kind, int32_t owner_slot) {
    int32_t free_idx = -1;
    for (int32_t i = 0; i < OPB_PROJ_CAP; i++) {
        if (!g_opb_proj[i].active) { free_idx = i; break; }
        if (g_opb_proj[i].battle != b && free_idx < 0) free_idx = i;
    }
    if (free_idx < 0) free_idx = 0;
    OpbProj *p = &g_opb_proj[free_idx];
    memset(p, 0, sizeof(*p));
    p->active = true;
    p->kind = kind;
    p->battle = b;
    p->owner_slot = owner_slot;
    if (opb_valid_slot(b, owner_slot)) {
        p->owner_id = b->units[owner_slot].id;
        p->deploy_seq = b->units[owner_slot].deploy_seq;
    }
    p->target_slot = -1;
    return p;
}

static bool opb_proj_has_hit(const OpbProj *p, int32_t uid, double now, double cd) {
    for (int32_t i = 0; i < p->hit_count; i++) {
        if (p->hit_ids[i] == uid) {
            if (cd <= 0.0) return true;
            return (now - p->hit_times[i]) < cd - 1e-9;
        }
    }
    return false;
}

static void opb_proj_mark_hit(OpbProj *p, int32_t uid, double now) {
    for (int32_t i = 0; i < p->hit_count; i++) {
        if (p->hit_ids[i] == uid) { p->hit_times[i] = now; return; }
    }
    if (p->hit_count < 16) {
        p->hit_ids[p->hit_count] = uid;
        p->hit_times[p->hit_count] = now;
        p->hit_count++;
    }
}

extern bool sh_csys_unit_has_enemy_tag(const ShBattle *b, int32_t slot, uint32_t tag_bit);
#define OPB_ETAG_SEAMONSTER (UINT32_C(1) << 9)

/* Pick up to `max_n` normal-attack targets, prioritizing enemies blocked by `u` (matching battle.c
 * acquire_targets, since blocked enemies may sit slightly outside the operator's tile range). */
static int32_t opb_pick_attack_targets(const ShBattle *b, const ShUnit *u,
                                       bool can_hit_fly, bool ground_only,
                                       int32_t max_n, int32_t *out) {
    if (!b || !u || !out || max_n <= 0) return 0;
    int32_t n = 0;
    if (u->ally_idx >= 0 && b->ally_ranges && u->blocking_count > 0) {
        const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
        int32_t blk[SH_MAX_BLOCKING];
        int32_t bn = 0;
        for (int32_t i = 0; i < u->blocking_count && bn < SH_MAX_BLOCKING; i++) {
            int32_t es = ar->blocking[i];
            if (!opb_valid_slot(b, es)) continue;
            const ShUnit *e = &b->units[es];
            if (e->blocked_by != u->slot) continue;
            if (!sh_kit_can_target_enemy(b, u, e, can_hit_fly, ground_only, false)) continue;
            blk[bn++] = es;
        }
        if (bn > 1) sh_kit_sort_targets(b, u->slot, blk, bn, SH_SORT_NEAREST_GOAL);
        for (int32_t i = 0; i < bn && n < max_n; i++) out[n++] = blk[i];
    }
    if (n < max_n) {
        int32_t rpool[SH_MAX_ENEMIES];
        int32_t rn = sh_kit_enemies_in_range(b, u->slot, NULL, 0,
                                             can_hit_fly, ground_only, false,
                                             rpool, SH_MAX_ENEMIES);
        if (rn > 1) sh_kit_sort_targets(b, u->slot, rpool, rn, SH_SORT_NEAREST_GOAL);
        for (int32_t i = 0; i < rn && n < max_n; i++) {
            bool dup = false;
            for (int32_t j = 0; j < n; j++) {
                if (out[j] == rpool[i]) { dup = true; break; }
            }
            if (!dup) out[n++] = rpool[i];
        }
    }
    return n;
}

static int32_t opb_pick_attack_target(const ShBattle *b, const ShUnit *u,
                                      bool can_hit_fly, bool ground_only) {
    int32_t tg[1];
    return opb_pick_attack_targets(b, u, can_hit_fly, ground_only, 1, tg) > 0 ? tg[0] : -1;
}

static uint32_t opb_hook(ShOpKitCtx *ctx, ShHookEvent ev, ShHookFn fn,
                         void *ud, int32_t prio, bool once) {
    if (!ctx || !ctx->bus || !ctx->u) return 0u;
    uint32_t h = sh_hooks_on(ctx->bus, ev, fn, ud, prio, ctx->u->slot, once);
    ShAllyKitData *ad = sh_kit_ally_data(ctx->rt, ctx->u->slot);
    if (ad && h != 0u && ad->hook_count < SH_OPKIT_MAX_HOOKS) {
        ad->hook_handles[ad->hook_count++] = h;
    }
    return h;
}

static int32_t opb_sel_skill(const ShOpKitCtx *ctx, const char *s1,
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

static bool opb_has_mod(const ShOpKitCtx *ctx, const char *mod_id, int32_t min_stage) {
    if (!ctx || !ctx->module_id || !mod_id) return false;
    return strcmp(ctx->module_id, mod_id) == 0 && ctx->module_stage >= min_stage;
}

static inline double opb_sp_cost(const ShUnit *u, double def_sp) {
    double v = sh_kit_bb(u, "sp_cost", def_sp);
    return v > 0.0 ? v : def_sp;
}

static inline double opb_init_sp(const ShUnit *u, double def_init) {
    return sh_kit_bb(u, "init_sp", def_init);
}

static inline double opb_dur(const ShUnit *u, double def_dur) {
    double v = sh_kit_bb(u, "duration", def_dur);
    return v > 0.0 ? v : def_dur;
}

static inline int32_t opb_max_charges(const ShUnit *u, int32_t def_ch) {
    int32_t c = (int32_t)floor(sh_kit_bb(u, "max_charge_time", (double)def_ch));
    return c > 1 ? c : def_ch;
}

static inline ShAttackProfile *opb_profile_mut(ShBattle *b, ShUnit *u) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges) return NULL;
    return &b->ally_ranges[u->ally_idx].profile;
}

static inline ShUnitBase *opb_base_mut(ShBattle *b, ShUnit *u) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges) return NULL;
    return &b->ally_ranges[u->ally_idx].base;
}

static void opb_save_profile(ShBattle *b, ShUnit *u) {
    ShAttackProfile *p = opb_profile_mut(b, u);
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (!p || !aux) return;
    if (!aux->has_saved_prof) {
        aux->saved_prof = *p;
        aux->has_saved_prof = true;
    }
}

static void opb_restore_profile(ShBattle *b, ShUnit *u) {
    ShAttackProfile *p = opb_profile_mut(b, u);
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!p || !aux || !aux->has_saved_prof) return;
    *p = aux->saved_prof;
    aux->has_saved_prof = false;
}

static void opb_apply_range(ShBattle *b, ShUnit *u, const int32_t *rel_rc, int32_t count) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges || !rel_rc || count <= 0) return;
    ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    OpbUnitAux *aux = opb_aux_get(b, u, true);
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

static void opb_restore_range(ShBattle *b, ShUnit *u) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges) return;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || !aux->has_saved_range) return;
    ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    ar->rel_range_count = aux->saved_rel_count;
    int32_t n = aux->saved_rel_count > SH_MAX_RANGE_CELLS ? SH_MAX_RANGE_CELLS : aux->saved_rel_count;
    if (n > 0) memcpy(ar->rel_range_rc, aux->saved_rel_rc, (size_t)(n * 2));
    aux->has_saved_range = false;
    sh_unit_refresh_range(b, u);
}

static void opb_release_blocked(ShBattle *b, ShUnit *u) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges) return;
    ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    for (int32_t i = 0; i < u->blocking_count; i++) {
        int32_t eslot = ar->blocking[i];
        if (opb_valid_slot(b, eslot) && b->units[eslot].blocked_by == u->slot) {
            b->units[eslot].blocked_by = -1;
        }
    }
    u->blocking_count = 0;
    u->block_used = 0;
    b->block_gen++;
}

static bool opb_move_unit(ShBattle *b, ShUnit *u, int32_t nr, int32_t nc, ShDir ndir) {
    if (!b || !u || !sh_grid_in_bounds(nr, nc)) return false;
    int32_t new_k = nr * SH_COLS + nc;
    if (b->occ[new_k] >= 0 && b->occ[new_k] != u->slot) return false;
    opb_release_blocked(b, u);
    int32_t old_k = u->tile_r * SH_COLS + u->tile_c;
    if (old_k >= 0 && old_k < SH_TILES && b->occ[old_k] == u->slot) b->occ[old_k] = -1;
    u->tile_r = (int16_t)nr;
    u->tile_c = (int16_t)nc;
    u->x = (double)nc;
    u->y = (double)nr;
    u->dir = (uint8_t)ndir;
    b->occ[new_k] = (int16_t)u->slot;
    sh_unit_refresh_range(b, u);
    b->block_gen++;
    return true;
}

static bool opb_tile_in_unit_range(const ShBattle *b, const ShUnit *src, int32_t r, int32_t c) {
    if (!b || !src || src->ally_idx < 0 || !b->ally_ranges) return false;
    if (r < 0 || r >= SH_ROWS || c < 0 || c >= SH_COLS) return false;
    int32_t k = r * SH_COLS + c;
    return (b->ally_ranges[src->ally_idx].range_key_bits[k >> 6] & (UINT64_C(1) << (k & 63))) != 0u;
}

static bool opb_unit_in_range(const ShBattle *b, const ShUnit *src, const ShUnit *t) {
    if (!b || !src || !t) return false;
    int32_t r = sh_js_round_i32_fast(t->y);
    int32_t c = sh_js_round_i32_fast(t->x);
    return opb_tile_in_unit_range(b, src, r, c);
}

static double opb_buff_shield(const ShBattle *b, const ShUnit *u, const char *key) {
    if (!b || !u || !key) return 0.0;
    int32_t idx = sh_unit_find_buff(b, u, sh_key_hash(key));
    if (idx < 0) return 0.0;
    int16_t bid = u->buff_ids[idx];
    if (bid < 0 || bid >= b->buff_pool_count) return 0.0;
    return b->buff_pool[bid].shield;
}

static int32_t opb_buff_shield_hits(const ShBattle *b, const ShUnit *u, const char *key) {
    if (!b || !u || !key) return 0;
    int32_t idx = sh_unit_find_buff(b, u, sh_key_hash(key));
    if (idx < 0) return 0;
    int16_t bid = u->buff_ids[idx];
    if (bid < 0 || bid >= b->buff_pool_count) return 0;
    return b->buff_pool[bid].shield_hits;
}

static int32_t opb_buff_source(const ShBattle *b, const ShUnit *u, const char *key) {
    if (!b || !u || !key) return -1;
    int32_t idx = sh_unit_find_buff(b, u, sh_key_hash(key));
    if (idx < 0) return -1;
    int16_t bid = u->buff_ids[idx];
    if (bid < 0 || bid >= b->buff_pool_count) return -1;
    return b->buff_pool[bid].source_uid;
}

static void opb_set_buff_shield(ShBattle *b, ShUnit *u, const char *key, double val) {
    if (!b || !u || !key) return;
    int32_t idx = sh_unit_find_buff(b, u, sh_key_hash(key));
    if (idx < 0) return;
    int16_t bid = u->buff_ids[idx];
    if (bid < 0 || bid >= b->buff_pool_count) return;
    b->buff_pool[bid].shield = val;
    sh_unit_mark_dirty(u);
}

static bool opb_unit_in_burst(const ShBattle *b, const ShUnit *e, ShStatusId burst_st) {
    if (!b || !e) return false;
    for (int32_t i = 0; i < e->buff_count; i++) {
        int16_t bid = e->buff_ids[i];
        if (bid < 0 || bid >= b->buff_pool_count) continue;
        if (b->buff_pool[bid].status == (uint8_t)burst_st) return true;
    }
    return false;
}

static void opb_hold_protect(ShBattle *b, int32_t dst_slot, int32_t src_slot,
                             double dr, double dur) {
    if (!b || !opb_valid_slot(b, dst_slot) || dr <= 0.0) return;
    ShBuff bf;
    memset(&bf, 0, sizeof(bf));
    bf.key_hash = sh_key_hash("protect");
    bf.source_uid = src_slot;
    bf.duration = dur > 0.0 ? dur : INFINITY;
    bf.time_left = bf.duration;
    bf.stacks = 1;
    bf.max_stacks = 1;
    bf.value = dr;
    bf.damage_reduction = dr;
    bf.reduction_group = sh_key_hash("protect");
    sh_unit_apply_strongest(b, &b->units[dst_slot], &bf);
}

static bool opb_id_has(const OpbUnitAux *aux, int32_t id) {
    for (int32_t i = 0; i < aux->id_count; i++) {
        if (aux->ids[i] == id) return true;
    }
    return false;
}

static int32_t opb_id_find(const OpbUnitAux *aux, int32_t id) {
    for (int32_t i = 0; i < aux->id_count; i++) {
        if (aux->ids[i] == id) return i;
    }
    return -1;
}

static int32_t opb_id_add(OpbUnitAux *aux, int32_t id, double val, int32_t iv) {
    int32_t idx = opb_id_find(aux, id);
    if (idx >= 0) {
        aux->id_vals[idx] = val;
        aux->id_ints[idx] = iv;
        return idx;
    }
    if (aux->id_count >= OPB_SEEN_CAP) return -1;
    idx = aux->id_count++;
    aux->ids[idx] = id;
    aux->id_vals[idx] = val;
    aux->id_ints[idx] = iv;
    return idx;
}

static bool opb_id2_has(const OpbUnitAux *aux, int32_t id) {
    for (int32_t i = 0; i < aux->id2_count; i++) {
        if (aux->ids2[i] == id) return true;
    }
    return false;
}

static void opb_id2_add(OpbUnitAux *aux, int32_t id) {
    if (opb_id2_has(aux, id) || aux->id2_count >= OPB_SEEN_CAP) return;
    aux->ids2[aux->id2_count++] = id;
}

static double opb_skill_bat_mod(const ShBattle *b, const ShUnit *u, double delta_sec) {
    const ShUnitBase *ub = sh_unit_base_ro(b, u);
    double bat = (ub && ub->bat > 0.0) ? ub->bat : 1.0;
    return sh_kit_bat_mod(delta_sec, bat, false);
}

/* =========================================================================
 * Operator 1: char_1044_hsgma2 (斩业星熊 — Arts Protector)
 * ========================================================================= */

static void hsgma2_ego_enter(ShBattle *b, ShUnit *u, OpbUnitAux *aux, double pool) {
    aux->ab[0] = true; /* in ego */
    aux->af[0] = pool > 0.0 ? pool : 0.0; /* negative HP pool */
    aux->af[1] = b->time; /* last_hurt */
    ShKitBuffSpec bs = {0};
    bs.flags = SH_FLAG_NO_HEAL | SH_FLAG_HEAL_FREE;
    sh_kit_add_buff(b, u->slot, u->slot, "talent:hsgma2:ego", &bs);
}

static void hsgma2_ego_leave(ShBattle *b, ShUnit *u, OpbUnitAux *aux) {
    aux->ab[0] = false;
    aux->af[0] = 0.0;
    sh_kit_remove_buff_tag(b, u->slot, "talent:hsgma2:ego");
    sh_kit_remove_buff_tag(b, u->slot, "talent:hsgma2:egoRegen");
}

static void hsgma2_shield_pulse(ShBattle *b, ShUnit *u, double px, double py) {
    double slug = sh_kit_bb(u, "sluggish", 1.0);
    double sc = sh_kit_bb(u, "shield_atk_scale", 1.0);
    double hr = sh_kit_bb(u, "heal_ratio", 0.25);
    int32_t foes[64];
    int32_t n = sh_kit_enemies_in_radius(b, u->slot, px, py, 1.0, false, true, false, foes, 64);
    for (int32_t i = 0; i < n; i++) {
        ShUnit *e = &b->units[foes[i]];
        if (!e->alive) continue;
        sh_kit_apply_status(b, e->slot, u->slot, SH_STATUS_SLUGGISH, slug, 0.0);
        if (!e->alive) continue;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
        o.is_skill = true;
        OpbUnitAux *aux = opb_aux_get(b, u, false);
        if (aux) aux->ab[6] = true;
        double dealt = sh_kit_deal_damage(b, u->slot, e->slot, &o);
        if (aux) aux->ab[6] = false;
        if (dealt > 0.0 && hr > 0.0 && u->alive) {
            sh_kit_heal(b, u->slot, u->slot, dealt * hr, false, 0.0, true);
        }
    }
}

static void hsgma2_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opb_save_profile(b, u);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) p->dmg_type = SH_DMG_ARTS;
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (aux) aux->ab[3] = true; /* s1 karma active */
}

static void hsgma2_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    opb_restore_profile(b, u);
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux) aux->ab[3] = false;
}

static void hsgma2_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opb_save_profile(b, u);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) {
        p->dmg_type = SH_DMG_ARTS;
        p->multi_hit = 3;
        p->dmg_mul = sh_kit_bb(u, "attack@atk_scale", 1.5);
    }
    opb_sync_hit_all_blocked(b, u);
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (aux) {
        aux->ab[4] = true;  /* throw pending */
        aux->ab[5] = false; /* shield flying */
        aux->af[4] = 0.0;   /* a0 */
        aux->af[5] = 0.0;   /* turned deg */
        aux->af[6] = 0.0;   /* pulse acc */
    }
}

static void hsgma2_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || !aux->ab[5]) return;
    double iv = sh_kit_bb(u, "interval", 0.5);
    if (iv < 0.05) iv = 0.05;
    double rad = aux->af[4] + aux->af[5] * OPB_DEG;
    double px = u->x + 1.2 * sh_cos(rad);
    double py = u->y + 1.2 * sh_sin(rad);
    aux->af[6] += dt;
    int32_t guard = 0;
    while (aux->af[6] + 1e-9 >= iv && aux->ab[5] && guard++ < 8) {
        aux->af[6] -= iv;
        hsgma2_shield_pulse(b, u, px, py);
    }
    if (!aux->ab[5]) return;
    int32_t foes[8];
    bool slowed = sh_kit_enemies_in_radius(b, u->slot, px, py, 1.0, false, true, false, foes, 8) > 0;
    aux->af[5] += 90.0 * (slowed ? 0.2 : 1.0) * dt;
    if (aux->af[5] >= 365.0 - 1e-9) {
        sh_skill_rt_end(sk, b, u, SH_SK_END_DURATION);
    }
}

static void hsgma2_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    opb_restore_profile(b, u);
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux) { aux->ab[4] = false; aux->ab[5] = false; }
}

static void hsgma2_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opb_save_profile(b, u);
    opb_apply_range(b, u, OPB_GRID_X2, 21);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) {
        p->dmg_type = SH_DMG_ARTS;
        p->multi_hit = 2;
        p->can_hit_fly = true;
        int32_t mt = (int32_t)floor(sh_kit_bb(u, "attack@max_target", 3.0));
        p->max_targets = mt > 1 ? mt : 3;
    }
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (aux) aux->ab[2] = false; /* not in dying mode */
}

static void hsgma2_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (aux && !aux->ab[2] && r == SH_SK_END_MANUAL && sh_kit_unit_up(u)) {
        double dur = sh_kit_bb(u, "before_dead_duration", 11.0);
        aux->ab[2] = true;
        ShAttackProfile *p = opb_profile_mut(b, u);
        if (p) p->multi_hit = 4;
        sk->active = true;
        sk->time_left = dur;
        ShKitBuffSpec db = {0};
        db.flags = SH_FLAG_NO_SP | SH_FLAG_SILENCE;
        sh_kit_add_timed_buff(b, u->slot, u->slot, "skill:hsgma2:dying", dur, &db);
        return;
    }
    bool was_dying = aux && aux->ab[2];
    if (aux) aux->ab[2] = false;
    sh_kit_remove_buff_tag(b, u->slot, "skill:hsgma2:dying");
    opb_restore_range(b, u);
    opb_restore_profile(b, u);
    if (was_dying && r == SH_SK_END_DURATION && sh_kit_unit_up(u)) {
        sh_kit_retreat_self(sh_kit_runtime_for_battle(b), b, u->slot, 1.0);
    }
}

static void hsgma2_on_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    if (aux->ab[4]) {
        /* S2 throw performed -> transition to orbiting shield */
        aux->ab[4] = false;
        aux->ab[5] = true;
        ShAttackProfile *p = opb_profile_mut(b, u);
        if (p) { p->multi_hit = 1; p->dmg_mul = 1.0; p->max_targets = 1; }
        int32_t fr = 0, fc = 1;
        sh_dir_vec((ShDir)u->dir, &fr, &fc);
        aux->af[4] = sh_atan2((double)fr, (double)fc);
        aux->af[5] = 0.0;
        aux->af[6] = 0.0;
        double px = u->x + 1.2 * sh_cos(aux->af[4]);
        double py = u->y + 1.2 * sh_sin(aux->af[4]);
        hsgma2_shield_pulse(b, u, px, py);
    }
}

static void hsgma2_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (!aux) return;
    aux->ab[1] = false;
    aux->af[7] = -1.0;
    hsgma2_ego_leave(b, u, aux);
}

static void hsgma2_on_before_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux && aux->ab[4]) {
        opb_sync_hit_all_blocked(b, u);
    }
}

static double opb_est_mitigated(ShBattle *b, const ShHookCtx *hc, ShUnit *dst) {
    const ShUnitStats *ts = sh_unit_stats_fast(b, dst);
    const ShUnitStats *ss = opb_valid_slot(b, hc->source_slot) ? sh_unit_stats_fast(b, &b->units[hc->source_slot]) : NULL;
    if (ts->flags & SH_FLAG_INVULNERABLE) return 0.0;
    double in_amt = hc->amount + (hc->dmg_type == SH_DMG_ARTS && isfinite(ts->arts_attack_addition) ? ts->arts_attack_addition : 0.0);
    double est = sh_mitigate(in_amt, hc->dmg_type, ts->def, ts->res,
                             hc->def_ign_flat + (ss ? ss->def_ignore_flat : 0.0),
                             hc->def_ign_pct + (ss ? ss->def_ignore_pct : 0.0),
                             hc->res_ign_flat + (ss ? ss->res_ignore_flat : 0.0),
                             hc->res_ign_pct + (ss ? ss->res_ignore_pct : 0.0), 0.0);
    double m = isfinite(hc->mul) ? hc->mul : 1.0;
    if (ss) {
        m *= ss->dmg_dealt_mul *
             (hc->dmg_type == SH_DMG_PHYS ? ss->phys_dealt_mul
            : hc->dmg_type == SH_DMG_ARTS ? ss->arts_dealt_mul : 1.0);
    }
    double tmul = (hc->dmg_type == SH_DMG_ELEMENTAL ? 1.0 : ts->dmg_taken_mul) *
                  (hc->dmg_type == SH_DMG_PHYS ? ts->phys_taken_mul
                 : hc->dmg_type == SH_DMG_ARTS ? ts->arts_taken_mul
                 : hc->dmg_type == SH_DMG_ELEMENTAL ? ts->elemental_taken_mul
                 : ts->true_taken_mul);
    est *= m * tmul;
    return (est > 0.0 && isfinite(est)) ? est : 0.0;
}

static void opb_cap_pre_mitigated(ShBattle *b, ShHookCtx *hc, ShUnit *dst, double max_post) {
    if (!b || !hc || !dst) return;
    double est = opb_est_mitigated(b, hc, dst);
    if (!(est > max_post + 1e-9)) return;
    if (!(max_post > 0.0)) { hc->amount = 0.0; return; }
    if (hc->dmg_type == SH_DMG_PHYS) {
        const ShUnitStats *ts = sh_unit_stats_fast(b, dst);
        const ShUnitStats *ss = opb_valid_slot(b, hc->source_slot) ? sh_unit_stats_fast(b, &b->units[hc->source_slot]) : NULL;
        double m = isfinite(hc->mul) ? hc->mul : 1.0;
        if (ss) m *= ss->dmg_dealt_mul * ss->phys_dealt_mul;
        double tmul = ts->dmg_taken_mul * ts->phys_taken_mul;
        double denom = m * tmul;
        if (!(denom > 1e-12)) { hc->amount = 0.0; return; }
        double need = max_post / denom;
        double d = ts->def - (hc->def_ign_flat + (ss ? ss->def_ignore_flat : 0.0));
        if (d < 0.0) d = 0.0;
        double dip = hc->def_ign_pct + (ss ? ss->def_ignore_pct : 0.0);
        if (dip < 0.0) dip = 0.0;
        if (dip > 1.0) dip = 1.0;
        double eff = d * (1.0 - dip);
        double x_lin = need + eff;
        double x_flr = need / SH_MIN_DAMAGE_RATIO;
        hc->amount = (x_lin - eff >= SH_MIN_DAMAGE_RATIO * x_lin - 1e-12) ? x_lin : x_flr;
        return;
    }
    hc->amount *= (max_post / est);
}

static void hsgma2_on_hp_dmg(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;

    /* S3 dying mode shelters allied ops in range */
    if (aux->ab[2] && hc->target_slot != slot && opb_valid_slot(b, hc->target_slot) && sh_kit_unit_up(u)) {
        ShUnit *t = &b->units[hc->target_slot];
        if (t->side == SH_SIDE_ALLY && t->kind == SH_KIND_OP && t->alive &&
            opb_tile_in_unit_range(b, u, t->tile_r, t->tile_c)) {
            double est_t = opb_est_mitigated(b, hc, t);
            if (est_t >= t->hp) {
                double over = est_t - t->hp;
                if (over > 0.0) sh_deal_hp_lose(b, hc->credit_slot, slot, over);
                /* Let hsgma2_on_fatal prevent t's death and clamp t->hp to 1.0 cleanly. */
                return;
            }
        }
    }

    if (hc->target_slot != slot || !u->alive) return;
    if (hc->cancel || hc->prevented || hc->dmg_type == SH_DMG_HEAL || hc->dmg_type == SH_DMG_ELEMENTAL) return;
    if (!aux->ab[0] || aux->ab[1]) return; /* Initial lethal hit into Ego is handled cleanly by hsgma2_on_fatal. */
    double est = opb_est_mitigated(b, hc, u);
    if (!(est > 0.0)) return;
    double cap = sh_kit_talent_bb(u, 0, "max_minus_hp_ratio", 2.0) * sh_unit_stats_fast(b, u)->max_hp;
    aux->af[1] = b->time;
    if (aux->af[0] + est < cap) {
        aux->af[0] += est;
        hc->amount = 0.0;
        /* Since amount becomes 0, rt_on_damaged will not fire; forward hurt SP here. */
        if (opb_valid_slot(b, hc->source_slot)) {
            ShSkillRuntime *sk = sh_kit_skill_rt(sh_kit_runtime_for_battle(b), slot);
            if (sk) sh_skill_rt_on_hit_taken(sk, b, u);
        }
    } else {
        aux->ab[1] = true; /* overflow */
    }
}

static void hsgma2_on_fatal(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->prevented || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;

    if (aux->ab[2] && hc->unit_slot != slot && opb_valid_slot(b, hc->unit_slot) && sh_kit_unit_up(u)) {
        ShUnit *t = &b->units[hc->unit_slot];
        if (t->side == SH_SIDE_ALLY && t->kind == SH_KIND_OP && t->alive &&
            opb_tile_in_unit_range(b, u, t->tile_r, t->tile_c)) {
            hc->prevented = true;
            return;
        }
    }
    if (hc->unit_slot != slot) return;
    bool overflow = aux->ab[1];
    aux->ab[1] = false;
    double cap = sh_kit_talent_bb(u, 0, "max_minus_hp_ratio", 2.0) * sh_unit_stats_fast(b, u)->max_hp;
    double over = aux->ab[0] ? hc->amount : fmax(0.0, hc->amount - u->hp);
    if (aux->ab[2]) {
        hc->prevented = true;
        if (aux->ab[0]) aux->af[0] = fmin(cap, aux->af[0] + over);
        else hsgma2_ego_enter(b, u, aux, fmin(cap, over));
        return;
    }
    if (overflow) return;
    double pool = (aux->ab[0] ? aux->af[0] : 0.0) + over;
    if (pool >= cap) return;
    hc->prevented = true;
    bool was_ego = aux->ab[0];
    if (was_ego) {
        aux->af[0] = pool;
        aux->af[1] = b->time;
        if (opb_valid_slot(b, hc->source_slot)) {
            ShSkillRuntime *sk = sh_kit_skill_rt(sh_kit_runtime_for_battle(b), slot);
            if (sk) sh_skill_rt_on_hit_taken(sk, b, u);
        }
    } else {
        hsgma2_ego_enter(b, u, aux, pool);
    }
}

static void hsgma2_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->cancel || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;

    /* Incoming enemy damage (fires even when Ego absorbs HP damage): S1 karma counter and AST-X counter */
    if (hc->target_slot == slot && u->alive && hc->dmg_type != SH_DMG_HEAL &&
        hc->dmg_type != SH_DMG_ELEMENTAL && opb_valid_slot(b, hc->source_slot)) {
        ShUnit *src = &b->units[hc->source_slot];
        if (src->side == SH_SIDE_ENEMY && src->alive) {
            if (aux->ab[3]) {
                double sc = sh_kit_bb(u, "atk_scale", 1.2);
                if (sc > 0.0) {
                    ShKitDmgOpts o;
                    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
                    o.is_skill = true;
                    o.ignore_select = true;
                    aux->ab[6] = true;
                    sh_kit_deal_damage(b, slot, src->slot, &o);
                    aux->ab[6] = false;
                }
            }
            double astx = sh_kit_trait_bb(u, "atk_scale", 0.0);
            ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
            if (astx > 0.0 && (sh_kit_skill_active(rt, slot) || aux->ab[2]) && src->alive) {
                ShKitDmgOpts o;
                sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, astx);
                o.ignore_select = true;
                aux->ab[6] = true;
                sh_kit_deal_damage(b, slot, src->slot, &o);
                aux->ab[6] = false;
            }
        }
    }

    /* Outgoing attack damage: AST-X bonus arts addition (normal/skill attacks only, not shield pulses/counters) */
    if (hc->source_slot == slot && hc->dmg_type != SH_DMG_ELEMENTAL &&
        !aux->ab[6] && opb_valid_slot(b, hc->target_slot)) {
        ShUnit *t = &b->units[hc->target_slot];
        double astx = sh_kit_trait_bb(u, "atk_scale", 0.0);
        ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
        if (astx > 0.0 && t->side == SH_SIDE_ENEMY && t->alive &&
            (sh_kit_skill_active(rt, slot) || aux->ab[2])) {
            aux->ab[6] = true;
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, astx);
            sh_kit_deal_damage(b, slot, t->slot, &o);
            aux->ab[6] = false;
        }
    }
}

static void hsgma2_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    aux->ab[1] = false;

    /* T1 ego pool update */
    if (aux->ab[0]) {
        if (!sh_kit_unit_up(u)) {
            hsgma2_ego_leave(b, u, aux);
        } else {
            double surplus = u->hp - 1.0;
            if (surplus > 0.0 && aux->af[0] > 0.0) {
                double take = surplus < aux->af[0] ? surplus : aux->af[0];
                aux->af[0] -= take;
                u->hp -= take;
            }
            if (!(aux->af[0] > 1e-9)) {
                hsgma2_ego_leave(b, u, aux);
            } else {
                double quiet = sh_kit_talent_bb(u, 0, "hsgma2_t_1[heal].interval", 5.0);
                double regen = sh_kit_talent_bb(u, 0, "hsgma2_t_1[heal].hp_recovery_per_sec_by_max_hp_ratio", 0.12);
                bool want = regen > 0.0 && (b->time - aux->af[1] >= quiet - 1e-9);
                if (want) {
                    double dt = hc && hc->dt > 0.0 ? hc->dt : b->dt;
                    double max_hp = sh_unit_stats_fast(b, u)->max_hp;
                    double rec = regen * max_hp * dt;
                    if (rec > 0.0) {
                        double applied = rec < aux->af[0] ? rec : aux->af[0];
                        aux->af[0] -= applied;
                        u->stat_heal += applied;
                        if (rec > applied) {
                            double extra_h = rec - applied;
                            double room = max_hp - u->hp;
                            if (extra_h > room) extra_h = room;
                            if (extra_h > 0.0) {
                                u->hp += extra_h;
                                u->stat_heal += extra_h;
                            }
                        }
                        if (!(aux->af[0] > 1e-9)) {
                            hsgma2_ego_leave(b, u, aux);
                        }
                    }
                }
            }
        }
    }

    /* T2 berserk RES/ATK */
    if (!sh_kit_unit_up(u)) {
        sh_kit_remove_buff_tag(b, slot, "talent:hsgma2:berserk");
        return;
    }
    double hi = sh_kit_talent_bb(u, 1, "max_hp_ratio", 1.0);
    double lo = sh_kit_talent_bb(u, 1, "min_hp_ratio", 0.3);
    double res0 = sh_kit_talent_bb(u, 1, "max_magic_resistance", 0.0);
    double res1 = sh_kit_talent_bb(u, 1, "min_magic_resistance", 50.0);
    double atk0 = sh_kit_talent_bb(u, 1, "max_atk", 0.0);
    double atk1 = sh_kit_talent_bb(u, 1, "min_atk", 0.35);
    double extra = sh_kit_talent_bb(u, 1, "atk", 0.0);
    if (hi > lo) {
        double ratio = aux->ab[0] ? 0.0 : opb_hp_ratio(b, u);
        double f = opb_clamp01((hi - ratio) / (hi - lo));
        if (fabs(aux->af[7] - f) >= 1e-4) {
            aux->af[7] = f;
            ShKitBuffSpec bs = {0};
            bs.res_flat = res0 + (res1 - res0) * f;
            bs.atk_pct = atk0 + (atk1 - atk0) * f + (f >= 1.0 - 1e-9 ? extra : 0.0);
            sh_kit_hold_buff(b, slot, slot, "talent:hsgma2:berserk",
                             (bs.res_flat != 0.0 || bs.atk_pct != 0.0), &bs);
        }
    }
}

static bool kit_char_1044_hsgma2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opb_sel_skill(ctx, "skchr_hsgma2_1", "skchr_hsgma2_2", "skchr_hsgma2_3", 3);
    OpbUnitAux *aux = opb_aux_init(b, u);
    if (aux) aux->af[7] = -1.0;

    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) p->dmg_type = SH_DMG_PHYS;

    opb_hook(ctx, SH_HOOK_DEPLOY, hsgma2_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_BEFORE_ATTACK, hsgma2_on_before_attack, (void *)(intptr_t)u->slot, -5, false);
    opb_hook(ctx, SH_HOOK_HIT, hsgma2_on_hp_dmg, (void *)(intptr_t)u->slot, 900, false);
    opb_hook(ctx, SH_HOOK_HP_DAMAGE, hsgma2_on_hp_dmg, (void *)(intptr_t)u->slot, -50, false);
    opb_hook(ctx, SH_HOOK_FATAL, hsgma2_on_fatal, (void *)(intptr_t)u->slot, -40, false);
    opb_hook(ctx, SH_HOOK_HIT, hsgma2_on_hit, (void *)(intptr_t)u->slot, -20, false);
    opb_hook(ctx, SH_HOOK_ATTACK, hsgma2_on_attack, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_TICK, hsgma2_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.50);
        sb.def_pct = sh_kit_bb(u, "def", 0.60);
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_HIT,
            opb_sp_cost(u, 15.0), opb_init_sp(u, 0.0), 0.0, &sb,
            hsgma2_s1_start, hsgma2_s1_end, NULL, NULL);
    } else if (sel == 2) {
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            opb_sp_cost(u, 6.0), opb_init_sp(u, 0.0), 60.0, NULL,
            hsgma2_s2_start, hsgma2_s2_end, hsgma2_s2_tick, NULL);
        if (sk) sk->manual = false; /* AUTO skill */
    } else {
        ShKitBuffSpec sb = {0};
        sb.hp_pct = sh_kit_bb(u, "max_hp", 0.80);
        sb.atk_pct = sh_kit_bb(u, "atk", 1.20);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_CUSTOM_RANGE, SH_SP_TIME,
            opb_sp_cost(u, 45.0), opb_init_sp(u, 25.0), opb_dur(u, 30.0), &sb,
            hsgma2_s3_start, hsgma2_s3_end, NULL, NULL);
        opb_set_trigger_grid(sk, OPB_GRID_X2, 21);
    }
    return true;
}

/* =========================================================================
 * Operator 2: char_017_huang (煌 — Centurion Guard)
 * ========================================================================= */

static void huang_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    double sc = sh_kit_bb(u, "atk_scale", 2.9);
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    int32_t base_blk = us->block_cnt > 1 ? us->block_cnt : 1;
    int32_t blk = base_blk + (int32_t)floor(us->max_targets);
    if (blk < 1) blk = 1;
    if (blk > 32) blk = 32;
    int32_t tg[32];
    int32_t n = opb_pick_attack_targets(b, u, false, true, blk, tg);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
    o.is_attack = true;
    o.is_skill = true;
    for (int32_t i = 0; i < n; i++) {
        if (b->units[tg[i]].alive) sh_kit_deal_damage(b, u->slot, tg[i], &o);
    }
}

static void huang_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opb_apply_range(b, u, OPB_GRID_2_2, 3);
}

static void huang_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    opb_restore_range(b, u);
}

static void huang_s3_finish(ShBattle *b, ShUnit *u, OpbUnitAux *aux) {
    aux->ab[2] = true; /* finish done */
    double hpr = sh_kit_bb(u, "hp_ratio", 0.25);
    double loss = sh_unit_stats_fast(b, u)->max_hp * hpr;
    if (loss > u->hp - 1.0) loss = u->hp - 1.0;
    if (loss > 0.0) sh_deal_hp_lose(b, u->slot, u->slot, loss);
    if (!sh_kit_unit_up(u)) return;
    double sc = sh_kit_bb(u, "damage_by_atk_scale", 4.0);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
    o.is_skill = true;
    sh_kit_deal_in_range(b, u->slot, OPB_GRID_3_6, 9, &o, true, false, 64, NULL);
}

static void huang_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opb_save_profile(b, u);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) p->no_attack = true;
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (aux) { aux->af[2] = 0.0; aux->ai[2] = 0; aux->ab[2] = false; }
    ShKitBuffSpec sb = {0};
    sh_kit_add_buff(b, u->slot, u->slot, "skill:huang:ramp", &sb);
}

static void huang_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    if (!opb_can_act(b, u)) {
        sh_skill_rt_end(sk, b, u, SH_SK_END_MANUAL);
        return;
    }
    aux->af[2] += dt;
    double dur = sk->duration > 1.1 ? sk->duration : 10.0;
    while (aux->ai[2] < 9 && aux->af[2] >= (double)(aux->ai[2] + 1) - 1e-9) {
        aux->ai[2]++;
        double r = (double)aux->ai[2] / (dur - 1.05);
        if (r > 1.0) r = 1.0;
        ShKitBuffSpec rb = {0};
        rb.atk_pct = sh_kit_bb(u, "atk", 0.80) * r;
        rb.def_pct = sh_kit_bb(u, "def", 0.80) * r;
        sh_kit_add_buff(b, u->slot, u->slot, "skill:huang:ramp", &rb);
        if (aux->ai[2] >= 9) {
            huang_s3_finish(b, u, aux);
            return;
        }
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 1.0);
        o.is_skill = true;
        int32_t foes[64];
        int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, false, true, false, foes, 64);
        if (u->ally_idx >= 0 && b->ally_ranges && u->blocking_count > 0) {
            const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
            for (int32_t bi = 0; bi < u->blocking_count && fn < 64; bi++) {
                int32_t es = ar->blocking[bi];
                if (!opb_valid_slot(b, es)) continue;
                const ShUnit *be = &b->units[es];
                if (be->blocked_by != u->slot || !sh_kit_can_target_enemy(b, u, be, false, true, false)) continue;
                bool dup = false;
                for (int32_t j = 0; j < fn; j++) if (foes[j] == es) { dup = true; break; }
                if (!dup) foes[fn++] = es;
            }
        }
        for (int32_t j = 0; j < fn; j++) {
            if (b->units[foes[j]].alive) sh_kit_deal_damage(b, u->slot, foes[j], &o);
        }
    }
}

static void huang_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux && !aux->ab[2] && r != SH_SK_END_DEATH && sh_kit_unit_up(u)) {
        huang_s3_finish(b, u, aux);
    }
    sh_kit_remove_buff_tag(b, u->slot, "skill:huang:ramp");
    opb_restore_profile(b, u);
}

static void huang_t2_res_cb(ShBattle *b, uint32_t sid, int32_t fc, void *ud) {
    (void)sid; (void)fc;
    uintptr_t packed = (uintptr_t)ud;
    int32_t slot = (int32_t)(packed & 0xFFFFu);
    int32_t seq = (int32_t)(packed >> 16);
    if (!opb_valid_slot(b, slot) || !sh_kit_unit_up(&b->units[slot])) return;
    ShUnit *u = &b->units[slot];
    if (u->deploy_seq != seq) return;
    double res = -sh_kit_talent_bb(u, 1, "huang_t_2.one_minus_status_resistance",
                                   sh_kit_talent_bb(u, 1, "one_minus_status_resistance", -0.5));
    if (res > 0.0) sh_kit_apply_status(b, slot, slot, SH_STATUS_RESIST, INFINITY, res);
}

static void huang_t2_atk_cb(ShBattle *b, uint32_t sid, int32_t fc, void *ud) {
    (void)sid; (void)fc;
    uintptr_t packed = (uintptr_t)ud;
    int32_t slot = (int32_t)(packed & 0xFFFFu);
    int32_t seq = (int32_t)(packed >> 16);
    if (!opb_valid_slot(b, slot) || !sh_kit_unit_up(&b->units[slot])) return;
    ShUnit *u = &b->units[slot];
    if (u->deploy_seq != seq) return;
    double atk = sh_kit_talent_bb(u, 1, "huang_t_2[e_002_atk].atk", 0.0);
    if (atk > 0.0) {
        ShKitBuffSpec bs = {0};
        bs.atk_pct = atk;
        sh_kit_add_buff(b, slot, slot, "talent:huang:atk", &bs);
    }
}

static void huang_t2_aspd_cb(ShBattle *b, uint32_t sid, int32_t fc, void *ud) {
    (void)sid; (void)fc;
    uintptr_t packed = (uintptr_t)ud;
    int32_t slot = (int32_t)(packed & 0xFFFFu);
    int32_t seq = (int32_t)(packed >> 16);
    if (!opb_valid_slot(b, slot) || !sh_kit_unit_up(&b->units[slot])) return;
    ShUnit *u = &b->units[slot];
    if (u->deploy_seq != seq) return;
    double as = sh_kit_talent_bb(u, 1, "huang_t_2[e_002_atk_speed].attack_speed", 0.0);
    if (as > 0.0) {
        ShKitBuffSpec bs = {0};
        bs.aspd = as;
        sh_kit_add_buff(b, slot, slot, "talent:huang:aspd", &bs);
    }
}

static void huang_check_defib(ShBattle *b, ShUnit *u, OpbUnitAux *aux) {
    if (!b || !u || !aux || !sh_kit_unit_up(u)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    int32_t slot = u->slot;
    double trigA = sh_kit_talent_bb(u, 0, "hp_ratio", 0.25);
    double healA = sh_kit_talent_bb(u, 0, "huang_t_1[heal].hp_ratio", 0.5);
    double durA = sh_kit_talent_bb(u, 0, "huang_t_1[lock].duration", 6.0);
    if (aux->ab[0] && opb_hp_ratio(b, u) <= trigA + 1e-9) {
        aux->ab[0] = false;
        aux->af[0] = b->time + durA;
        sh_kit_heal(b, slot, slot, sh_unit_stats_fast(b, u)->max_hp * healA, false, 0.0, false);
    }
    double trigB = opb_hidden_bb(rt, u, "huang_e_003[lock].check_hp_ratio", 0.25);
    double healB = opb_hidden_bb(rt, u, "huang_e_003[lock].hp_ratio", 0.5);
    double durB = opb_hidden_bb(rt, u, "huang_e_003[lock].duration", 8.0);
    if (aux->ab[1] && !aux->ab[0] && opb_hp_ratio(b, u) <= trigB + 1e-9) {
        aux->ab[1] = false;
        aux->af[1] = b->time + durB;
        if (!(b->time < aux->af[0])) {
            sh_kit_heal(b, slot, slot, sh_unit_stats_fast(b, u)->max_hp * healB, false, 0.0, false);
        }
    }
}

static void huang_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (aux) {
        aux->ab[0] = true; /* undeadA */
        aux->ab[1] = opb_hidden_bb(rt, u, "huang_e_003[lock].check_hp_ratio", 0.0) > 0.0; /* undeadB */
        aux->ab[4] = false;
        aux->af[0] = -INFINITY; /* lockA */
        aux->af[1] = -INFINITY; /* lockB */
    }
    if (b->hooks) {
        void *tag = (void *)((uintptr_t)(slot & 0xFFFF) | ((uintptr_t)(uint32_t)u->deploy_seq << 16));
        double res_at = sh_kit_talent_bb(u, 1, "huang_t_2.interval",
                        sh_kit_talent_bb(u, 1, "interval", 12.0));
        sh_sched_after(b->hooks, b->time, res_at, huang_t2_res_cb, tag, slot, false);
        double atk_at = sh_kit_talent_bb(u, 1, "huang_t_2[e_002_atk].interval", 0.0);
        if (atk_at > 0.0) sh_sched_after(b->hooks, b->time, atk_at, huang_t2_atk_cb, tag, slot, false);
        double as_at = sh_kit_talent_bb(u, 1, "huang_t_2[e_002_atk_speed].interval", 0.0);
        if (as_at > 0.0) sh_sched_after(b->hooks, b->time, as_at, huang_t2_aspd_cb, tag, slot, false);
    }
}

static void huang_on_fatal(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || hc->prevented || !opb_valid_slot(b, slot)) return;
    OpbUnitAux *aux = opb_aux_get(b, &b->units[slot], false);
    if (aux && (aux->ab[0] || aux->ab[1])) {
        hc->prevented = true;
        aux->ab[4] = true;
    }
}

static void huang_on_hp_dmg(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->target_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    double flA = sh_kit_talent_bb(u, 0, "huang_t_1[lock].min_hp_ratio", 0.5);
    double flB = opb_hidden_bb(rt, u, "huang_e_003[lock].min_hp_ratio", 0.5);
    double fl = 0.0;
    if (b->time < aux->af[0]) fl = flA;
    if (b->time < aux->af[1] && flB > fl) fl = flB;
    if (fl > 0.0) {
        double allow = u->hp - fl * sh_unit_stats_fast(b, u)->max_hp;
        if (allow < 0.0) allow = 0.0;
        opb_cap_pre_mitigated(b, hc, u, allow);
    }
}

static void huang_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->target_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!sh_kit_unit_up(u)) return;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    aux->ab[4] = false;
    huang_check_defib(b, u, aux);
}

static void huang_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (hc->source_slot == slot && opb_valid_slot(b, hc->target_slot)) {
        double mul = sh_kit_trait_bb(u, "atk_scale", 1.0);
        if (mul != 1.0 && b->units[hc->target_slot].blocked_by >= 0) {
            hc->amount *= mul;
        }
    }
    if (hc->target_slot == slot && hc->dmg_type == SH_DMG_PHYS) {
        double dr = sh_kit_trait_bb(u, "damage_resistance", 0.0);
        double thr = sh_kit_trait_bb(u, "hp_ratio", 0.5);
        if (dr > 0.0 && opb_hp_ratio(b, u) > thr) hc->mul *= (1.0 - dr);
    }
}

static void huang_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux && aux->ab[4]) {
        aux->ab[4] = false;
        huang_check_defib(b, u, aux);
    }
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    double pen = opb_hidden_bb(rt, u, "def_penetrate_fixed", 0.0);
    if (pen > 0.0) {
        double thr = opb_hidden_bb(rt, u, "hp_ratio", 0.5);
        ShKitBuffSpec bs = {0};
        bs.def_ignore_flat = pen;
        sh_kit_hold_buff(b, slot, slot, "talent:huang:defPen",
                         sh_kit_unit_up(u) && opb_hp_ratio(b, u) > thr, &bs);
    }
}

static bool kit_char_017_huang(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opb_sel_skill(ctx, "skchr_huang_1", "skchr_huang_2", "skchr_huang_3", 2);
    OpbUnitAux *aux = opb_aux_init(b, u);
    if (aux) {
        aux->ab[0] = true;
        aux->ab[1] = opb_hidden_bb(ctx->rt, u, "huang_e_003[lock].check_hp_ratio", 0.0) > 0.0;
        aux->af[0] = -INFINITY;
        aux->af[1] = -INFINITY;
    }

    opb_hook(ctx, SH_HOOK_DEPLOY, huang_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_FATAL, huang_on_fatal, (void *)(intptr_t)u->slot, -20, false);
    opb_hook(ctx, SH_HOOK_HP_DAMAGE, huang_on_hp_dmg, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_DAMAGED, huang_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_HIT, huang_on_hit, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_TICK, huang_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            opb_sp_cost(u, 3.0), opb_init_sp(u, 0.0), true, NULL, huang_s1_atk, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.00);
        sb.def_pct = sh_kit_bb(u, "def", 0.35);
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            opb_sp_cost(u, 70.0), opb_init_sp(u, 0.0), 0.0, &sb,
            huang_s2_start, huang_s2_end, NULL, NULL);
    } else {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 35.0), opb_init_sp(u, 20.0), opb_dur(u, 10.0), NULL,
            huang_s3_start, huang_s3_end, huang_s3_tick, NULL);
    }
    return true;
}

/* =========================================================================
 * Operator 3: char_134_ifrit (伊芙利特 — Blast Caster)
 * ========================================================================= */

static void ifrit_s2_dot_cb(ShBattle *b, uint32_t sid, int32_t fc, void *ud) {
    (void)sid; (void)fc;
    int32_t packed = (int32_t)(intptr_t)ud;
    int32_t src_slot = (packed >> 16) & 0xFFFF;
    int32_t dst_slot = packed & 0xFFFF;
    if (!opb_valid_slot(b, src_slot) || !opb_valid_slot(b, dst_slot)) return;
    ShUnit *u = &b->units[src_slot];
    ShUnit *e = &b->units[dst_slot];
    if (!e->alive) return;
    double sc = sh_kit_bb(u, "burn.atk_scale", 0.33);
    if (sc <= 0.0) return;
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
    o.is_skill = true;
    o.is_dot = true;
    o.bypass_dodge = true;
    sh_kit_deal_damage(b, src_slot, dst_slot, &o);
}

static void ifrit_s2_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    double sc = sh_kit_bb(u, "atk_scale", 2.5);
    double def_cut = sh_kit_bb(u, "def", -200.0);
    double dur = sh_kit_bb(u, "duration", 3.0);
    int32_t foes[64];
    int32_t n = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, 64);
    for (int32_t i = 0; i < n; i++) {
        ShUnit *e = &b->units[foes[i]];
        if (!e->alive) continue;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
        o.is_attack = true;
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, e->slot, &o);
        if (!e->alive) continue;
        if (def_cut != 0.0) {
            ShKitBuffSpec ds = {0};
            ds.def_flat = def_cut;
            ds.value = fabs(def_cut);
            sh_kit_add_timed_buff(b, e->slot, u->slot, "ifrit:pyroDef", dur, &ds);
        }
        if (b->hooks && sh_kit_bb(u, "burn.atk_scale", 0.33) > 0.0) {
            int32_t packed = ((u->slot & 0xFFFF) << 16) | (e->slot & 0xFFFF);
            for (int32_t k = 1; k <= 3; k++) {
                if ((double)k <= dur + 1e-6) {
                    sh_sched_after(b->hooks, b->time, (double)k, ifrit_s2_dot_cb,
                                   (void *)(intptr_t)packed, u->slot, false);
                }
            }
        }
    }
}

static void ifrit_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opb_save_profile(b, u);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) p->no_attack = true;
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (aux) {
        aux->af[2] = 0.0;
        aux->af[3] = (u->dir == SH_DIR_UP || u->dir == SH_DIR_DOWN) ? 0.333 : 0.4;
        aux->ai[2] = 0;
    }
}

static void ifrit_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)ud;
    if (!opb_can_act(b, u)) {
        sh_skill_rt_end(sk, b, u, SH_SK_END_MANUAL);
        return;
    }
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    aux->af[2] += dt;
    double sc = sh_kit_bb(u, "atk_scale", 1.4);
    double mr = sh_kit_bb(u, "magic_resistance", -10.0);
    int32_t guard = 0;
    while (aux->af[2] >= aux->af[3] - 1e-6 && u->alive && sk->active && guard++ < 8) {
        aux->af[3] += 1.0;
        int32_t foes[64];
        int32_t n = sh_kit_enemies_in_range(b, u->slot, NULL, 0, false, true, false, foes, 64);
        for (int32_t i = 0; i < n; i++) {
            ShUnit *e = &b->units[foes[i]];
            if (!e->alive) continue;
            if (mr != 0.0) {
                ShKitBuffSpec rs = {0};
                if (fabs(mr) < 1.0) rs.res_mul = fmax(0.0, 1.0 + mr);
                else rs.res_flat = mr;
                sh_kit_add_timed_buff(b, e->slot, u->slot, "ifrit:scorchRes", 1.0, &rs);
            }
            if (e->alive && sc > 0.0) {
                ShKitDmgOpts o;
                sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
                o.is_skill = true;
                sh_kit_deal_damage(b, u->slot, e->slot, &o);
            }
        }
    }
    double ratio = sh_kit_bb(u, "hp_ratio", 0.02);
    guard = 0;
    while (ratio > 0.0 && aux->af[2] >= (double)(aux->ai[2] + 1) - 1e-6 && u->alive && guard++ < 8) {
        aux->ai[2]++;
        sh_deal_hp_lose(b, u->slot, u->slot, sh_unit_stats_fast(b, u)->max_hp * ratio);
    }
}

static void ifrit_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    opb_restore_profile(b, u);
}

static void ifrit_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!sh_kit_unit_up(u)) return;
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (!aux) return;
    double dt = hc && hc->dt > 0.0 ? hc->dt : b->dt;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);

    /* T2 Rhine Circuit SP regen + BLA-X dice SP */
    double sp = sh_kit_talent_bb(u, 1, "sp", 2.0);
    double iv = sh_kit_talent_bb(u, 1, "interval", 5.5);
    if (sp > 0.0 && iv > 0.0) {
        aux->af[0] += dt;
        if (aux->af[0] >= iv - 1e-6) {
            aux->af[0] -= iv;
            sh_kit_grant_sp(rt, slot, sp, SH_SP_REASON_GRANT);
        }
    }
    double dprob = sh_kit_talent_bb(u, 1, "ifrit_e_002[dice_sp].prob", 0.0);
    double dsp = sh_kit_talent_bb(u, 1, "ifrit_e_002[dice_sp].sp", 0.0);
    double div = sh_kit_talent_bb(u, 1, "ifrit_e_002[dice_sp].interval", iv);
    if (dprob > 0.0 && dsp > 0.0 && div > 0.0) {
        aux->af[1] += dt;
        if (aux->af[1] >= div - 1e-6) {
            aux->af[1] -= div;
            if (sh_rng_chance(&b->rng, dprob)) sh_kit_grant_sp(rt, slot, dsp, SH_SP_REASON_GRANT);
        }
    }
}

static void ifrit_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opb_valid_slot(b, slot) || !opb_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY || !sh_kit_unit_up(u)) return;
    double ds = sh_kit_trait_bb(u, "damage_scale", 0.0);
    if (ds > 0.0) {
        double lo = sh_kit_trait_bb(u, "min_dist", 0.0);
        double hi = sh_kit_trait_bb(u, "max_dist", 4.0);
        double d = sh_hypot_fast(e->x - u->x, e->y - u->y);
        double t = hi > lo ? opb_clamp01((d - lo) / (hi - lo)) : 1.0;
        hc->mul *= (1.0 + ds * t);
    }
}

static void ifrit_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opb_valid_slot(b, slot) || !opb_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY || !e->alive || !sh_kit_unit_up(u)) return;
    /* BLA-D: burn element injury on arts damage */
    double ep = sh_kit_trait_bb(u, "ep_damage_ratio", 0.0);
    if (ep > 0.0 && hc->dmg_type == SH_DMG_ARTS && hc->amount > 0.0) {
        sh_kit_deal_elem(b, slot, e->slot, SH_ELEM_BURN, hc->amount * ep, 0.0, SH_DMG_ELEMENTAL, NULL);
    }
    /* BLA-D stage 2+: elemental bonus vs burn-bursting enemy */
    double ex = opb_hidden_bb(sh_kit_runtime_for_battle(b), u, "element_atk_scale", 0.0);
    if (ex > 0.0 && hc->dmg_type == SH_DMG_ARTS && e->alive && opb_unit_in_burst(b, e, SH_STATUS_BURN_BURST)) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ELEMENTAL, ex);
        o.is_dot = true;
        o.bypass_dodge = true;
        sh_kit_deal_damage(b, slot, e->slot, &o);
    }
}

static bool kit_char_134_ifrit(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)opb_aux_init(b, u);
    int32_t sel = opb_sel_skill(ctx, "skchr_ifrit_1", "skchr_ifrit_2", "skchr_ifrit_3", 2);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) { p->dmg_type = SH_DMG_ARTS; p->range_aoe = true; p->can_hit_fly = true; }

    /* T1 Spiritual Dissolution: RES -44% aura on range */
    double mr = sh_kit_talent_bb(u, 0, "magic_resistance", -0.44);
    if (mr != 0.0) {
        ShKitAuraCfg ac = {0};
        ac.key = "ifrit:meltdown";
        ac.target_side = SH_SIDE_ENEMY;
        ac.area = SH_AURA_AREA_RANGE;
        ac.interval = 0.25;
        ac.buff_duration = 0.40;
        ac.strongest_only = true;
        if (fabs(mr) < 1.0) ac.spec.res_mul = fmax(0.0, 1.0 + mr);
        else ac.spec.res_flat = mr;
        ac.spec.value = fabs(mr);
        sh_kit_register_aura(ctx->rt, u->slot, &ac);
    }

    opb_hook(ctx, SH_HOOK_TICK, ifrit_on_tick, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_HIT, ifrit_on_hit, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_DAMAGED, ifrit_on_damaged, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.50);
        sb.aspd = sh_kit_bb(u, "attack_speed", 50.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 30.0), opb_init_sp(u, 15.0), opb_dur(u, 20.0), &sb,
            NULL, NULL, NULL, NULL);
    } else if (sel == 2) {
        int32_t ch = opb_is_synthetic_arena(ctx->rt, u->slot) ? opb_max_charges(u, 3) : (ctx->golden ? 3 : 2);
        opb_setup_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 7.0), opb_init_sp(u, 0.0), ch,
            true, NULL, NULL, ifrit_s2_atk, NULL);
    } else {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 32.0), opb_init_sp(u, 15.0), opb_dur(u, 20.0), NULL,
            ifrit_s3_start, ifrit_s3_end, ifrit_s3_tick, NULL);
    }
    return true;
}

/* =========================================================================
 * Operator 4: char_4009_irene (艾丽妮 — Swordmaster Guard)
 * ========================================================================= */

static void irene_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t tslot = opb_pick_attack_target(b, u, false, true);
    if (tslot < 0) return;
    ShUnit *e = &b->units[tslot];
    double sc = sh_kit_bb(u, "atk_scale", 2.0);
    double lev = sh_kit_bb(u, "levitate", 1.5);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
    o.is_attack = true;
    o.is_skill = true;
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (aux) aux->ab[2] = true;
    sh_kit_deal_damage(b, u->slot, e->slot, &o);
    if (e->alive && lev > 0.0) sh_kit_apply_status(b, e->slot, u->slot, SH_STATUS_LEVITATE, lev, 0.0);
    if (e->alive && u->alive) sh_kit_deal_damage(b, u->slot, e->slot, &o);
    if (aux) {
        aux->ab[2] = false;
        if (aux->ab[1]) {
            aux->ab[1] = false;
            double sp = sh_kit_talent_bb(u, 0, "sp", 0.0);
            if (sp > 0.0 && u->alive) sh_kit_grant_sp(sh_kit_runtime_for_battle(b), u->slot, sp, SH_SP_REASON_GRANT);
        }
    }
}

static void irene_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    int32_t max_t = (int32_t)floor(sh_kit_bb(u, "max_target", 6.0));
    if (max_t < 1) max_t = 1;
    int32_t foes[32];
    int32_t n = sh_kit_pick_n_targets(b, u->slot, OPB_GRID_3_12, 8, SH_SORT_NEAREST_GOAL,
                                      max_t > 32 ? 32 : max_t, false, true, foes);
    double sc = sh_kit_bb(u, "atk_scale", 3.5);
    double lev = sh_kit_bb(u, "levitate", 4.0);
    double wlim = sh_kit_bb(u, "value", 3.0);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
    o.is_skill = true;
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (aux) aux->ab[2] = true;
    for (int32_t i = 0; i < n; i++) {
        ShUnit *e = &b->units[foes[i]];
        sh_kit_deal_damage(b, u->slot, e->slot, &o);
        if (e->alive && lev > 0.0 && sh_unit_stats_fast(b, e)->mass_level <= wlim + 1e-9) {
            sh_kit_apply_status(b, e->slot, u->slot, SH_STATUS_LEVITATE, lev, 0.0);
        }
    }
    if (aux) {
        aux->ab[2] = false;
        if (aux->ab[1]) {
            aux->ab[1] = false;
            double sp = sh_kit_talent_bb(u, 0, "sp", 0.0);
            if (sp > 0.0 && u->alive) sh_kit_grant_sp(sh_kit_runtime_for_battle(b), u->slot, sp, SH_SP_REASON_GRANT);
        }
    }
}

static void irene_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opb_save_profile(b, u);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) p->no_attack = true;
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (aux) { aux->af[0] = 0.0; aux->ai[0] = 0; }
    int32_t foes[64];
    int32_t n = sh_kit_enemies_in_range(b, u->slot, OPB_GRID_X1, 13, false, true, false, foes, 64);
    double sc = sh_kit_bb(u, "atk_scale", 3.0);
    double lev = sh_kit_bb(u, "levitate", 4.0);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
    o.is_skill = true;
    for (int32_t i = 0; i < n; i++) {
        ShUnit *e = &b->units[foes[i]];
        sh_kit_deal_damage(b, u->slot, e->slot, &o);
        if (e->alive && lev > 0.0) sh_kit_apply_status(b, e->slot, u->slot, SH_STATUS_LEVITATE, lev, 0.0);
    }
}

static void irene_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    aux->af[0] += dt;
    double iv = sh_kit_bb(u, "multi_hit_interval", 0.3);
    if (iv < 0.05) iv = 0.05;
    int32_t times = (int32_t)floor(sh_kit_bb(u, "multi_times", 10.0));
    double sc = sh_kit_bb(u, "multi_atk_scale", 2.5);
    while (aux->ai[0] < times && aux->af[0] + 1e-9 >= (double)(aux->ai[0] + 1) * iv) {
        aux->ai[0]++;
        int32_t foes[64];
        int32_t n = sh_kit_enemies_in_range(b, u->slot, OPB_GRID_X1, 13, true, false, false, foes, 64);
        if (n <= 0) continue;
        int32_t pick = sh_kit_pick_random_target(b, foes, n);
        if (!opb_valid_slot(b, pick)) continue;
        double cx = b->units[pick].x, cy = b->units[pick].y;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
        o.is_skill = true;
        for (int32_t j = 0; j < b->enemy_count; j++) {
            int32_t es = b->enemy_slots[j];
            ShUnit *e = &b->units[es];
            if (!sh_kit_can_target_enemy(b, u, e, true, false, false)) continue;
            if (sh_hypot_fast(e->x - cx, e->y - cy) <= 1.1 + 1e-9) {
                o.is_splash = (es != pick);
                sh_kit_deal_damage(b, u->slot, es, &o);
            }
        }
        if (!u->alive || !sk->active) return;
    }
}

static void irene_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    opb_restore_profile(b, u);
}

static void irene_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opb_valid_slot(b, slot)) return;
    OpbUnitAux *aux = opb_aux_get(b, &b->units[slot], true);
    if (aux) { aux->ab[0] = false; aux->ab[1] = false; }
}

static void irene_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opb_valid_slot(b, slot) || !opb_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *t = &b->units[hc->target_slot];
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (hc->dmg_type == SH_DMG_PHYS && aux) {
        double pen = sh_kit_talent_bb(u, 0, "def_penetrate", 0.50);
        double prob = sh_kit_talent_bb(u, 0, "prob", 0.50);
        if (pen > 0.0) {
            if (!aux->ab[0]) {
                aux->ab[0] = sh_unit_is_flying_fast(b, t) || (prob > 0.0 && sh_rng_chance(&b->rng, prob));
            }
            if (aux->ab[0]) hc->def_ign_pct += pen;
        }
    }
    double skill_mul = sh_kit_trait_bb(u, "damage_scale", 1.0);
    if (skill_mul != 1.0 && ((aux && aux->ab[2]) || sh_kit_skill_active(sh_kit_runtime_for_battle(b), slot))) {
        hc->mul *= skill_mul;
    }
}

static void irene_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opb_valid_slot(b, slot)) return;
    OpbUnitAux *aux = opb_aux_get(b, &b->units[slot], false);
    if (aux && aux->ab[0] && hc->dmg_type == SH_DMG_PHYS) aux->ab[0] = false;
}

static void irene_on_kill(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opb_valid_slot(b, slot) || !opb_valid_slot(b, hc->target_slot)) return;
    ShUnit *e = &b->units[hc->target_slot];
    OpbUnitAux *aux = opb_aux_get(b, &b->units[slot], false);
    if (aux && e->side == SH_SIDE_ENEMY && sh_unit_is_flying_fast(b, e) &&
        (aux->ab[2] || sh_kit_skill_active(sh_kit_runtime_for_battle(b), slot))) {
        aux->ab[1] = true;
    }
}

static void irene_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!u->alive || !u->deployed || u->hidden) return;
    /* T2 Sword of Purification: double ASPD (+ SWO-Y ATK) while a living non-hidden seamonster is on the field */
    bool has_sm = false;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t es = b->enemy_slots[i];
        const ShUnit *e = &b->units[es];
        if (e->alive && !e->hidden && sh_csys_unit_has_enemy_tag(b, es, OPB_ETAG_SEAMONSTER)) {
            has_sm = true;
            break;
        }
    }
    if (has_sm) {
        ShKitBuffSpec sm = {0};
        sm.aspd = sh_kit_talent_bb(u, 1, "attack_speed", 21.0);
        sm.atk_pct = sh_kit_talent_bb(u, 1, "atk", 0.0);
        sm.duration = -1.0;
        if (sm.aspd != 0.0 || sm.atk_pct != 0.0) {
            sh_kit_add_buff(b, slot, slot, "talent:irene:seamonster", &sm);
        }
    } else {
        sh_kit_remove_buff_tag(b, slot, "talent:irene:seamonster");
    }
    /* S2 ground-only activation guard (cannot open if no ground enemy in 3-12) */
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux && aux->ai[1] == 2) {
        ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
        ShSkillRuntime *sk = rt ? sh_kit_skill_rt(rt, slot) : NULL;
        const ShUnitStats *us = sh_unit_stats_fast(b, u);
        if (sk && sk->charges >= 1 && !sk->active && !sk->pending_attack &&
            !(us->flags & (SH_FLAG_STUN | SH_FLAG_SILENCE)) &&
            (!sk->manual || b->time >= sk->op_ready_at - 1e-9) &&
            b->time >= sk->next_cast_at - 1e-9) {
            int32_t foes[1];
            if (sh_kit_enemies_in_range(b, slot, OPB_GRID_3_12, 8, false, true, true, foes, 1) > 0) {
                if (sh_skill_rt_cast(sk, b, u)) {
                    if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_SKILL_START)) {
                        ShHookCtx sc; sh_hook_ctx_init(&sc); sc.unit_slot = slot;
                        sh_hooks_emit(b->hooks, b, SH_HOOK_SKILL_START, &sc);
                    }
                    if (!sk->active && b->hooks && sh_hooks_has(b->hooks, SH_HOOK_SKILL_END)) {
                        ShHookCtx ec; sh_hook_ctx_init(&ec); ec.unit_slot = slot;
                        sh_hooks_emit(b->hooks, b, SH_HOOK_SKILL_END, &ec);
                    }
                }
            }
        }
    }
}

static void irene_on_skill_end(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux && aux->ab[1]) {
        aux->ab[1] = false;
        double sp = sh_kit_talent_bb(u, 0, "sp", 0.0);
        if (sp > 0.0 && u->alive) sh_kit_grant_sp(sh_kit_runtime_for_battle(b), slot, sp, SH_SP_REASON_GRANT);
    }
}

static bool kit_char_4009_irene(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    OpbUnitAux *aux = opb_aux_init(b, u);
    int32_t sel = opb_sel_skill(ctx, "skchr_irene_1", "skchr_irene_2", "skchr_irene_3", 3);
    if (aux) aux->ai[1] = sel;
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) { p->dmg_type = SH_DMG_PHYS; p->multi_hit = 2; }

    /* T2 Sword of Purification permanent ASPD (+ SWO-Y ATK) */
    ShKitBuffSpec t2 = {0};
    t2.aspd = sh_kit_talent_bb(u, 1, "attack_speed", 21.0);
    t2.atk_pct = sh_kit_talent_bb(u, 1, "atk", 0.0);
    t2.persist = true;
    sh_kit_add_buff(b, u->slot, u->slot, "talent:irene:sword", &t2);

    /* SWO-Y flat DEF ignore */
    double df = sh_kit_trait_bb(u, "def_penetrate_fixed", 0.0);
    if (df > 0.0) {
        ShKitBuffSpec pf = {0};
        pf.def_ignore_flat = df;
        pf.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "trait:irene:pierce", &pf);
    }

    opb_hook(ctx, SH_HOOK_TICK, irene_on_tick, (void *)(intptr_t)u->slot, 10, false);
    opb_hook(ctx, SH_HOOK_DEPLOY, irene_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_HIT, irene_on_hit, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_DAMAGED, irene_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_KILL, irene_on_kill, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_SKILL_END, irene_on_skill_end, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            opb_sp_cost(u, 4.0), opb_init_sp(u, 0.0),
            true, NULL, irene_s1_atk, NULL);
    } else if (sel == 2) {
        ShSkillRuntime *sk = sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_NEVER, SH_SP_ATTACK,
            opb_sp_cost(u, 8.0), opb_init_sp(u, 0.0), opb_max_charges(u, 2),
            false, irene_s2_start, NULL, NULL, NULL);
        if (sk) {
            sk->no_range_extend = true;
            opb_set_trigger_grid(sk, OPB_GRID_3_12, 8);
        }
    } else {
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SKILL_RANGE, SH_SP_ATTACK,
            opb_sp_cost(u, 24.0), opb_init_sp(u, 0.0), 3.5, NULL,
            irene_s3_start, irene_s3_end, irene_s3_tick, NULL);
        if (sk) {
            sk->no_range_extend = true;
            opb_set_trigger_grid(sk, OPB_GRID_X1, 13);
        }
    }
    return true;
}

/* =========================================================================
 * Operator 5: char_4072_ironmn (白铁 — Artificer Supporter)
 * ========================================================================= */

static void ironmn_spawn_device(ShKitRuntime *rt, ShBattle *b, ShUnit *u, OpbUnitAux *aux) {
    if (!rt || !b || !u || !aux || !sh_kit_unit_up(u)) return;
    if (!opb_is_synthetic_arena(rt, u->slot)) return;
    if (aux->ai[1] <= 0) return; /* stock empty */
    int32_t alive = 0;
    for (int32_t i = 0; i < aux->tok_count; i++) {
        int32_t ts = aux->tok_slots[i];
        if (opb_valid_slot(b, ts) && sh_kit_unit_up(&b->units[ts])) alive++;
    }
    if (alive >= 2) return;
    int32_t r = 0, c = 0;
    if (!sh_kit_free_tile_around(b, u, false, true, &r, &c)) return;

    ShTokenSpec sp;
    sh_token_spec_init(&sp, SH_TOK_SUMMON_RANGED);
    sp.ground = true;
    sp.untargetable = true;
    sp.leaves_with_owner = true;
    sp.base.max_hp = aux->ai[0] == 3 ? 3000.0 : 1200.0;
    sp.base.def = 200.0;
    sp.base.block_cnt = 0.0;
    sp.profile.no_attack = true;
    const char *tid = aux->ai[0] == 1 ? "token_10027_ironmn_pile1" :
                      aux->ai[0] == 2 ? "token_10027_ironmn_pile2" : "token_10027_ironmn_pile3";
    int32_t slot = sh_kit_spawn_token(rt, u->slot, tid, r, c, (ShDir)u->dir, &sp);
    if (slot >= 0) {
        aux->ai[1]--;
        if (aux->tok_count < 8) {
            aux->tok_slots[aux->tok_count] = slot;
            aux->tok_timers[aux->tok_count] = b->time;
            aux->tok_meta[aux->tok_count] = 0;
            aux->tok_count++;
        }
        ShKitBuffSpec db = {0};
        db.flags = SH_FLAG_UNTARGETABLE | SH_FLAG_NO_HEAL |
                   (aux->ai[0] == 3 ? (SH_FLAG_ISOLATED | SH_FLAG_NO_DISPLACE) : SH_FLAG_INVULNERABLE);
        db.persist = true;
        sh_kit_add_buff(b, slot, u->slot, "ironmn:device", &db);
    }
}

static void ironmn_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux && aux->ai[1] < aux->ai[2]) aux->ai[1]++;
    opb_save_profile(b, u);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) p->dmg_mul = sh_kit_bb(u, "attack@atk_scale", 1.8);
}

static void ironmn_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    opb_restore_profile(b, u);
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    for (int32_t i = 0; i < aux->tok_count; i++) {
        int32_t ts = aux->tok_slots[i];
        if (opb_valid_slot(b, ts) && sh_kit_unit_up(&b->units[ts])) {
            sh_battle_kill_unit(b, ts, -1);
        }
    }
}

static void ironmn_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opb_save_profile(b, u);
    opb_sync_hit_all_blocked(b, u);
}

static void ironmn_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)dt; (void)ud;
    opb_sync_hit_all_blocked(b, u);
}

static void ironmn_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    opb_restore_profile(b, u);
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux && aux->ai[1] < aux->ai[2]) aux->ai[1]++;
}

static void ironmn_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux && aux->ai[1] < aux->ai[2]) aux->ai[1]++;
}

static void ironmn_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || !sh_kit_unit_up(u)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    double dt = hc && hc->dt > 0.0 ? hc->dt : b->dt;

    /* Try deploying a device from stock periodically */
    aux->af[0] += dt;
    if (aux->af[0] >= 0.25) {
        aux->af[0] = 0.0;
        ironmn_spawn_device(rt, b, u, aux);
    }

    bool sk_on = sh_kit_skill_active(rt, slot);
    int32_t sel = aux->ai[0];
    bool any_near = false;

    for (int32_t i = 0; i < aux->tok_count; i++) {
        int32_t ts = aux->tok_slots[i];
        if (!opb_valid_slot(b, ts) || !sh_kit_unit_up(&b->units[ts])) continue;
        ShUnit *dev = &b->units[ts];
        if (sh_kit_cheb_dist(u, dev) <= 1) any_near = true;

        if (sel == 1) {
            /* Pile1: ATK aura on 1-1 (*talent_scale during S1) */
            double atk = 0.12 * (sk_on ? sh_kit_bb(u, "fake_scale", 3.0) : 1.0);
            int32_t allies[16];
            int32_t an = sh_kit_allies_in_range(b, ts, OPB_GRID_FRONT1, 2, true, true, allies, 16);
            for (int32_t j = 0; j < an; j++) {
                ShKitBuffSpec bs = {0};
                bs.atk_pct = atk;
                sh_kit_add_timed_buff(b, allies[j], ts, "ironmn:pile1", 0.35, &bs);
            }
        } else if (sel == 2) {
            /* Pile2: SP gift every 3.5s (1.75s in S2) + HP bleed */
            double iv = sk_on ? sh_kit_bb(u, "fake_interval", 1.75) : 3.5;
            if (b->time - aux->tok_timers[i] >= iv - 1e-9) {
                aux->tok_timers[i] = b->time;
                int32_t allies[16];
                int32_t an = sh_kit_allies_in_range(b, ts, OPB_GRID_FRONT1, 2, true, true, allies, 16);
                for (int32_t j = 0; j < an; j++) {
                    sh_kit_grant_sp(rt, allies[j], 1.0, SH_SP_REASON_GRANT);
                }
            }
            double bleed = (sk_on ? 0.008 : 0.004) * sh_unit_stats_fast(b, dev)->max_hp * dt;
            if (bleed > 0.0) sh_deal_hp_lose(b, ts, ts, bleed);
        } else {
            /* Pile3 (Crab): behind-tile phys dr + periodic cannon blast every 5s */
            int32_t dr = 0, dc = 1;
            sh_dir_vec((ShDir)dev->dir, &dr, &dc);
            int32_t br = dev->tile_r - dr, bc = dev->tile_c - dc;
            if (sh_grid_in_bounds(br, bc)) {
                int32_t occ = b->occ[br * SH_COLS + bc];
                if (opb_valid_slot(b, occ) && b->units[occ].kind == SH_KIND_OP && b->units[occ].alive) {
                    ShKitBuffSpec pd = {0};
                    pd.phys_taken_mul = 0.85;
                    sh_kit_add_timed_buff(b, occ, ts, "ironmn:crabDr", 0.35, &pd);
                }
            }
            if (b->time - aux->tok_timers[i] >= 5.0 - 1e-9) {
                aux->tok_timers[i] = b->time;
                int32_t foes[32];
                int32_t fn = sh_kit_enemies_in_radius(b, ts, dev->x, dev->y, 3.0, true, false, false, foes, 32);
                if (fn > 0) {
                    sh_deal_hp_lose(b, ts, ts, sh_unit_stats_fast(b, dev)->max_hp * 0.025);
                    ShUnit *tg = &b->units[foes[0]];
                    double owner_atk = sh_unit_stats_fast(b, u)->atk;
                    ShKitDmgOpts o;
                    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 0.0);
                    o.flat_amount = owner_atk * 3.0;
                    o.is_skill = true;
                    sh_kit_deal_damage(b, ts, tg->slot, &o);
                    o.flat_amount = owner_atk * 1.5;
                    sh_kit_deal_splash(b, ts, tg->x, tg->y, 1.1, &o, true, false, 32, NULL);
                }
            }
        }
    }

    /* CRA-X stage 2+: +0.2 SP/s while device in X4 */
    double sp_rec = opb_hidden_bb(rt, u, "sp_recovery_per_sec", 0.0);
    if (sp_rec > 0.0) {
        ShKitBuffSpec sb = {0};
        sb.sp_recovery_flat = sp_rec;
        sh_kit_hold_buff(b, slot, slot, "talent:ironmn:spRecover", any_near, &sb);
    }
}

static void ironmn_on_death(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    /* T2 Thrifty: device destroyed in X4 => prob chance to recover +1 stock */
    if (hc->unit_slot != slot && sh_kit_unit_up(u) && opb_valid_slot(b, hc->unit_slot)) {
        for (int32_t i = 0; i < aux->tok_count; i++) {
            if (aux->tok_slots[i] == hc->unit_slot) {
                if (sh_kit_cheb_dist(u, &b->units[hc->unit_slot]) <= 1) {
                    double prob = sh_kit_talent_bb(u, 1, "prob", 0.80);
                    if (sh_rng_chance(&b->rng, prob) && aux->ai[1] < aux->ai[2]) aux->ai[1]++;
                }
                break;
            }
        }
    }
}

static bool kit_char_4072_ironmn(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opb_sel_skill(ctx, "skchr_ironmn_1", "skchr_ironmn_2", "skchr_ironmn_3", 3);
    OpbUnitAux *aux = opb_aux_init(b, u);
    int32_t cap = (int32_t)floor(sh_kit_talent_bb(u, 0, "cnt", 3.0) + sh_kit_trait_bb(u, "cnt", 0.0));
    if (aux) { aux->ai[0] = sel; aux->ai[1] = cap; aux->ai[2] = cap; }

    opb_hook(ctx, SH_HOOK_TICK, ironmn_on_tick, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_DEATH, ironmn_on_death, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 30.0), opb_init_sp(u, 15.0), opb_dur(u, 17.0), NULL,
            ironmn_s1_start, ironmn_s1_end, NULL, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.80);
        sb.def_pct = sh_kit_bb(u, "def", 0.60);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 40.0), opb_init_sp(u, 20.0), opb_dur(u, 30.0), &sb,
            ironmn_s2_start, ironmn_s2_end, ironmn_s2_tick, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.80);
        sb.aspd = sh_kit_bb(u, "attack_speed", 40.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 40.0), opb_init_sp(u, 20.0), opb_dur(u, 30.0), &sb,
            ironmn_s3_start, NULL, NULL, NULL);
    }
    return true;
}

/* =========================================================================
 * Operator 6: char_1034_jesca2 (涤火杰西卡 — Sentinel Defender)
 * ========================================================================= */

static void jesca2_spawn_shield(ShKitRuntime *rt, ShBattle *b, ShUnit *u, OpbUnitAux *aux) {
    if (!rt || !b || !u || !aux || !sh_kit_unit_up(u)) return;
    if (!opb_is_synthetic_arena(rt, u->slot)) return;
    if (aux->tok_count > 0 && opb_valid_slot(b, aux->tok_slots[0]) && sh_kit_unit_up(&b->units[aux->tok_slots[0]])) return;
    if (b->time < aux->af[0] - 1e-9) return;
    int32_t dr = 0, dc = 1;
    sh_dir_vec((ShDir)u->dir, &dr, &dc);
    int32_t r = u->tile_r + dr, c = u->tile_c + dc;
    if (!sh_grid_in_bounds(r, c) || b->occ[r * SH_COLS + c] >= 0) {
        if (!sh_kit_free_tile_around(b, u, false, true, &r, &c)) return;
    }
    ShTokenSpec sp;
    sh_token_spec_init(&sp, SH_TOK_SUMMON_MELEE);
    sp.ground = true;
    sp.leaves_with_owner = true;
    sp.life_sec = aux->ab[4] ? 60.0 : 50.0;
    sp.base.max_hp = 3500.0;
    sp.base.def = 600.0;
    sp.base.block_cnt = 2.0;
    sp.base.taunt_level = 1.0;
    sp.profile.no_attack = true;
    int32_t tslot = sh_kit_spawn_token(rt, u->slot, "token_10032_jesca2_jckshd", r, c, (ShDir)u->dir, &sp);
    if (tslot >= 0) {
        aux->tok_slots[0] = tslot;
        aux->tok_count = 1;
        aux->ab[2] = false; /* s1 ext not applied */
        aux->af[1] = 0.0;   /* respawn cut */
        ShKitBuffSpec sb = {0};
        sb.flags = SH_FLAG_NO_HEAL;
        sb.taunt = 1.0;
        sb.persist = true;
        sh_kit_add_buff(b, tslot, u->slot, "jesca2:shield:abnormal", &sb);
        if (opb_adj4(&b->units[tslot], u)) {
            ShDir nd = sh_dir_from_delta((double)(r - u->tile_r), (double)(c - u->tile_c), (ShDir)u->dir);
            if (!aux->has_saved_dir) { aux->saved_dir = (ShDir)u->dir; aux->has_saved_dir = true; }
            u->dir = (uint8_t)nd;
            sh_unit_refresh_range(b, u);
            if (aux->ai[0] == 3 && sh_kit_skill_active(rt, u->slot)) aux->ab[0] = true; /* fire shell */
        }
    }
}

static void jesca2_fire_bomb(ShBattle *b, ShUnit *u) {
    int32_t fr = 0, fc = 1;
    sh_dir_vec((ShDir)u->dir, &fr, &fc);
    int32_t max_col = 3;
    if (u->ally_idx >= 0 && b->ally_ranges) {
        const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
        for (int32_t i = 0; i < ar->rel_range_count; i++) {
            if (ar->rel_range_rc[i * 2] == 0 && ar->rel_range_rc[i * 2 + 1] > max_col) {
                max_col = ar->rel_range_rc[i * 2 + 1];
            }
        }
    }
    OpbProj *p = opb_proj_alloc(b, OPB_PROJ_JESCA_BOMB, u->slot);
    p->x = u->x;
    p->y = u->y;
    p->tx = (double)(u->tile_c + fc * max_col);
    p->ty = (double)(u->tile_r + fr * max_col);
    p->speed = 5.0;
    p->radius = 0.5;
    p->blast_radius = sh_kit_bb(u, "attack@extrabomb.projectile_range", 1.7);
    p->atk = sh_unit_stats_fast(b, u)->atk;
    p->scale1 = sh_kit_bb(u, "attack@extrabomb.atk_scale", 2.5);
    p->param1 = sh_kit_bb(u, "attack@extrabomb.stun", 5.0);
    u->atk_cd = sh_unit_stats_fast(b, u)->interval;
}

static void jesca2_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    /* S2 range 2-5 is never extended by rangeExtend (e.g. SPT-Y) */
    sh_kit_remove_buff_tag(b, u->slot, "module:jesca2:range");
    opb_apply_range(b, u, OPB_GRID_JESCA2_S2, 7);
}

static void jesca2_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    opb_restore_range(b, u);
    double ext = sh_kit_trait_bb(u, "ability_range_forward_extend", 0.0);
    if (ext > 0.0) {
        ShKitBuffSpec rb = {0};
        rb.range_extend = ext;
        rb.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "module:jesca2:range", &rb);
    }
}

static void jesca2_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (!aux) return;
    bool has_sh = aux->tok_count > 0 && opb_valid_slot(b, aux->tok_slots[0]) &&
                  sh_kit_unit_up(&b->units[aux->tok_slots[0]]) && opb_adj4(&b->units[aux->tok_slots[0]], u);
    aux->ab[0] = has_sh;
}

static void jesca2_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux) aux->ab[0] = false;
}

static void jesca2_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    double dt = hc && hc->dt > 0.0 ? hc->dt : b->dt;

    if (sh_kit_unit_up(u)) {
        jesca2_spawn_shield(rt, b, u, aux);
        bool sh_beside = aux->tok_count > 0 && opb_valid_slot(b, aux->tok_slots[0]) &&
                         sh_kit_unit_up(&b->units[aux->tok_slots[0]]) && opb_adj4(&b->units[aux->tok_slots[0]], u);
        /* T1 DEF aura on self + unit behind her */
        if (sh_beside) {
            double d = sh_kit_talent_bb(u, 0, "def", 0.18);
            if (d > 0.0) {
                ShKitBuffSpec db = {0};
                db.def_pct = d;
                sh_kit_add_timed_buff(b, slot, slot, "talent:jesca2:def", 0.30, &db);
                int32_t fr = 0, fc = 1;
                sh_dir_vec((ShDir)u->dir, &fr, &fc);
                int32_t br = u->tile_r - fr, bc = u->tile_c - fc;
                if (sh_grid_in_bounds(br, bc)) {
                    int32_t occ = b->occ[br * SH_COLS + bc];
                    if (opb_valid_slot(b, occ) && b->units[occ].side == SH_SIDE_ALLY && b->units[occ].alive) {
                        sh_kit_add_timed_buff(b, occ, slot, "talent:jesca2:def", 0.30, &db);
                    }
                }
            }
            /* S1/S3 shield DEF buff */
            bool sk_on = sh_kit_skill_active(rt, slot);
            double sdef = 0.0;
            if (sk_on && aux->ai[0] == 1) sdef = sh_kit_bb(u, "def", 0.70);
            else if (sk_on && aux->ai[0] == 3) sdef = sh_kit_bb(u, "jesca2_s_3_token[def].def", 0.80);
            ShKitBuffSpec sb = {0};
            sb.def_pct = sdef;
            sh_kit_hold_buff(b, aux->tok_slots[0], slot, "skill:jesca2:shield", sdef > 0.0, &sb);
        }
        /* S3 pending shell fire */
        if (aux->ab[0] && aux->ai[0] == 3 && sh_kit_skill_active(rt, slot) &&
            opb_can_act(b, u) && !(sh_unit_stats_fast(b, u)->flags & SH_FLAG_DISARM)) {
            aux->ab[0] = false;
            jesca2_fire_bomb(b, u);
        }
    }

    /* Fly active Jesca2 S3 shells */
    for (int32_t i = 0; i < OPB_PROJ_CAP; i++) {
        OpbProj *p = &g_opb_proj[i];
        if (!p->active || p->kind != OPB_PROJ_JESCA_BOMB || p->battle != b || p->owner_slot != slot) continue;
        double dx = p->tx - p->x, dy = p->ty - p->y;
        double dist = sh_hypot_fast(dx, dy);
        double step = p->speed * dt;
        int32_t probe[4];
        bool hit = sh_kit_enemies_in_radius(b, slot, p->x, p->y, p->radius, true, false, false, probe, 4) > 0;
        if (!hit) {
            if (dist <= step) { p->x = p->tx; p->y = p->ty; hit = true; }
            else { p->x += (dx / dist) * step; p->y += (dy / dist) * step; }
            if (!hit && sh_kit_enemies_in_radius(b, slot, p->x, p->y, p->radius, true, false, false, probe, 4) > 0) hit = true;
        }
        if (hit) {
            int32_t foes[64];
            int32_t fn = sh_kit_enemies_in_radius(b, slot, p->x, p->y, p->blast_radius, true, false, false, foes, 64);
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 0.0);
            o.flat_amount = p->atk * p->scale1;
            o.is_skill = true;
            for (int32_t j = 0; j < fn; j++) {
                ShUnit *e = &b->units[foes[j]];
                double dealt = sh_kit_deal_damage(b, slot, e->slot, &o);
                if (dealt > 0.0 && e->alive && p->param1 > 0.0) {
                    sh_kit_apply_status(b, e->slot, slot, SH_STATUS_STUN, p->param1, 0.0);
                }
            }
            p->active = false;
        }
    }
}

static void jesca2_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || aux->tok_count <= 0 || hc->target_slot != aux->tok_slots[0]) return;
    if (!sh_kit_unit_up(u) || !opb_valid_slot(b, hc->target_slot) || !opb_adj4(&b->units[hc->target_slot], u)) return;
    double prob = sh_kit_talent_bb(u, 1, "prob", 0.50);
    double sp = sh_kit_talent_bb(u, 1, "sp", 1.0);
    if (prob > 0.0 && sh_rng_chance(&b->rng, prob)) {
        sh_kit_grant_sp(sh_kit_runtime_for_battle(b), slot, sp, SH_SP_REASON_GRANT);
        double cut = sh_kit_talent_bb(u, 1, "respawn_time", 0.0);
        double cut_max = sh_kit_talent_bb(u, 1, "respawn_time_max", 0.0);
        if (cut > 0.0 && cut_max > 0.0) {
            aux->af[1] = fmin(cut_max, aux->af[1] + fabs(cut));
        }
    }
}

static void jesca2_on_death(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || aux->tok_count <= 0 || hc->unit_slot != aux->tok_slots[0]) return;
    if (aux->has_saved_dir) {
        u->dir = (uint8_t)aux->saved_dir;
        aux->has_saved_dir = false;
        if (sh_kit_unit_up(u)) sh_unit_refresh_range(b, u);
    }
    aux->af[0] = b->time + fmax(0.0, 30.0 - aux->af[1]);
    aux->af[1] = 0.0;
}

static bool kit_char_1034_jesca2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opb_sel_skill(ctx, "skchr_jesca2_1", "skchr_jesca2_2", "skchr_jesca2_3", 3);
    OpbUnitAux *aux = opb_aux_init(b, u);
    if (aux) {
        aux->ai[0] = sel;
        aux->ab[4] = opb_has_mod(ctx, "uniequip_002_jesca2", 3);
    }

    if (opb_has_mod(ctx, "uniequip_002_jesca2", 1)) {
        sh_kit_register_reveal_aura(ctx->rt, u->slot, 0.25);
    }
    double ext = sh_kit_trait_bb(u, "ability_range_forward_extend", 0.0);
    if (ext > 0.0) {
        ShKitBuffSpec rb = {0};
        rb.range_extend = ext;
        rb.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "module:jesca2:range", &rb);
    }

    opb_hook(ctx, SH_HOOK_TICK, jesca2_on_tick, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_DAMAGED, jesca2_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_DEATH, jesca2_on_death, (void *)(intptr_t)u->slot, -10, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.50);
        sb.def_pct = sh_kit_bb(u, "def", 0.70);
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            opb_sp_cost(u, 45.0), opb_init_sp(u, 0.0), 0.0, &sb, NULL, NULL, NULL, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.80);
        sb.bat_pct = opb_skill_bat_mod(b, u, sh_kit_bb(u, "base_attack_time", -0.9));
        sb.dodge_phys = sh_kit_bb(u, "prob", 0.75);
        sb.dodge_arts = sb.dodge_phys;
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            opb_sp_cost(u, 30.0), opb_init_sp(u, 15.0), opb_dur(u, 15.0), &sb,
            jesca2_s2_start, jesca2_s2_end, NULL, NULL);
        if (sk) {
            sk->no_range_extend = true;
            opb_set_trigger_grid(sk, OPB_GRID_JESCA2_S2, 7);
        }
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.80);
        sb.def_pct = sh_kit_bb(u, "jesca2_s_3[def].def", 1.20);
        sb.bat_pct = opb_skill_bat_mod(b, u, sh_kit_bb(u, "base_attack_time", 0.6));
        sb.range_extend = sh_kit_bb(u, "ability_range_forward_extend", 1.0);
        int32_t ammo = (int32_t)floor(sh_kit_bb(u, "attack@trigger_time", 20.0));
        ShSkillRuntime *sk = sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            opb_sp_cost(u, 35.0), opb_init_sp(u, 20.0), ammo > 0 ? ammo : 20, &sb,
            jesca2_s3_start, jesca2_s3_end, NULL, NULL);
        opb_set_trigger_grid(sk, OPB_GRID_S1_ARM0, 4);
    }
    return true;
}

/* =========================================================================
 * Operator 7: char_4065_judge (斥罪 — Juggernaut Defender)
 * ========================================================================= */

static double judge_shield_scale(ShBattle *b, ShUnit *u) {
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux && aux->ai[0] == 2 && sh_kit_skill_active(rt, u->slot)) {
        return 1.0 + sh_kit_bb(u, "shield_scale", 1.0);
    }
    return 1.0;
}

static void judge_gain_barrier(ShBattle *b, ShUnit *u, double amount) {
    if (!sh_kit_unit_up(u) || amount <= 0.0) return;
    double cap = sh_unit_stats_fast(b, u)->max_hp * sh_kit_talent_bb(u, 0, "max_hp_ratio", 3.0);
    double have = opb_buff_shield(b, u, "talent:judge:barrier");
    if (!(cap > have + 1e-9)) return;
    double next = fmin(cap, have + amount);
    if (sh_kit_has_buff(b, u->slot, "talent:judge:barrier")) {
        opb_set_buff_shield(b, u, "talent:judge:barrier", next);
    } else {
        ShKitBuffSpec bs = {0};
        bs.shield = next;
        bs.keep_empty_shield = true;
        bs.visible = true;
        sh_kit_add_buff(b, u->slot, u->slot, "talent:judge:barrier", &bs);
    }
}

static void judge_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    bool charged = sk->max_charges > 1 && sk->charges >= sk->max_charges - 1;
    sk->charges = 0;
    sk->sp = 0.0;
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (aux) aux->ab[0] = charged;
    if (charged) {
        ShKitBuffSpec cb = {0};
        cb.atk_scale_mul = sh_kit_bb(u, "judge_s_1_enhance_checker.atk_scale", 1.3);
        sh_kit_add_buff(b, u->slot, u->slot, "skill:judge:charged", &cb);
    }
}

static void judge_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    int32_t tg[1];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, tg) > 0) {
        ShUnit *e = &b->units[tg[0]];
        /* Normal physical attack first (uses atk_scale_mul when charged) */
        ShKitDmgOpts po;
        sh_kit_dmg_opts_default(&po, SH_DMG_PHYS, 1.0);
        po.is_attack = true;
        po.is_skill = true;
        sh_kit_deal_damage(b, u->slot, e->slot, &po);
        if (e->alive && aux && aux->ab[0]) {
            double stun = sh_kit_bb(u, "stun", 3.0);
            if (stun > 0.0) sh_kit_apply_status(b, e->slot, u->slot, SH_STATUS_STUN, stun, 0.0);
        }
        if (e->alive) {
            double sc = sh_kit_bb(u, "atk_scale_2", 1.8);
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
            o.is_skill = true;
            sh_kit_deal_damage(b, u->slot, e->slot, &o);
        }
    }
    if (aux) aux->ab[0] = false;
    sh_kit_remove_buff_tag(b, u->slot, "skill:judge:charged");
}

static void judge_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux) aux->ab[0] = false;
    sh_kit_remove_buff_tag(b, u->slot, "skill:judge:charged");
}

static void judge_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    opb_save_profile(b, u);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) p->no_attack = true;
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (aux) aux->af[0] = 0.9;
    opb_hold_protect(b, u->slot, u->slot, sh_kit_bb(u, "damage_resistance", 0.30), fmax(0.05, sk->time_left));
}

static void judge_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)ud;
    opb_hold_protect(b, u->slot, u->slot, sh_kit_bb(u, "damage_resistance", 0.30), fmax(0.05, sk->time_left));
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    aux->af[0] -= dt;
    int32_t guard = 0;
    while (aux->af[0] <= 1e-9 && sh_kit_unit_up(u) && guard++ < 8) {
        aux->af[0] += 1.0;
        double sc = sh_kit_bb(u, "atk_scale", 1.2);
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
        o.is_skill = true;
        sh_kit_deal_in_range(b, u->slot, OPB_GRID_X4, 9, &o, false, true, 64, NULL);
    }
}

static void judge_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    opb_restore_profile(b, u);
    int32_t idx = sh_unit_find_buff(b, u, sh_key_hash("protect"));
    if (idx >= 0 && b->buff_pool[u->buff_ids[idx]].source_uid == u->slot) {
        sh_unit_remove_buff_idx(b, u, idx);
    }
}

static void judge_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    double hpr = sh_kit_bb(u, "hp_ratio", 2.0);
    judge_gain_barrier(b, u, sh_unit_stats_fast(b, u)->max_hp * hpr * judge_shield_scale(b, u));
}

static void judge_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux) {
        if (aux->ai[4] == u->deploy_seq) return;
        aux->ai[4] = u->deploy_seq;
    }
    double born = sh_kit_talent_bb(u, 0, "born_hp_ratio", 0.50);
    judge_gain_barrier(b, u, sh_unit_stats_fast(b, u)->max_hp * born * judge_shield_scale(b, u));
}

static void judge_on_kill(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opb_valid_slot(b, slot) || !opb_valid_slot(b, hc->target_slot)) return;
    if (b->units[hc->target_slot].side != SH_SIDE_ENEMY) return;
    ShUnit *u = &b->units[slot];
    double kr = sh_kit_talent_bb(u, 0, "kill_hp_ratio", 0.10);
    judge_gain_barrier(b, u, sh_unit_stats_fast(b, u)->max_hp * kr * judge_shield_scale(b, u));
}

static void judge_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->cancel || hc->target_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    /* UNY-X: damage from blocked enemies * damage_scale */
    double cut = sh_kit_trait_bb(u, "damage_scale", 1.0);
    if (cut != 1.0 && opb_valid_slot(b, hc->source_slot) && b->units[hc->source_slot].blocked_by == slot) {
        hc->mul *= cut;
    }
}

static void judge_on_hp_dmg(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->cancel || hc->target_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!u->alive || hc->dmg_type == SH_DMG_HEAL || hc->dmg_type == SH_DMG_ELEMENTAL) return;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    double bar = opb_buff_shield(b, u, "talent:judge:barrier");
    /* Track hit for hurt-SP forwarding if barrier absorbs 100% of damage */
    if (aux && bar > 1e-9 && hc->amount > 0.0) {
        aux->ai[3]++;
    }
    /* T2 Thorns: reflect arts to enemy source on any enemy damage while barrier > 0 */
    double sc = sh_kit_talent_bb(u, 1, "atk_scale", 0.50);
    if (sc > 0.0 && bar > 1e-9 && opb_valid_slot(b, hc->source_slot)) {
        ShUnit *src = &b->units[hc->source_slot];
        if (src->side == SH_SIDE_ENEMY && src->alive) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
            o.bypass_dodge = true;
            o.ignore_select = true;
            sh_kit_deal_damage(b, slot, src->slot, &o);
        }
    }
}

static void judge_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->target_slot != slot || !opb_valid_slot(b, slot)) return;
    OpbUnitAux *aux = opb_aux_get(b, &b->units[slot], false);
    if (aux && aux->ai[3] > 0) aux->ai[3]--;
}

static void judge_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    /* Forward hurt SP for enemy hits fully absorbed by barrier (where rt_on_damaged did not run) */
    if (aux->ai[3] > 0 && sh_kit_unit_up(u)) {
        int32_t n = aux->ai[3];
        aux->ai[3] = 0;
        ShSkillRuntime *sk = sh_kit_skill_rt(sh_kit_runtime_for_battle(b), slot);
        if (sk) {
            for (int32_t i = 0; i < n; i++) sh_skill_rt_on_hit_taken(sk, b, u);
        }
    } else if (!sh_kit_unit_up(u)) {
        aux->ai[3] = 0;
    }
    /* S1 full 2nd charge resets atk_cd */
    if (aux->ai[0] == 1) {
        ShSkillRuntime *sk = sh_kit_skill_rt(sh_kit_runtime_for_battle(b), slot);
        bool full = sk && sh_kit_unit_up(u) && sk->max_charges > 1 && sk->charges >= sk->max_charges;
        if (full && !aux->ab[1]) u->atk_cd = 0.0;
        aux->ab[1] = full;
    }
    /* UNY-Y alone buff */
    double ma = sh_kit_trait_bb(u, "atk", 0.0);
    double md = sh_kit_trait_bb(u, "def", 0.0);
    if (ma != 0.0 || md != 0.0) {
        bool alone = sh_kit_unit_lonely(b, u, true);
        ShKitBuffSpec bs = {0};
        bs.atk_pct = ma;
        bs.def_pct = md;
        sh_kit_hold_buff(b, slot, slot, "trait:judge:alone", sh_kit_unit_up(u) && alone, &bs);
    }
}

static bool kit_char_4065_judge(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opb_sel_skill(ctx, "skchr_judge_1", "skchr_judge_2", "skchr_judge_3", 3);
    OpbUnitAux *aux = opb_aux_init(b, u);
    if (aux) { aux->ai[0] = sel; aux->ai[4] = -1; }

    /* Juggernaut noHeal trait */
    ShKitBuffSpec nh = {0};
    nh.flags = SH_FLAG_NO_HEAL;
    nh.persist = true;
    sh_kit_add_buff(b, u->slot, u->slot, "trait:judge:noHeal", &nh);

    /* Initial barrier if already deployed (deduplicated against judge_on_deploy via deploy_seq) */
    if (sh_kit_unit_up(u)) {
        if (aux) aux->ai[4] = u->deploy_seq;
        double born = sh_kit_talent_bb(u, 0, "born_hp_ratio", 0.50);
        judge_gain_barrier(b, u, sh_unit_stats_fast(b, u)->max_hp * born * judge_shield_scale(b, u));
    }

    opb_hook(ctx, SH_HOOK_DEPLOY, judge_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_KILL, judge_on_kill, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_HIT, judge_on_hit, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_HP_DAMAGE, judge_on_hp_dmg, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_DAMAGED, judge_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_TICK, judge_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        /* Overcharge (maxChargeTime = 2): preserve real max_charges from data instead of clamping to 1 */
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 5.0), opb_init_sp(u, 0.0), opb_max_charges(u, 2),
            true, judge_s1_start, judge_s1_end, judge_s1_atk, NULL);
    } else if (sel == 2) {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 30.0), opb_init_sp(u, 15.0), opb_dur(u, 15.0), NULL,
            judge_s2_start, judge_s2_end, judge_s2_tick, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 2.50);
        sb.bat_pct = opb_skill_bat_mod(b, u, sh_kit_bb(u, "base_attack_time", 0.9));
        sb.taunt = sh_kit_bb(u, "taunt_level", 1.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_HIT,
            opb_sp_cost(u, 20.0), opb_init_sp(u, 10.0), opb_dur(u, 30.0), &sb,
            judge_s3_start, NULL, NULL, NULL);
    }
    return true;
}

/* =========================================================================
 * Operator 8: char_003_kalts (凯尔希 — Physician Medic + Mon3tr)
 * ========================================================================= */

static void kalts_mon3tr_rattle(ShBattle *b, int32_t mslot, ShUnit *owner) {
    if (!opb_valid_slot(b, mslot)) return;
    double val = sh_kit_talent_bb(owner, 1, "value", 1400.0);
    double stun = sh_kit_talent_bb(owner, 1, "stun", 3.5);
    int32_t foes[64];
    int32_t n = sh_kit_enemies_in_range(b, mslot, OPB_GRID_X4, 9, true, false, false, foes, 64);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_TRUE, 0.0);
    o.flat_amount = val;
    o.is_splash = true;
    o.bypass_dodge = true;
    for (int32_t i = 0; i < n; i++) {
        ShUnit *e = &b->units[foes[i]];
        if (!e->alive) continue;
        sh_kit_deal_damage(b, mslot, e->slot, &o);
        if (e->alive && stun > 0.0) sh_kit_apply_status(b, e->slot, mslot, SH_STATUS_STUN, stun, 0.0);
    }
}

static void kalts_bind_placed_mon3tr(ShBattle *b, ShUnit *u, OpbUnitAux *aux) {
    if (!b || !u || !aux) return;
    if (aux->tok_count > 0 && opb_valid_slot(b, aux->tok_slots[0]) &&
        b->units[aux->tok_slots[0]].kind == SH_KIND_TOKEN &&
        b->units[aux->tok_slots[0]].owner_slot == u->slot) {
        return;
    }
    for (int32_t i = 0; i < b->unit_count; i++) {
        ShUnit *t = &b->units[i];
        if (t->side == SH_SIDE_ALLY && t->kind == SH_KIND_TOKEN && t->owner_slot == u->slot) {
            aux->tok_slots[0] = i;
            aux->tok_count = 1;
            if (!sh_kit_has_buff(b, i, "kalts:mon3tr:abnormal")) {
                ShKitBuffSpec nh = {0};
                nh.flags = SH_FLAG_NO_HEAL;
                nh.persist = true;
                sh_kit_add_buff(b, i, u->slot, "kalts:mon3tr:abnormal", &nh);
            }
            return;
        }
    }
}

static void kalts_on_before_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->cancel || hc->source_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!sh_kit_unit_up(u)) return;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    bool no_mod = !aux || aux->ai[1] == 0;
    int32_t best = -1;
    double best_r = 2.0;
    int32_t best_seq = 0x7fffffff;

    for (int32_t i = 0; i < b->unit_count; i++) {
        ShUnit *a = &b->units[i];
        if (!sh_kit_unit_up(a) || a->side != SH_SIDE_ALLY) continue;
        bool is_self = (i == slot);
        bool is_mon3tr = (a->kind == SH_KIND_TOKEN && a->owner_slot == slot);
        bool is_op_mon3tr = false;
        if (!is_self && !is_mon3tr && no_mod && a->kind == SH_KIND_OP && rt) {
            const ShOpKitState *ast = sh_kit_state(rt, i);
            if (ast && strcmp(ast->char_id, "char_4179_monstr") == 0) is_op_mon3tr = true;
        }
        if (!is_self && !is_mon3tr && !is_op_mon3tr) continue;
        if (!opb_tile_in_unit_range(b, u, a->tile_r, a->tile_c)) continue;
        const ShUnitStats *as = sh_unit_stats_fast(b, a);
        if (!is_mon3tr && (as->flags & (SH_FLAG_NO_HEAL | SH_FLAG_HEAL_FREE))) continue;
        if (!(a->hp < as->max_hp - 1e-6)) continue;
        double r = as->max_hp > 0.0 ? (a->hp / as->max_hp) : 1.0;
        bool better = false;
        if (best < 0 || r < best_r - 1e-9) better = true;
        else if (fabs(r - best_r) <= 1e-9) {
            if (is_self && best != slot) better = true;
            else if (best != slot && a->deploy_seq < best_seq) better = true;
        }
        if (better) { best = i; best_r = r; best_seq = a->deploy_seq; }
    }
    if (best >= 0 && best != hc->target_slot) {
        double amt = sh_unit_stats_fast(b, u)->atk;
        bool ign = (b->units[best].kind == SH_KIND_TOKEN && b->units[best].owner_slot == slot);
        sh_kit_heal(b, slot, best, amt, false, 0.0, ign);
        u->last_attack_at = b->time;
        u->stat_attacks++;
        hc->cancel = true;
    }
}

static void kalts_spawn_mon3tr(ShKitRuntime *rt, ShBattle *b, ShUnit *u, OpbUnitAux *aux) {
    if (!rt || !b || !u || !aux || !sh_kit_unit_up(u)) return;
    kalts_bind_placed_mon3tr(b, u, aux);
    if (!opb_is_synthetic_arena(rt, u->slot)) return;
    if (aux->tok_count > 0 && opb_valid_slot(b, aux->tok_slots[0]) && sh_kit_unit_up(&b->units[aux->tok_slots[0]])) return;
    if (b->time < aux->af[0] - 1e-9) return;
    int32_t r = 0, c = 0;
    if (!sh_kit_free_tile_around(b, u, false, true, &r, &c)) return;
    ShTokenSpec sp;
    sh_token_spec_init(&sp, SH_TOK_SUMMON_MELEE);
    sp.ground = true;
    sp.leaves_with_owner = true;
    sp.base.max_hp = 5400.0;
    sp.base.atk = 1400.0;
    sp.base.def = 400.0;
    sp.base.block_cnt = 3.0;
    sp.base.bat = 2.0;
    sp.base.aspd = 100.0;
    sp.profile.dmg_type = SH_DMG_PHYS;
    sp.profile.max_targets = 1;
    sp.profile.dmg_mul = 1.0;
    int32_t mslot = sh_kit_spawn_token(rt, u->slot, "token_10002_kalts_mon3tr", r, c, (ShDir)u->dir, &sp);
    if (mslot >= 0) {
        aux->tok_slots[0] = mslot;
        aux->tok_count = 1;
        aux->ab[0] = false; /* PHY-X halfDone */
        aux->ab[1] = false; /* s3NoKill */
        ShKitBuffSpec nh = {0};
        nh.flags = SH_FLAG_NO_HEAL;
        nh.persist = true;
        sh_kit_add_buff(b, mslot, u->slot, "kalts:mon3tr:abnormal", &nh);
    }
}

static void kalts_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (aux) aux->ab[2] = true; /* phys block active */
}

static void kalts_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux) aux->ab[2] = false;
}

static void kalts_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || aux->tok_count <= 0 || !opb_valid_slot(b, aux->tok_slots[0]) || !sh_kit_unit_up(&b->units[aux->tok_slots[0]])) {
        sh_skill_rt_end(sk, b, u, SH_SK_END_WITHDRAWN);
        return;
    }
    ShUnit *m = &b->units[aux->tok_slots[0]];
    ShAttackProfile *mp = opb_profile_mut(b, m);
    if (mp) mp->max_targets = 3;
}

static void kalts_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux && aux->tok_count > 0 && opb_valid_slot(b, aux->tok_slots[0])) {
        ShAttackProfile *mp = opb_profile_mut(b, &b->units[aux->tok_slots[0]]);
        if (mp) mp->max_targets = 1;
    }
}

static void kalts_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || aux->tok_count <= 0 || !opb_valid_slot(b, aux->tok_slots[0]) || !sh_kit_unit_up(&b->units[aux->tok_slots[0]])) {
        sh_skill_rt_end(sk, b, u, SH_SK_END_WITHDRAWN);
        return;
    }
    aux->ab[1] = true; /* s3NoKill */
    ShUnit *m = &b->units[aux->tok_slots[0]];
    ShAttackProfile *mp = opb_profile_mut(b, m);
    if (mp) mp->dmg_type = SH_DMG_TRUE;
}

static void kalts_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || aux->tok_count <= 0 || !opb_valid_slot(b, aux->tok_slots[0])) return;
    ShUnit *m = &b->units[aux->tok_slots[0]];
    ShAttackProfile *mp = opb_profile_mut(b, m);
    if (mp) mp->dmg_type = SH_DMG_PHYS;
    if (r == SH_SK_END_DURATION && sh_kit_unit_up(m) && aux->ab[1]) {
        aux->ab[1] = false;
        double hpr = sh_kit_bb(u, "attack@hp_ratio", 0.50);
        sh_deal_hp_lose(b, m->slot, m->slot, sh_unit_stats_fast(b, m)->max_hp * hpr);
    }
}

static void kalts_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || !sh_kit_unit_up(u)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);

    kalts_spawn_mon3tr(rt, b, u, aux);

    bool m_up = aux->tok_count > 0 && opb_valid_slot(b, aux->tok_slots[0]) && sh_kit_unit_up(&b->units[aux->tok_slots[0]]);
    int32_t sel = aux->ai[0];
    /* Binding check for S2/S3 */
    if (sel == 2 || sel == 3) {
        ShSkillRuntime *sk = sh_kit_skill_rt(rt, slot);
        if (!m_up) {
            if (sk) {
                if (sk->active) sh_skill_rt_end(sk, b, u, SH_SK_END_WITHDRAWN);
                sk->sp = 0.0;
                sk->charges = 0;
            }
            ShKitBuffSpec bb = {0};
            bb.flags = SH_FLAG_NO_SP;
            sh_kit_hold_buff(b, slot, slot, "kalts:binding", true, &bb);
        } else {
            sh_kit_remove_buff_tag(b, slot, "kalts:binding");
        }
    }

    if (!m_up) return;
    ShUnit *m = &b->units[aux->tok_slots[0]];
    bool in_range = opb_tile_in_unit_range(b, u, m->tile_r, m->tile_c);

    /* Outside Kal'tsit range => DEF * 0 (simulate via huge flat reduction or def_mul) */
    ShKitBuffSpec dz = {0};
    dz.def_flat = -10000.0;
    sh_kit_hold_buff(b, m->slot, slot, "kalts:mon3tr:defZero", !in_range, &dz);

    /* PHY-Y stage 3: inside range ASPD + DEF */
    double t_as = sh_kit_talent_bb(u, 0, "attack_speed", 0.0);
    double t_df = sh_kit_talent_bb(u, 0, "def", 0.0);
    if (t_as > 0.0 || t_df > 0.0) {
        ShKitBuffSpec nr = {0};
        nr.aspd = t_as;
        nr.def_pct = t_df;
        sh_kit_hold_buff(b, m->slot, slot, "kalts:mon3tr:near", in_range, &nr);
    }

    /* Skill buffs on Mon3tr */
    bool sk_on = sh_kit_skill_active(rt, slot);
    ShKitBuffSpec s1m = {0};
    s1m.def_pct = sh_kit_bb(u, "attack@def", 1.50);
    sh_kit_hold_buff(b, m->slot, slot, "kalts:s1:mon3tr", sk_on && sel == 1, &s1m);

    ShKitBuffSpec s2m = {0};
    s2m.atk_pct = sh_kit_bb(u, "attack@atk", 0.90);
    sh_kit_hold_buff(b, m->slot, slot, "kalts:s2:mon3tr", sk_on && sel == 2, &s2m);

    if (sk_on && sel == 3) {
        ShSkillRuntime *sk = sh_kit_skill_rt(rt, slot);
        double dur = (sk && sk->duration > 0.0) ? sk->duration : 18.0;
        double steps = floor(b->time - (sk ? sk->last_start_at : b->time) + 1e-9);
        double frac = 1.0 - steps / dur;
        if (frac < 0.0) frac = 0.0;
        ShKitBuffSpec s3m = {0};
        s3m.atk_pct = sh_kit_bb(u, "attack@atk", 2.60) * frac;
        s3m.def_pct = sh_kit_bb(u, "attack@def", 2.00);
        sh_kit_add_buff(b, m->slot, slot, "kalts:s3:mon3tr", &s3m);
    } else {
        sh_kit_remove_buff_tag(b, m->slot, "kalts:s3:mon3tr");
    }

    /* Heal priority: heal injured Mon3tr through noHeal when Kal'tsit attacks */
    if (in_range && m->hp < sh_unit_stats_fast(b, m)->max_hp - 1e-6 && u->atk_cd <= 0.0 && opb_can_act(b, u)) {
        if (opb_hp_ratio(b, m) < opb_hp_ratio(b, u)) {
            double amt = sh_unit_stats_fast(b, u)->atk;
            sh_kit_heal(b, slot, m->slot, amt, false, 0.0, true);
            u->atk_cd = sh_unit_stats_fast(b, u)->interval;
        }
    }
}

static void kalts_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->target_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux && aux->ab[2] && hc->dmg_type == SH_DMG_PHYS) {
        double prob = sh_kit_bb(u, "prob", 0.50);
        if (prob > 0.0 && sh_rng_chance(&b->rng, prob)) hc->cancel = true;
    }
}

static void kalts_on_heal(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opb_valid_slot(b, slot) || !opb_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *t = &b->units[hc->target_slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    double hs = sh_kit_trait_bb(u, "heal_scale", 1.0);
    if (hs != 1.0) {
        if (aux->ai[1] == 1 && opb_hp_ratio(b, t) <= sh_kit_trait_bb(u, "hp_ratio", 0.5) + 1e-9) hc->amount *= hs;
        else if (aux->ai[1] == 2 && t->ground) hc->amount *= hs;
    }
}

static void kalts_on_kill(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opb_valid_slot(b, slot)) return;
    OpbUnitAux *aux = opb_aux_get(b, &b->units[slot], false);
    if (aux && aux->tok_count > 0 && hc->source_slot == aux->tok_slots[0]) aux->ab[1] = false;
}

static void kalts_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || aux->tok_count <= 0 || hc->target_slot != aux->tok_slots[0]) return;
    ShUnit *m = &b->units[hc->target_slot];
    double half_at = sh_kit_talent_bb(u, 1, "hp_ratio", 0.0);
    if (half_at > 0.0 && !aux->ab[0] && m->alive && opb_hp_ratio(b, m) <= half_at + 1e-9) {
        aux->ab[0] = true;
        kalts_mon3tr_rattle(b, m->slot, u);
    }
}

static void kalts_on_death(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || aux->tok_count <= 0) return;
    if (hc->unit_slot == aux->tok_slots[0]) {
        kalts_mon3tr_rattle(b, hc->unit_slot, u);
        aux->af[0] = b->time + 25.0;
    }
}

static bool kit_char_003_kalts(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opb_sel_skill(ctx, "skchr_kalts_1", "skchr_kalts_2", "skchr_kalts_3", 3);
    OpbUnitAux *aux = opb_aux_init(b, u);
    if (aux) {
        aux->ai[0] = sel;
        if (opb_has_mod(ctx, "uniequip_002_kalts", 1)) aux->ai[1] = 1;
        else if (opb_has_mod(ctx, "uniequip_003_kalts", 1)) aux->ai[1] = 2;
        else if (opb_has_mod(ctx, "uniequip_004_kalts", 1)) aux->ai[1] = 3;
        kalts_bind_placed_mon3tr(b, u, aux);
    }
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) { p->is_heal = true; p->dmg_type = SH_DMG_HEAL; }

    opb_hook(ctx, SH_HOOK_BEFORE_ATTACK, kalts_on_before_attack, (void *)(intptr_t)u->slot, 10, false);
    opb_hook(ctx, SH_HOOK_TICK, kalts_on_tick, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_HIT, kalts_on_hit, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_HEAL, kalts_on_heal, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_KILL, kalts_on_kill, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_DAMAGED, kalts_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_DEATH, kalts_on_death, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.def_pct = sh_kit_bb(u, "def", 1.50);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
            opb_sp_cost(u, 25.0), opb_init_sp(u, 10.0), opb_dur(u, 40.0), &sb,
            kalts_s1_start, kalts_s1_end, NULL, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.aspd = sh_kit_bb(u, "attack_speed", 100.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 10.0), opb_init_sp(u, 5.0), opb_dur(u, 20.0), &sb,
            kalts_s2_start, kalts_s2_end, NULL, NULL);
    } else {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 15.0), opb_init_sp(u, 5.0), opb_dur(u, 18.0), NULL,
            kalts_s3_start, kalts_s3_end, NULL, NULL);
    }
    return true;
}

/* =========================================================================
 * Operator 9: char_1052_kalts2 (凯尔希·思衡托 — Watcher Medic)
 * ========================================================================= */

static bool opb_is_rhodes_op(const ShUnit *u) {
    const ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return false;
    return strstr(st->char_id, "closur") != NULL ||
           strstr(st->char_id, "amiya") != NULL ||
           strstr(st->char_id, "kalts") != NULL ||
           strstr(st->char_id, "monstr") != NULL ||
           strstr(st->char_id, "rosmon") != NULL ||
           strstr(st->char_id, "blaze") != NULL ||
           strstr(st->char_id, "huang") != NULL ||
           strstr(st->char_id, "ascln") != NULL ||
           strstr(st->char_id, "radian") != NULL ||
           strstr(st->char_id, "sharp") != NULL;
}

static void kalts2_enter_t2(ShBattle *b, ShUnit *u, ShUnit *a) {
    if (!sh_kit_has_buff(b, a->slot, "talent:kalts2:shield")) {
        sh_kit_add_barrier(b, a->slot, u->slot, "talent:kalts2:shield", 1, INFINITY, 0u);
    }
    double reg = sh_kit_talent_bb(u, 1, "hp_recovery_per_sec", 60.0);
    if (opb_is_rhodes_op(a)) reg *= sh_kit_talent_bb(u, 1, "rhodes_bonus", 1.0);
    double dur = sh_kit_talent_bb(u, 1, "buff_duration", 12.0);
    if (reg > 0.0 && dur > 0.0) {
        int32_t bidx = sh_unit_find_buff(b, a, sh_key_hash("talent:kalts2:regen"));
        if (bidx < 0 || b->buff_pool[a->buff_ids[bidx]].value <= reg + 1e-9 ||
            b->buff_pool[a->buff_ids[bidx]].source_uid == u->slot) {
            ShKitBuffSpec rb = {0};
            rb.hp_regen = reg;
            rb.value = reg;
            sh_kit_add_timed_buff(b, a->slot, u->slot, "talent:kalts2:regen", dur, &rb);
        }
    }
}

static void kalts2_s2_burst(ShBattle *b, ShUnit *u, ShUnit *target, double dmg_sc, double heal_sc, double slug) {
    if (!b || !sh_kit_unit_up(u) || !target || !target->alive) return;
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    double atk = sh_unit_stats_fast(b, u)->atk;
    double cx = target->x, cy = target->y;
    bool on_enemy = (target->side == SH_SIDE_ENEMY);
    int32_t foes[64];
    int32_t fn = 0;
    for (int32_t i = 0; i < b->enemy_count && fn < 64; i++) {
        int32_t es = b->enemy_slots[i];
        ShUnit *e = &b->units[es];
        if (!e->alive || !e->deployed || e->hidden) continue;
        if (sh_hypot_fast(e->x - cx, e->y - cy) <= 1.5 + 1e-9) foes[fn++] = es;
    }
    int32_t allies[32];
    int32_t an = sh_kit_allies_in_radius(b, u->slot, cx, cy, 1.5, false, false, allies, 32);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_TRUE, dmg_sc);
    o.is_attack = true;
    o.is_skill = true;
    if (aux) aux->ab[2] = true;
    if (on_enemy) {
        for (int32_t i = 0; i < fn; i++) {
            if (!b->units[foes[i]].alive) continue;
            sh_kit_deal_damage(b, u->slot, foes[i], &o);
            if (b->units[foes[i]].alive && slug > 0.0) sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_SLUGGISH, slug, 0.0);
        }
        for (int32_t i = 0; i < an; i++) sh_kit_heal(b, u->slot, allies[i], atk * heal_sc, false, 0.0, true);
    } else {
        for (int32_t i = 0; i < an; i++) sh_kit_heal(b, u->slot, allies[i], atk * heal_sc, false, 0.0, true);
        for (int32_t i = 0; i < fn; i++) {
            if (!b->units[foes[i]].alive) continue;
            sh_kit_deal_damage(b, u->slot, foes[i], &o);
        }
    }
    if (aux) aux->ab[2] = false;
}

static void kalts2_s2_launch(ShBattle *b, ShUnit *u, int32_t tslot) {
    if (!b || !sh_kit_unit_up(u) || !opb_valid_slot(b, tslot)) return;
    ShUnit *t = &b->units[tslot];
    OpbProj *p = opb_proj_alloc(b, OPB_PROJ_KALTS2_S2, u->slot);
    if (!p) return;
    p->target_slot = tslot;
    p->target_id = t->id;
    p->x = u->x;
    p->y = u->y;
    p->speed = 10.0;
    p->scale1 = sh_kit_bb(u, "attack@atk_scale", 1.8);
    p->scale2 = sh_kit_bb(u, "attack@heal_scale", 1.2);
    p->param1 = sh_kit_bb(u, "attack@sluggish", 1.5);
    p->flag1 = (t->side == SH_SIDE_ENEMY);
}

static void kalts2_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opb_save_profile(b, u);
    opb_apply_range(b, u, OPB_GRID_KALTS2_S2, 19);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) { p->is_heal = false; p->dmg_type = SH_DMG_TRUE; p->can_hit_fly = true; }
}

static void kalts2_s2_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t tg[1];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, tg) > 0) {
        kalts2_s2_launch(b, u, tg[0]);
        return;
    }
    int32_t allies[16];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, false, allies, 16);
    int32_t best = -1;
    double br = 2.0;
    for (int32_t i = 0; i < an; i++) {
        double r = opb_hp_ratio(b, &b->units[allies[i]]);
        if (r < 1.0 - 1e-6 && r < br) { br = r; best = allies[i]; }
    }
    if (best >= 0) kalts2_s2_launch(b, u, best);
}

static void kalts2_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || aux->ai[0] != 2 || aux->ab[2]) return;
    if (sh_kit_skill_active(sh_kit_runtime_for_battle(b), slot)) {
        /* S2 has hitsFn: () => 0; all damage is dealt by kalts2_s2_atk burst. */
        hc->cancel = true;
    }
}

static void kalts2_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opb_valid_slot(b, slot)) return;
    OpbUnitAux *aux = opb_aux_get(b, &b->units[slot], true);
    if (aux) aux->id_count = 0;
}

static void kalts2_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    opb_restore_range(b, u);
    opb_restore_profile(b, u);
}

static void kalts2_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opb_save_profile(b, u);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) p->max_targets = 2;
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (!aux) return;
    aux->ab[0] = false; /* landed */
    aux->ab[1] = false; /* flying */
    /* Spawn Tactical Anchor if none (synthetic arena only; in board play anchor is a placed hand piece) */
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    int32_t ar = 0, ac = 0;
    if (opb_is_synthetic_arena(rt, u->slot) &&
        (sh_kit_free_tile_around(b, u, true, false, &ar, &ac) || sh_kit_free_tile_around(b, u, false, true, &ar, &ac))) {
        ShTokenSpec sp;
        sh_token_spec_init(&sp, SH_TOK_INERT_MARKER);
        sp.untargetable = true;
        sp.base.max_hp = 1000.0;
        sp.profile.no_attack = true;
        int32_t aslot = sh_kit_spawn_token(rt, u->slot, "token_10068_kalts2_mtship", ar, ac, (ShDir)u->dir, &sp);
        if (aslot >= 0) {
            aux->tok_slots[0] = aslot;
            aux->tok_count = 1;
            /* Begin flight toward anchor */
            double dist = sh_hypot_fast((double)ac - u->x, (double)ar - u->y);
            aux->ab[1] = true;
            aux->af[0] = b->time;
            aux->af[1] = dist / 3.5;
            aux->af[2] = u->x;
            aux->af[3] = u->y;
            aux->af[4] = (double)ac;
            aux->af[5] = (double)ar;
            aux->ai[2] = ar;
            aux->ai[3] = ac;
            opb_release_blocked(b, u);
            u->hidden = true;
        }
    }
}

static void kalts2_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || !aux->ab[1]) return;
    sk->time_left += dt; /* paused during flight */
    double k = aux->af[1] > 1e-6 ? opb_clamp01((b->time - aux->af[0]) / aux->af[1]) : 1.0;
    double px = aux->af[2] + (aux->af[4] - aux->af[2]) * k;
    double py = aux->af[3] + (aux->af[5] - aux->af[3]) * k;
    int32_t allies[32];
    int32_t an = sh_kit_allies_in_radius(b, u->slot, px, py, 2.2, true, true, allies, 32);
    for (int32_t i = 0; i < an; i++) kalts2_enter_t2(b, u, &b->units[allies[i]]);
    if (k >= 1.0 - 1e-9) {
        aux->ab[1] = false;
        aux->ab[0] = true;
        u->hidden = false;
        if (aux->tok_count > 0 && opb_valid_slot(b, aux->tok_slots[0])) {
            sh_token_retreat(&sh_kit_runtime_for_battle(b)->tokens, b, aux->tok_slots[0], true);
        }
        opb_move_unit(b, u, aux->ai[2], aux->ai[3], (ShDir)u->dir);
    }
}

static void kalts2_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux) {
        if (aux->ab[1]) { aux->ab[1] = false; u->hidden = false; }
        if (aux->tok_count > 0 && opb_valid_slot(b, aux->tok_slots[0]) && b->units[aux->tok_slots[0]].alive) {
            sh_token_retreat(&sh_kit_runtime_for_battle(b)->tokens, b, aux->tok_slots[0], true);
        }
    }
    opb_restore_profile(b, u);
}

static void kalts2_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (!aux) return;
    double dt = hc && hc->dt > 0.0 ? hc->dt : b->dt;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);

    /* Step flying S2 医疗单元 orbs (10 tiles/s; fizzle if target dies in flight) */
    for (int32_t i = 0; i < OPB_PROJ_CAP; i++) {
        OpbProj *p = &g_opb_proj[i];
        if (!p->active || p->kind != OPB_PROJ_KALTS2_S2 || p->battle != b || p->owner_slot != slot) continue;
        if (!sh_kit_unit_up(u) || u->deploy_seq != p->deploy_seq ||
            !opb_valid_slot(b, p->target_slot) || b->units[p->target_slot].id != p->target_id ||
            !b->units[p->target_slot].alive) {
            p->active = false;
            continue;
        }
        ShUnit *tg = &b->units[p->target_slot];
        double dx = tg->x - p->x, dy = tg->y - p->y;
        double dist = sh_hypot_fast(dx, dy);
        double step = p->speed * dt;
        if (dist <= step + 1e-9) {
            p->active = false;
            kalts2_s2_burst(b, u, tg, p->scale1, p->scale2, p->param1);
        } else {
            p->x += (dx / dist) * step;
            p->y += (dy / dist) * step;
        }
    }

    if (!sh_kit_unit_up(u)) return;

    /* S2 HealAlly fallback when no enemy in range/blocked */
    if (aux->ai[0] == 2 && sh_kit_skill_active(rt, slot) && u->atk_cd <= 1e-9 &&
        opb_can_act(b, u) && !(sh_unit_stats_fast(b, u)->flags & SH_FLAG_DISARM)) {
        int32_t tg[1];
        if (sh_kit_pick_n_targets(b, slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, tg) <= 0) {
            int32_t allies[16];
            int32_t an = sh_kit_allies_in_range(b, slot, NULL, 0, false, false, allies, 16);
            int32_t best = -1;
            double br = 2.0;
            for (int32_t i = 0; i < an; i++) {
                double r = opb_hp_ratio(b, &b->units[allies[i]]);
                if (r < 1.0 - 1e-6 && r < br) { br = r; best = allies[i]; }
            }
            if (best >= 0) {
                kalts2_s2_launch(b, u, best);
                u->stat_attacks++;
                u->last_attack_at = b->time;
                double iv = sh_unit_stats_fast(b, u)->interval;
                if (iv > u->atk_cd) u->atk_cd = iv;
                sh_kit_consume_ammo(rt, slot);
            }
        }
    }

    /* T2 range entry check */
    int32_t allies[32];
    int32_t an = sh_kit_allies_in_range(b, slot, NULL, 0, true, true, allies, 32);
    int32_t new_ids[OPB_SEEN_CAP];
    int32_t new_cnt = 0;
    for (int32_t i = 0; i < an && new_cnt < OPB_SEEN_CAP; i++) {
        ShUnit *a = &b->units[allies[i]];
        new_ids[new_cnt++] = a->id;
        if (!opb_id_has(aux, a->id)) kalts2_enter_t2(b, u, a);
    }
    aux->id_count = new_cnt;
    for (int32_t i = 0; i < new_cnt; i++) aux->ids[i] = new_ids[i];

    /* S1 liftoff allies block_radius_scale aura */
    if (aux->ai[0] == 1 && sh_kit_skill_active(rt, slot)) {
        double brs = sh_kit_bb(u, "attack@block_radius_scale", 0.35);
        if (brs > 0.0) {
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t aslot = b->ally_slots[i];
                if (aslot == slot || !opb_valid_slot(b, aslot)) continue;
                ShUnit *a = &b->units[aslot];
                if (a->kind == SH_KIND_OP && sh_kit_unit_up(a) && (sh_unit_stats_fast(b, a)->flags & SH_FLAG_LIFTOFF)) {
                    ShKitBuffSpec bs = {0};
                    bs.block_radius_scale = brs;
                    sh_kit_add_timed_buff(b, aslot, slot, "skill:kalts2:blockRadius", 0.4, &bs);
                }
            }
        }
    }
}

static bool kit_char_1052_kalts2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opb_sel_skill(ctx, "skchr_kalts2_1", "skchr_kalts2_2", "skchr_kalts2_3", 2);
    OpbUnitAux *aux = opb_aux_init(b, u);
    if (aux) aux->ai[0] = sel;
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) { p->is_heal = true; p->dmg_type = SH_DMG_HEAL; }

    /* T1 Liftoff + blockFly + stats */
    ShKitBuffSpec t1 = {0};
    t1.hp_pct = sh_kit_talent_bb(u, 0, "max_hp", 0.30);
    t1.def_pct = sh_kit_talent_bb(u, 0, "def", 0.30);
    t1.block_cnt = sh_kit_talent_bb(u, 0, "block_cnt", 1.0);
    t1.block_radius_scale = sh_kit_talent_bb(u, 0, "block_radius_scale", 0.23);
    t1.flags = SH_FLAG_LIFTOFF | SH_FLAG_BLOCK_FLY;
    t1.persist = true;
    sh_kit_add_buff(b, u->slot, u->slot, "talent:kalts2:t1", &t1);

    opb_hook(ctx, SH_HOOK_DEPLOY, kalts2_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_HIT, kalts2_on_hit, (void *)(intptr_t)u->slot, 50, false);
    opb_hook(ctx, SH_HOOK_TICK, kalts2_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.60);
        sb.aspd = sh_kit_bb(u, "attack_speed", 40.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
            opb_sp_cost(u, 35.0), opb_init_sp(u, 15.0), opb_dur(u, 35.0), &sb, NULL, NULL, NULL, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.80);
        int32_t ammo = (int32_t)floor(sh_kit_bb(u, "attack@trigger_time", 10.0));
        ShSkillRuntime *sk = sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            opb_sp_cost(u, 25.0), opb_init_sp(u, 15.0), ammo > 0 ? ammo : 10, &sb,
            kalts2_s2_start, kalts2_s2_end, kalts2_s2_atk, NULL);
        opb_set_trigger_grid(sk, OPB_GRID_KALTS2_S2, 19);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.90);
        sb.bat_pct = opb_skill_bat_mod(b, u, sh_kit_bb(u, "base_attack_time", -1.55));
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 50.0), opb_init_sp(u, 25.0), opb_dur(u, 35.0), &sb,
            kalts2_s3_start, kalts2_s3_end, kalts2_s3_tick, NULL);
    }
    return true;
}

/* =========================================================================
 * Operator 10: char_1043_leizi2 (司霆惊蛰 — Liberator Guard)
 * ========================================================================= */

static void leizi2_strike_land(ShBattle *b, int32_t slot, int32_t key, bool accuse) {
    if (!opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!sh_kit_unit_up(u)) return;
    double sc = accuse ? sh_kit_talent_bb(u, 1, "atk_scale_t2", 1.0)
                       : sh_kit_talent_bb(u, 0, "atk_scale_t", 1.0);
    double trem = sh_kit_talent_bb(u, 1, "not_combat", 3.0);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
    o.is_talent = true;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t eslot = b->enemy_slots[i];
        if (!opb_valid_slot(b, eslot)) continue;
        ShUnit *e = &b->units[eslot];
        if (!e->alive || !sh_kit_can_target_enemy(b, u, e, true, false, false)) continue;
        int32_t ckeys[32];
        int32_t cn = sh_collider_keys(e, ckeys, 32);
        bool on_tile = false;
        for (int32_t ci = 0; ci < cn; ci++) {
            if (ckeys[ci] == key) { on_tile = true; break; }
        }
        if (on_tile) {
            sh_kit_deal_damage(b, slot, eslot, &o);
            if (accuse && e->alive && trem > 0.0) sh_kit_apply_status(b, eslot, slot, SH_STATUS_TREMBLE, trem, 0.0);
        }
    }
}

static void leizi2_cast_tile(ShBattle *b, int32_t slot, int32_t key, bool accuse, double delay) {
    if (!opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!sh_kit_unit_up(u)) return;
    /* S2 stack on lightning cast (when cast fires, i.e., after ring delay; if delay==0 stack now) */
    if (delay <= 1e-9) {
        ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
        OpbUnitAux *aux = opb_aux_get(b, u, false);
        if (aux && aux->ai[0] == 2 && sh_kit_skill_active(rt, slot)) {
            double tatk = sh_kit_bb(u, "thunder_atk", 0.04);
            int32_t cap = (int32_t)floor(sh_kit_bb(u, "thunder_max_stack_cnt", 25.0));
            if (tatk > 0.0) {
                ShKitBuffSpec sb = {0};
                sb.atk_pct = tatk;
                sb.stacks = 1;
                sb.max_stacks = cap > 1 ? cap : 25;
                sb.refresh = SH_REFRESH_STACK;
                sh_kit_add_buff(b, slot, slot, "skill:leizi2:thunderAtk", &sb);
            }
        }
    }
    OpbProj *p = opb_proj_alloc(b, OPB_PROJ_LEIZI_STRIKE, slot);
    p->iparam1 = key;
    p->flag1 = accuse;
    p->flag2 = (delay <= 1e-9); /* true = cast already counted for S2 stack */
    p->wait = delay > 0.0 ? delay : 0.0;
    p->life = 0.15; /* STRIKE_DELAY */
}

static void leizi2_s1_strike_cb(ShBattle *b, uint32_t sid, int32_t fc, void *ud) {
    (void)sid; (void)fc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!opb_valid_slot(b, slot) || !sh_kit_unit_up(&b->units[slot])) return;
    ShUnit *u = &b->units[slot];
    double sc = sh_kit_bb(u, "attack@atk_scale_s1", 2.2);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
    o.is_skill = true;
    sh_kit_deal_in_range(b, slot, OPB_GRID_S1_ARM0, 4, &o, false, true, 64, NULL);
    sh_kit_deal_in_range(b, slot, OPB_GRID_S1_ARM1, 4, &o, false, true, 64, NULL);
    sh_kit_deal_in_range(b, slot, OPB_GRID_S1_ARM2, 4, &o, false, true, 64, NULL);
}

static void leizi2_t2_accuse(ShBattle *b, ShUnit *u) {
    if (u->ally_idx < 0 || !b->ally_ranges) return;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    double gap = (aux && aux->ai[0] == 1) ? 0.07 : 0.25;
    const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    const ShGrid *g = sh_battle_grid_ro(b);
    for (int32_t i = 0; i < ar->range_key_count; i++) {
        int32_t k = (int32_t)ar->range_keys[i];
        int32_t r = k / SH_COLS, c = k % SH_COLS;
        if (g && sh_grid_in_rect(g, r, c) && g->tiles[k].height == SH_HEIGHT_LOW) {
            int32_t dr = r - u->tile_r; if (dr < 0) dr = -dr;
            int32_t dc = c - u->tile_c; if (dc < 0) dc = -dc;
            leizi2_cast_tile(b, u->slot, k, true, (double)(dr + dc) * gap);
        }
    }
}

static int32_t leizi2_compute_flood_grid(const ShBattle *b, const ShUnit *u, int32_t *out_rel) {
    const ShGrid *g = sh_battle_grid_ro(b);
    int32_t rcnt = 0;
    int32_t qr[64], qc[64], qd[64];
    bool vis[SH_TILES];
    memset(vis, 0, sizeof(vis));
    int32_t qh = 0, qt = 0;
    qr[qt] = u->tile_r; qc[qt] = u->tile_c; qd[qt] = 0; qt++;
    if (u->tile_r >= 0 && u->tile_r < SH_ROWS && u->tile_c >= 0 && u->tile_c < SH_COLS) {
        vis[u->tile_r * SH_COLS + u->tile_c] = true;
    }
    static const int32_t d4[4][2] = {{1,0},{0,1},{-1,0},{0,-1}};
    while (qh < qt && rcnt < SH_MAX_RANGE_CELLS) {
        int32_t cr = qr[qh], cc = qc[qh], cd = qd[qh]; qh++;
        int32_t lr = 0, lc = 0;
        sh_to_local(cr - u->tile_r, cc - u->tile_c, (ShDir)u->dir, &lr, &lc);
        out_rel[rcnt * 2] = lr;
        out_rel[rcnt * 2 + 1] = lc;
        rcnt++;
        if (cd >= 3) continue;
        for (int32_t d = 0; d < 4; d++) {
            int32_t nr = cr + d4[d][0], nc = cc + d4[d][1];
            if (!g || !sh_grid_in_rect(g, nr, nc)) continue;
            int32_t nk = nr * SH_COLS + nc;
            if (vis[nk] || g->tiles[nk].height != SH_HEIGHT_LOW) continue;
            vis[nk] = true;
            if (qt < 64) { qr[qt] = nr; qc[qt] = nc; qd[qt] = cd + 1; qt++; }
        }
    }
    return rcnt;
}

static void leizi2_sync_s2_trig(ShBattle *b, ShUnit *u) {
    ShSkillRuntime *sk = sh_kit_skill_rt(sh_kit_runtime_for_battle(b), u->slot);
    if (!sk) return;
    int32_t rel[SH_MAX_RANGE_CELLS * 2];
    int32_t rcnt = leizi2_compute_flood_grid(b, u, rel);
    if (rcnt > 0 && u->ally_idx >= 0 && b->ally_ranges) {
        const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
        if (ar->range_key_count <= 0) {
            sk->trigger = SH_TRIG_SEARCH;
            sk->has_range_override = false;
            sk->range_override_count = 0;
            return;
        }
        int32_t fkeys[SH_MAX_RANGE_CELLS];
        int32_t fk = sh_absolute_range_keys(rel, rcnt, u->tile_r, u->tile_c, (ShDir)u->dir, 0, fkeys, SH_MAX_RANGE_CELLS);
        bool contains_all = (fk > ar->range_key_count);
        for (int32_t i = 0; contains_all && i < ar->range_key_count; i++) {
            bool found = false;
            for (int32_t j = 0; j < fk; j++) {
                if (fkeys[j] == (int32_t)ar->range_keys[i]) { found = true; break; }
            }
            if (!found) contains_all = false;
        }
        if (contains_all) {
            sk->trigger = SH_TRIG_CUSTOM_RANGE;
            opb_set_trigger_grid(sk, rel, rcnt);
        } else {
            sk->trigger = SH_TRIG_SEARCH;
            sk->has_range_override = false;
            sk->range_override_count = 0;
        }
    }
}

static void leizi2_takeoff_cb(ShBattle *b, uint32_t sid, int32_t fc, void *ud) {
    (void)sid; (void)fc;
    uintptr_t packed = (uintptr_t)ud;
    int32_t slot = (int32_t)(packed & 0xFFFFu);
    int32_t seq = (int32_t)(packed >> 16);
    if (!opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!sh_kit_unit_up(u) || u->deploy_seq != seq) return;
    if (sh_kit_skill_active(sh_kit_runtime_for_battle(b), slot)) return;
    ShKitBuffSpec lf = {0};
    lf.flags = SH_FLAG_LIFTOFF;
    sh_kit_add_buff(b, slot, slot, "talent:leizi2:liftoff", &lf);
}

static void leizi2_skill_common_start(ShBattle *b, ShUnit *u) {
    sh_kit_remove_buff_tag(b, u->slot, "talent:leizi2:liftoff");
    sh_kit_remove_buff_tag(b, u->slot, "trait:leizi2:idle");
    double up_mul = sh_kit_talent_bb(u, 0, "atk_scale[skill_up]", 1.11);
    if (up_mul != 1.0) {
        ShKitBuffSpec sb = {0};
        sb.atk_scale_mul = up_mul;
        sh_kit_add_buff(b, u->slot, u->slot, "talent:leizi2:skillUp", &sb);
    }
    leizi2_t2_accuse(b, u);
}

static void leizi2_skill_common_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r) {
    sh_kit_remove_buff_tag(b, u->slot, "talent:leizi2:skillUp");
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    bool keep_ramp = aux && aux->ai[0] == 1 && r != SH_SK_END_DEATH && sk->charges > 0;
    if (!keep_ramp && aux) {
        aux->af[0] = 0.0;
        sh_kit_remove_buff_tag(b, u->slot, "trait:libratorRamp");
    }
    if (r != SH_SK_END_DEATH && sh_kit_unit_up(u)) {
        ShKitBuffSpec id = {0};
        id.flags = SH_FLAG_NO_BLOCK;
        sh_kit_add_buff(b, u->slot, u->slot, "trait:leizi2:idle", &id);
        opb_release_blocked(b, u);
        double takeoff = (aux && aux->ai[0] == 3) ? 0.833 : 0.933;
        if (b->hooks) {
            void *tag = (void *)((uintptr_t)(u->slot & 0xFFFF) | ((uintptr_t)(uint32_t)u->deploy_seq << 16));
            sh_sched_after(b->hooks, b->time, takeoff, leizi2_takeoff_cb, tag, u->slot, false);
        } else {
            ShKitBuffSpec lf = {0};
            lf.flags = SH_FLAG_LIFTOFF;
            sh_kit_add_buff(b, u->slot, u->slot, "talent:leizi2:liftoff", &lf);
        }
    }
}

static void leizi2_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opb_save_profile(b, u);
    opb_apply_range(b, u, OPB_GRID_3_19, 10);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) p->no_attack = true;
    leizi2_skill_common_start(b, u);
    if (b->hooks) sh_sched_after(b->hooks, b->time, 0.3, leizi2_s1_strike_cb, (void *)(intptr_t)u->slot, u->slot, false);
}

static void leizi2_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)ud;
    opb_restore_range(b, u);
    opb_restore_profile(b, u);
    leizi2_skill_common_end(sk, b, u, r);
}

static void leizi2_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opb_save_profile(b, u);
    int32_t rel[SH_MAX_RANGE_CELLS * 2];
    int32_t rcnt = leizi2_compute_flood_grid(b, u, rel);
    if (rcnt > 0) opb_apply_range(b, u, rel, rcnt);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) {
        p->no_attack = false;
        p->can_hit_fly = true;
        int32_t mt = (int32_t)floor(sh_kit_bb(u, "attack@max_target_s2", 3.0));
        p->max_targets = mt > 1 ? mt : 3;
        p->dmg_mul = sh_kit_bb(u, "attack@atk_scale_s2", 1.5);
    }
    leizi2_skill_common_start(b, u);
    if (u->atk_cd < 0.5) u->atk_cd = 0.5;
}

static void leizi2_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)ud;
    sh_kit_remove_buff_tag(b, u->slot, "skill:leizi2:thunderAtk");
    opb_restore_range(b, u);
    opb_restore_profile(b, u);
    leizi2_skill_common_end(sk, b, u, r);
}

static void leizi2_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opb_save_profile(b, u);
    opb_apply_range(b, u, OPB_GRID_2_1, 9);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) {
        p->no_attack = false;
        p->can_hit_fly = true;
        p->dmg_mul = sh_kit_bb(u, "attack@atk_scale_s3", 2.0);
        p->splash_radius = sh_kit_bb(u, "attack@range_radius", 1.65);
        p->splash_mul = 1.0;
    }
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux) aux->ai[1] = -1;
    leizi2_skill_common_start(b, u);
    if (u->atk_cd < 0.5) u->atk_cd = 0.5;
}

static void leizi2_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)ud;
    opb_restore_range(b, u);
    opb_restore_profile(b, u);
    leizi2_skill_common_end(sk, b, u, r);
}

static void leizi2_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opb_valid_slot(b, slot) || !opb_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || aux->ai[0] != 3 || !sh_kit_skill_active(sh_kit_runtime_for_battle(b), slot)) return;
    if (hc->dmg_type != SH_DMG_PHYS) return;
    /* Spawn 4 currents ONCE per attack (at the main target), NOT once per splash target! */
    if (aux->ai[1] == u->stat_attacks) return;
    aux->ai[1] = u->stat_attacks;
    ShUnit *t = &b->units[hc->target_slot];
    static const int32_t cdirs[4][2] = {{1,0},{0,1},{-1,0},{0,-1}};
    for (int32_t i = 0; i < 4; i++) {
        OpbProj *cp = opb_proj_alloc(b, OPB_PROJ_LEIZI_CURRENT, slot);
        cp->x = t->x;
        cp->y = t->y;
        cp->vx = (double)cdirs[i][1];
        cp->vy = (double)cdirs[i][0];
        cp->speed = 1.0;
        cp->life = 3.1;
        cp->wait = 0.28 * (double)i;
        cp->scale1 = sh_kit_bb(u, "attack@atk_scale_current", 0.65);
        cp->param1 = sh_kit_bb(u, "prob", 0.30);
        cp->param2 = sh_kit_bb(u, "not_combat", 2.0);
    }
}

static void leizi2_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (!aux) return;
    double dt = hc && hc->dt > 0.0 ? hc->dt : b->dt;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    bool sk_on = sh_kit_skill_active(rt, slot);

    if (sh_kit_unit_up(u)) {
        /* Liberator ramp while skill is off (+200% over 40s = 5%/s) */
        if (!sk_on) {
            ShAttackProfile *p = opb_profile_mut(b, u);
            if (p) p->no_attack = true;
            aux->af[0] = fmin(2.0, aux->af[0] + 0.05 * dt);
            ShKitBuffSpec rb = {0};
            rb.atk_pct = aux->af[0];
            sh_kit_add_buff(b, slot, slot, "trait:libratorRamp", &rb);
        }
        /* T1 periodic tile lightning counter (every 31/30 s) */
        aux->af[1] += dt;
        if (aux->af[1] >= (31.0 / 30.0) - 1e-9) {
            aux->af[1] -= (31.0 / 30.0);
            if (opb_can_act(b, u) && u->ally_idx >= 0 && b->ally_ranges) {
                const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
                const ShGrid *g = sh_battle_grid_ro(b);
                for (int32_t i = 0; i < ar->range_key_count; i++) {
                    int32_t k = (int32_t)ar->range_keys[i];
                    int32_t r = k / SH_COLS, c = k % SH_COLS;
                    if (!g || !sh_grid_in_rect(g, r, c)) continue;
                    int32_t idx = opb_id_find(aux, k);
                    if (idx < 0) {
                        opb_id_add(aux, k, 0.0, sh_rng_int(&b->rng, 15));
                    } else {
                        aux->id_ints[idx]++;
                        if (aux->id_ints[idx] >= 15) {
                            aux->id_ints[idx] = 3 + sh_rng_int(&b->rng, 5);
                            leizi2_cast_tile(b, slot, k, false, 0.0);
                        }
                    }
                }
            }
        }
    }

    /* Step pending lightning strikes (ring delay + 0.15s strike delay) */
    for (int32_t i = 0; i < OPB_PROJ_CAP; i++) {
        OpbProj *lp = &g_opb_proj[i];
        if (!lp->active || lp->kind != OPB_PROJ_LEIZI_STRIKE || lp->battle != b || lp->owner_slot != slot) continue;
        if (!sh_kit_unit_up(u) || u->deploy_seq != lp->deploy_seq) { lp->active = false; continue; }
        if (lp->wait > 1e-9) {
            lp->wait -= dt;
            if (lp->wait > 1e-9) continue;
            /* Ring cast fires now: stack S2 thunderAtk */
            if (!lp->flag2) {
                lp->flag2 = true;
                if (aux->ai[0] == 2 && sh_kit_skill_active(rt, slot)) {
                    double tatk = sh_kit_bb(u, "thunder_atk", 0.04);
                    int32_t cap = (int32_t)floor(sh_kit_bb(u, "thunder_max_stack_cnt", 25.0));
                    if (tatk > 0.0) {
                        ShKitBuffSpec sb = {0};
                        sb.atk_pct = tatk;
                        sb.stacks = 1;
                        sb.max_stacks = cap > 1 ? cap : 25;
                        sb.refresh = SH_REFRESH_STACK;
                        sh_kit_add_buff(b, slot, slot, "skill:leizi2:thunderAtk", &sb);
                    }
                }
            }
            continue;
        }
        lp->life -= dt;
        if (lp->life <= 1e-9) {
            lp->active = false;
            leizi2_strike_land(b, slot, lp->iparam1, lp->flag1);
        }
    }

    /* Step S3 currents */
    const ShGrid *g = sh_battle_grid_ro(b);
    for (int32_t i = 0; i < OPB_PROJ_CAP; i++) {
        OpbProj *cp = &g_opb_proj[i];
        if (!cp->active || cp->kind != OPB_PROJ_LEIZI_CURRENT || cp->battle != b || cp->owner_slot != slot) continue;
        if (cp->wait > 0.0) { cp->wait -= dt; continue; }
        cp->life -= dt;
        if (cp->life <= 1e-9 || !sh_kit_unit_up(u) || u->deploy_seq != cp->deploy_seq) { cp->active = false; continue; }
        double nx = cp->x + cp->vx * cp->speed * dt;
        double ny = cp->y + cp->vy * cp->speed * dt;
        int32_t r = sh_js_round_i32_fast(ny), c = sh_js_round_i32_fast(nx);
        if (r != sh_js_round_i32_fast(cp->y) || c != sh_js_round_i32_fast(cp->x)) {
            if (!g || !sh_grid_in_rect(g, r, c) || g->tiles[r * SH_COLS + c].height == SH_HEIGHT_HIGH ||
                (r == u->tile_r && c == u->tile_c)) {
                cp->vx = -cp->vx;
                cp->vy = -cp->vy;
            } else {
                cp->x = nx;
                cp->y = ny;
            }
        } else {
            cp->x = nx;
            cp->y = ny;
        }
        int32_t tr = sh_js_round_i32_fast(cp->y), tc = sh_js_round_i32_fast(cp->x);
        int32_t cur_key = tr * SH_COLS + tc;
        for (int32_t j = 0; j < b->enemy_count; j++) {
            int32_t eslot = b->enemy_slots[j];
            if (!opb_valid_slot(b, eslot)) continue;
            ShUnit *e = &b->units[eslot];
            if (!e->alive || !sh_kit_can_target_enemy(b, u, e, false, true, false)) continue;
            int32_t ckeys[32];
            int32_t cn = sh_collider_keys(e, ckeys, 32);
            bool on_tile = false;
            for (int32_t ci = 0; ci < cn; ci++) {
                if (ckeys[ci] == cur_key) { on_tile = true; break; }
            }
            if (!on_tile) continue;
            if (opb_proj_has_hit(cp, e->id, b->time, 0.6)) continue;
            opb_proj_mark_hit(cp, e->id, b->time);
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, cp->scale1);
            o.is_skill = true;
            double dealt = sh_kit_deal_damage(b, slot, eslot, &o);
            if (sk_on && aux->ai[0] == 3 && dealt > 0.0 && e->alive && cp->param2 > 0.0 &&
                sh_rng_chance(&b->rng, cp->param1)) {
                sh_kit_apply_status(b, eslot, slot, SH_STATUS_TREMBLE, cp->param2, 0.0);
            }
        }
    }
}

static void leizi2_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (aux) {
        aux->id_count = 0;
        aux->af[1] = 0.0;
        aux->af[0] = opb_hidden_bb(rt, u, "init_atk", 0.0);
        if (aux->af[0] > 0.0) {
            ShKitBuffSpec rb = {0};
            rb.atk_pct = aux->af[0];
            sh_kit_add_buff(b, slot, slot, "trait:libratorRamp", &rb);
        } else {
            sh_kit_remove_buff_tag(b, slot, "trait:libratorRamp");
        }
        if (aux->ai[0] == 2) leizi2_sync_s2_trig(b, u);
    }
    if (!sh_kit_skill_active(rt, slot)) {
        ShKitBuffSpec lf = {0};
        lf.flags = SH_FLAG_LIFTOFF;
        sh_kit_add_buff(b, slot, slot, "talent:leizi2:liftoff", &lf);
        ShKitBuffSpec id = {0};
        id.flags = SH_FLAG_NO_BLOCK;
        sh_kit_add_buff(b, slot, slot, "trait:leizi2:idle", &id);
    }
}

static bool kit_char_1043_leizi2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opb_sel_skill(ctx, "skchr_leizi2_1", "skchr_leizi2_2", "skchr_leizi2_3", 3);
    OpbUnitAux *aux = opb_aux_init(b, u);
    if (aux) {
        aux->ai[0] = sel;
        aux->ai[1] = -1;
        aux->af[0] = opb_hidden_bb(ctx->rt, u, "init_atk", 0.0); /* LIB-X +100% ramp init */
        if (aux->af[0] > 0.0) {
            ShKitBuffSpec rb = {0};
            rb.atk_pct = aux->af[0];
            sh_kit_add_buff(b, u->slot, u->slot, "trait:libratorRamp", &rb);
        }
    }
    ShKitBuffSpec lf = {0};
    lf.flags = SH_FLAG_LIFTOFF;
    sh_kit_add_buff(b, u->slot, u->slot, "talent:leizi2:liftoff", &lf);
    ShKitBuffSpec id = {0};
    id.flags = SH_FLAG_NO_BLOCK;
    sh_kit_add_buff(b, u->slot, u->slot, "trait:leizi2:idle", &id);

    opb_hook(ctx, SH_HOOK_DEPLOY, leizi2_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_TICK, leizi2_on_tick, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_HIT, leizi2_on_hit, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            opb_sp_cost(u, 12.0), opb_init_sp(u, 0.0), 0.5, NULL,
            leizi2_s1_start, leizi2_s1_end, NULL, NULL);
        if (sk) {
            sk->max_charges = opb_max_charges(u, 3);
            opb_set_trigger_grid(sk, OPB_GRID_LEIZI2_S1, 10);
        }
    } else if (sel == 2) {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SEARCH, SH_SP_TIME,
            opb_sp_cost(u, 30.0), opb_init_sp(u, 15.0), opb_dur(u, 20.0), NULL,
            leizi2_s2_start, leizi2_s2_end, NULL, NULL);
        leizi2_sync_s2_trig(b, u);
        if (sh_kit_unit_up(u)) leizi2_sync_s2_trig(b, u);
    } else {
        ShKitBuffSpec sb = {0};
        sb.bat_pct = opb_skill_bat_mod(b, u, sh_kit_bb(u, "base_attack_time", 0.4));
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_CUSTOM_RANGE, SH_SP_TIME,
            opb_sp_cost(u, 42.0), opb_init_sp(u, 22.0), opb_dur(u, 28.0), &sb,
            leizi2_s3_start, leizi2_s3_end, NULL, NULL);
        opb_set_trigger_grid(sk, OPB_GRID_2_1, 9);
    }
    return true;
}

/* =========================================================================
 * Operator 11: char_4011_lessng (止颂 — Dreadnought Guard)
 * ========================================================================= */

static void lessng_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t tg[1];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, tg) <= 0) return;
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sh_kit_bb(u, "atk_scale", 2.9));
    o.is_attack = true;
    o.is_skill = true;
    sh_kit_deal_damage(b, u->slot, tg[0], &o);
}

static void lessng_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    double dur = opb_dur(u, 21.0);
    ShKitBuffSpec db = {0};
    db.atk_pct = sh_kit_bb(u, "atk", 0.40);
    sh_kit_add_timed_buff(b, u->slot, u->slot, "skill:lessng:duel", dur, &db);
}

static void lessng_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    if (sh_kit_has_abnormal(b, u)) {
        double mv = sh_kit_bb(u, "magical_value", 500.0);
        if (mv > 0.0) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 0.0);
            o.flat_amount = mv;
            o.bypass_dodge = true;
            o.is_skill = true;
            sh_kit_deal_damage(b, u->slot, u->slot, &o);
        }
        if (!u->alive) return;
        opb_cleanse_abnormal(b, u);
    }
    ShKitBuffSpec ob = {0};
    ob.hp_pct = sh_kit_bb(u, "max_hp", 0.50);
    sh_kit_add_buff(b, u->slot, u->slot, "skill:lessng:oath", &ob);
}

static void lessng_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    sh_kit_remove_buff_tag(b, u->slot, "skill:lessng:oath");
}

static void lessng_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];

    /* Outgoing hits: DRE-X + S3 blocked target bonus + DRE-Y3 defIgnorePct */
    if (hc->source_slot == slot && opb_valid_slot(b, hc->target_slot)) {
        ShUnit *t = &b->units[hc->target_slot];
        if (t->blocked_by >= 0) {
            double sc = sh_kit_trait_bb(u, "atk_scale", 1.0);
            if (sh_kit_has_buff(b, slot, "skill:lessng:oath")) {
                sc *= sh_kit_bb(u, "lessng_s3[atk_scale].atk_scale", 1.7);
            }
            hc->amount *= sc;
        }
        double pen = opb_hidden_bb(sh_kit_runtime_for_battle(b), u, "def_penetrate", 0.0);
        if (pen > 0.0 && t->blocked_by == slot) hc->def_ign_pct += pen;
    }

    /* Incoming hits: T1 Focus + T2 Pain */
    if (hc->target_slot == slot && sh_kit_unit_up(u)) {
        double t2_atk = sh_kit_talent_bb(u, 1, "atk", 0.16);
        double t2_dur = sh_kit_talent_bb(u, 1, "add_atk_duration", 15.0);
        if (t2_atk > 0.0) {
            ShKitBuffSpec pb = {0};
            pb.atk_pct = t2_atk;
            sh_kit_add_timed_buff(b, slot, slot, "talent:lessng:pain", t2_dur, &pb);
        }
        if (u->blocking_count > 0 && (hc->dmg_type == SH_DMG_PHYS || hc->dmg_type == SH_DMG_ARTS)) {
            bool from_blocked = opb_valid_slot(b, hc->source_slot) &&
                                b->units[hc->source_slot].side == SH_SIDE_ENEMY &&
                                b->units[hc->source_slot].blocked_by == slot;
            if (!from_blocked) {
                double cut = sh_kit_talent_bb(u, 0, "damage_resistance", 0.35);
                if (sh_kit_has_buff(b, slot, "skill:lessng:duel")) cut *= sh_kit_bb(u, "talent_scale", 2.0);
                if (cut > 1.0) cut = 1.0;
                hc->mul *= (1.0 - cut);
            }
        }
    }
}

static void lessng_on_fatal(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || hc->prevented || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || aux->ai[1] == u->deploy_seq) return;
    double hpr = sh_kit_trait_bb(u, "hp_ratio", 0.0);
    double hpm = sh_kit_trait_bb(u, "max_hp", 0.0);
    if (!(hpm > 0.0)) {
        double val = sh_kit_trait_bb(u, "value", 0.0);
        if (val > 0.0 && val < 1.0) hpm = 1.0 - val;
    }
    if (hpr > 0.0 && hpm > 0.0) {
        hc->prevented = true;
        aux->ai[1] = u->deploy_seq;
        ShKitBuffSpec rb = {0};
        rb.hp_mul = hpm > 0.05 ? hpm : 0.4;
        rb.aspd = sh_kit_trait_bb(u, "attack_speed", 30.0);
        sh_kit_add_buff(b, slot, slot, "trait:lessng:reborn", &rb);
        double target_hp = fmax(1.0, sh_unit_stats_fast(b, u)->max_hp * hpr);
        u->hp = target_hp;
        /* battle.c clamps prevented-fatal HP to 1.0 immediately after SH_HOOK_FATAL; restore in damaged/tick */
        aux->af[3] = target_hp;
        aux->ab[3] = true;
    }
}

static void lessng_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->target_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux && aux->ab[3] && u->alive) {
        aux->ab[3] = false;
        u->hp = aux->af[3];
    }
}

static void lessng_on_before_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || aux->ai[0] != 3) return;
    if (!(sh_unit_stats_fast(b, u)->flags & SH_FLAG_SILENCE)) return;
    ShSkillRuntime *sk = sh_kit_skill_rt(sh_kit_runtime_for_battle(b), slot);
    if (sk && !sk->active && sk->charges >= 1) {
        sh_skill_rt_cast(sk, b, u);
    }
}

static void lessng_on_before_status(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->target_slot != slot) return;
    if (sh_kit_has_buff(b, slot, "skill:lessng:oath") && opb_is_abnormal(hc->status)) {
        hc->cancel = true;
    }
}

static void lessng_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux && aux->ab[3] && u->alive) {
        aux->ab[3] = false;
        u->hp = aux->af[3];
    }
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) p->multi_hit = sh_kit_has_buff(b, slot, "skill:lessng:duel") ? 2 : 1;
}

static bool kit_char_4011_lessng(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opb_sel_skill(ctx, "skchr_lessng_1", "skchr_lessng_2", "skchr_lessng_3", 3);
    OpbUnitAux *aux = opb_aux_init(b, u);
    if (aux) { aux->ai[0] = sel; aux->ai[1] = -1; }

    opb_hook(ctx, SH_HOOK_HIT, lessng_on_hit, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_FATAL, lessng_on_fatal, (void *)(intptr_t)u->slot, -60, false);
    opb_hook(ctx, SH_HOOK_DAMAGED, lessng_on_damaged, (void *)(intptr_t)u->slot, -60, false);
    opb_hook(ctx, SH_HOOK_BEFORE_ATTACK, lessng_on_before_attack, (void *)(intptr_t)u->slot, 5, false);
    opb_hook(ctx, SH_HOOK_BEFORE_STATUS, lessng_on_before_status, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_TICK, lessng_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            opb_sp_cost(u, 3.0), opb_init_sp(u, 0.0), true, NULL, lessng_s1_atk, NULL);
    } else if (sel == 2) {
        sh_kit_setup_skill_passive(ctx->rt, u->slot, NULL, lessng_s2_start, NULL, NULL);
    } else {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 30.0), opb_init_sp(u, 15.0), opb_dur(u, 20.0), NULL,
            lessng_s3_start, lessng_s3_end, NULL, NULL);
    }
    return true;
}

/* =========================================================================
 * Operator 12: char_4080_lin (林 — Phalanx Caster)
 * ========================================================================= */

static double lin_glass_threshold(ShBattle *b, ShUnit *lin, int32_t holder_slot) {
    double val = sh_kit_talent_bb(lin, 0, "value", 200.0);
    OpbUnitAux *aux = opb_aux_get(b, lin, false);
    if (holder_slot == lin->slot && aux && aux->ai[0] == 3 &&
        sh_kit_skill_active(sh_kit_runtime_for_battle(b), lin->slot)) {
        val *= sh_kit_bb(lin, "talent_scale", 2.5);
    }
    return val;
}

static OpbLinGlass *lin_glass_slot(const ShBattle *b, int32_t lin_slot, int32_t holder_slot, bool create) {
    int32_t free_idx = -1;
    for (int32_t i = 0; i < OPB_LIN_GLASS_CAP; i++) {
        if (g_opb_glass[i].active) {
            if (g_opb_glass[i].battle == b && g_opb_glass[i].lin_slot == lin_slot &&
                g_opb_glass[i].holder_slot == holder_slot) {
                return &g_opb_glass[i];
            }
        } else if (free_idx < 0) free_idx = i;
    }
    if (!create || free_idx < 0) return NULL;
    OpbLinGlass *g = &g_opb_glass[free_idx];
    memset(g, 0, sizeof(*g));
    g->active = true;
    g->battle = b;
    g->lin_slot = lin_slot;
    g->lin_id = b->units[lin_slot].id;
    g->holder_slot = holder_slot;
    g->holder_id = b->units[holder_slot].id;
    g->holder_seq = b->units[holder_slot].deploy_seq;
    return g;
}

static void lin_glass_raise(ShBattle *b, ShUnit *lin, int32_t holder_slot) {
    if (!opb_valid_slot(b, holder_slot) || !b->units[holder_slot].alive) return;
    OpbLinGlass *g = lin_glass_slot(b, lin->slot, holder_slot, true);
    if (g) {
        g->waiting_regen = false;
        g->holder_id = b->units[holder_slot].id;
        g->holder_seq = b->units[holder_slot].deploy_seq;
    }
    ShKitBuffSpec bs = {0};
    bs.shield = lin_glass_threshold(b, lin, holder_slot);
    bs.keep_empty_shield = true;
    sh_kit_add_buff(b, holder_slot, lin->slot, "lin:glass", &bs);
}

static void lin_glass_shatter(ShBattle *b, ShUnit *lin, int32_t holder_slot, bool immediate) {
    if (!opb_valid_slot(b, holder_slot)) return;
    sh_kit_remove_buff_tag(b, holder_slot, "lin:glass");
    ShUnit *h = &b->units[holder_slot];
    OpbUnitAux *aux = opb_aux_get(b, lin, false);
    double stun = sh_kit_talent_bb(lin, 0, "stun", 1.0);
    double sc = sh_kit_talent_bb(lin, 0, "atk_scale", 1.1);
    int32_t foes[64];
    int32_t fn = 0;
    if (lin->ally_idx >= 0 && b->ally_ranges && b->ally_ranges[lin->ally_idx].rel_range_count > 0) {
        const ShAllyRange *ar = &b->ally_ranges[lin->ally_idx];
        int32_t rel_i[SH_MAX_RANGE_CELLS * 2];
        int32_t rc = ar->rel_range_count < SH_MAX_RANGE_CELLS ? ar->rel_range_count : SH_MAX_RANGE_CELLS;
        for (int32_t i = 0; i < rc * 2; i++) rel_i[i] = (int32_t)ar->rel_range_rc[i];
        int32_t keys[SH_MAX_RANGE_CELLS];
        int32_t kn = sh_absolute_range_keys(rel_i, rc, h->tile_r, h->tile_c, (ShDir)lin->dir, 0, keys, SH_MAX_RANGE_CELLS);
        uint64_t bits[(SH_TILES + 63) / 64];
        memset(bits, 0, sizeof(bits));
        for (int32_t i = 0; i < kn; i++) {
            if (keys[i] >= 0 && keys[i] < SH_TILES) bits[keys[i] >> 6] |= (UINT64_C(1) << (keys[i] & 63));
        }
        for (int32_t i = 0; i < b->enemy_count && fn < 64; i++) {
            int32_t es = b->enemy_slots[i];
            ShUnit *e = &b->units[es];
            if (!sh_kit_can_target_enemy(b, lin, e, true, false, false)) continue;
            int32_t ckeys[32];
            int32_t cn = sh_collider_keys(e, ckeys, 32);
            bool hit = false;
            for (int32_t ci = 0; ci < cn; ci++) {
                int32_t ek = ckeys[ci];
                if (ek >= 0 && ek < SH_TILES && (bits[ek >> 6] & (UINT64_C(1) << (ek & 63)))) { hit = true; break; }
            }
            if (hit) foes[fn++] = es;
        }
    } else {
        fn = sh_kit_enemies_in_radius(b, lin->slot, h->x, h->y, 2.2, true, false, false, foes, 64);
    }
    for (int32_t i = 0; i < fn; i++) {
        if (stun > 0.0) sh_kit_apply_status(b, foes[i], lin->slot, SH_STATUS_STUN, stun, 0.0);
    }
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
    o.is_talent = true;
    if (aux) aux->ab[2] = true;
    for (int32_t i = 0; i < fn; i++) {
        if (b->units[foes[i]].alive && sc > 0.0) sh_kit_deal_damage(b, lin->slot, foes[i], &o);
    }
    if (aux) aux->ab[2] = false;
    if (immediate) {
        lin_glass_raise(b, lin, holder_slot);
    } else {
        OpbLinGlass *g = lin_glass_slot(b, lin->slot, holder_slot, true);
        if (g) {
            g->waiting_regen = true;
            g->regen_at = b->time + sh_kit_talent_bb(lin, 0, "interval", 8.0);
        }
    }
}

static void lin_phalanx_skill_on(ShBattle *b, ShUnit *u) {
    sh_kit_remove_buff_tag(b, u->slot, "trait:lin:phalanxIdle");
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) { p->no_attack = false; p->range_aoe = true; p->can_hit_fly = true; }
    double kd = sh_kit_trait_bb(u, "lin_e_002[buff].def", 0.0);
    double kr = sh_kit_trait_bb(u, "lin_e_002[buff].magic_resistance", 0.0);
    if (kd != 0.0 || kr != 0.0) {
        ShKitBuffSpec kb = {0};
        kb.def_pct = kd;
        kb.res_flat = kr;
        sh_kit_add_buff(b, u->slot, u->slot, "lin:plxKeep", &kb);
    }
}

static void lin_phalanx_skill_off(ShBattle *b, ShUnit *u) {
    sh_kit_remove_buff_tag(b, u->slot, "lin:plxKeep");
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) { p->no_attack = true; p->can_hit_fly = true; }
    double idle_def = sh_kit_trait_bb(u, "def", 2.0);
    double idle_res = sh_kit_trait_bb(u, "magic_resistance", 20.0);
    /* kits_shared.c applies hardcoded +200% DEF / +20 RES for trait:phalanxGuard;
     * overwrite it when module (e.g. PLX-X: 2.15 / 25) overrides the trait tunables,
     * or in synthetic arenas where subprof is SH_SUBPROF_NONE. */
    if (opb_is_synthetic_arena(sh_kit_runtime_for_battle(b), u->slot)) {
        ShKitBuffSpec id = {0};
        id.def_pct = idle_def;
        id.res_flat = idle_res;
        sh_kit_add_buff(b, u->slot, u->slot, "trait:lin:phalanxIdle", &id);
    } else if (fabs(idle_def - 2.0) > 1e-9 || fabs(idle_res - 20.0) > 1e-9) {
        ShKitBuffSpec id = {0};
        id.def_pct = idle_def;
        id.res_flat = idle_res;
        sh_kit_add_buff(b, u->slot, u->slot, "trait:phalanxGuard", &id);
    }
}

static void lin_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    lin_phalanx_skill_on(b, u);
}

static void lin_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    lin_phalanx_skill_off(b, u);
}

static void lin_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    lin_phalanx_skill_on(b, u);
    int32_t allies[32];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, true, false, allies, 32);
    for (int32_t i = 0; i < an; i++) {
        if (allies[i] == u->slot || b->units[allies[i]].kind == SH_KIND_DEVICE) continue;
        lin_glass_raise(b, u, allies[i]);
    }
}

static void lin_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    aux->af[1] += dt;
    if (aux->af[1] + 1e-9 < 0.1) return;
    aux->af[1] = 0.0;
    int32_t allies[32];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, true, false, allies, 32);
    for (int32_t i = 0; i < an; i++) {
        int32_t as = allies[i];
        if (as == u->slot || b->units[as].kind == SH_KIND_DEVICE) continue;
        OpbLinGlass *g = lin_glass_slot(b, u->slot, as, false);
        if (!g) lin_glass_raise(b, u, as);
    }
    for (int32_t i = 0; i < OPB_LIN_GLASS_CAP; i++) {
        OpbLinGlass *g = &g_opb_glass[i];
        if (!g->active || g->battle != b || g->lin_slot != u->slot || g->holder_slot == u->slot) continue;
        bool in_now = false;
        for (int32_t j = 0; j < an; j++) { if (allies[j] == g->holder_slot) { in_now = true; break; } }
        if (!in_now) {
            if (opb_valid_slot(b, g->holder_slot) && opb_buff_source(b, &b->units[g->holder_slot], "lin:glass") == u->slot) {
                sh_kit_remove_buff_tag(b, g->holder_slot, "lin:glass");
            }
            g->active = false;
        }
    }
}

static void lin_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    lin_phalanx_skill_off(b, u);
    for (int32_t i = 0; i < OPB_LIN_GLASS_CAP; i++) {
        OpbLinGlass *g = &g_opb_glass[i];
        if (!g->active || g->battle != b || g->lin_slot != u->slot || g->holder_slot == u->slot) continue;
        if (opb_valid_slot(b, g->holder_slot) && opb_buff_source(b, &b->units[g->holder_slot], "lin:glass") == u->slot) {
            sh_kit_remove_buff_tag(b, g->holder_slot, "lin:glass");
        }
        g->active = false;
    }
}

static void lin_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opb_apply_range(b, u, OPB_GRID_X2, 21);
    lin_phalanx_skill_on(b, u);
    if (sh_kit_has_buff(b, u->slot, "lin:glass")) {
        opb_set_buff_shield(b, u, "lin:glass", lin_glass_threshold(b, u, u->slot));
    }
}

static void lin_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    opb_restore_range(b, u);
    lin_phalanx_skill_off(b, u);
    if (sh_kit_has_buff(b, u->slot, "lin:glass")) {
        opb_set_buff_shield(b, u, "lin:glass", lin_glass_threshold(b, u, u->slot));
    }
}

static void lin_on_hp_dmg(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->cancel || !opb_valid_slot(b, slot)) return;
    ShUnit *lin = &b->units[slot];

    /* T2 Taoguang: chance for SP on EVERY damage instance taken (including absorbed whole by Glass) */
    if (hc->target_slot == slot && sh_kit_unit_up(lin) && hc->dmg_type != SH_DMG_ELEMENTAL &&
        hc->dmg_type != SH_DMG_HEAL && hc->amount > 0.0) {
        double p = sh_kit_talent_bb(lin, 1, "prob", 0.55);
        double sp = sh_kit_talent_bb(lin, 1, "sp", 1.0);
        if (p > 0.0 && sp > 0.0 && sh_rng_chance(&b->rng, p)) {
            sh_kit_grant_sp(sh_kit_runtime_for_battle(b), slot, sp, SH_SP_REASON_GRANT);
        }
    }

    /* T1 Glass Shield: refill to exact threshold right before sh_deal_damage so exact mitigation decides absorb vs shatter */
    if (opb_valid_slot(b, hc->target_slot) && hc->dmg_type != SH_DMG_ELEMENTAL && hc->dmg_type != SH_DMG_HEAL &&
        hc->amount > 0.0 && opb_buff_source(b, &b->units[hc->target_slot], "lin:glass") == slot) {
        OpbLinGlass *g = lin_glass_slot(b, slot, hc->target_slot, false);
        if (g) {
            ShUnit *h = &b->units[hc->target_slot];
            double thresh = lin_glass_threshold(b, lin, hc->target_slot);
            opb_set_buff_shield(b, h, "lin:glass", thresh);
            g->shatter_pending = true;
        }
    }
}

static void lin_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opb_valid_slot(b, slot)) return;
    ShUnit *lin = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, lin, false);

    /* T1 Glass shield shatter after hit > threshold lands (including lethal hits where buffs were stripped on death) */
    if (opb_valid_slot(b, hc->target_slot) && hc->dmg_type != SH_DMG_ELEMENTAL && hc->dmg_type != SH_DMG_HEAL) {
        OpbLinGlass *g = lin_glass_slot(b, slot, hc->target_slot, false);
        if (g && g->shatter_pending) {
            g->shatter_pending = false;
            ShUnit *h = &b->units[hc->target_slot];
            bool has_gl = (opb_buff_source(b, h, "lin:glass") == slot);
            double rem = has_gl ? opb_buff_shield(b, h, "lin:glass") : 0.0;
            if ((!has_gl || rem <= 1e-9) && hc->amount > 0.0) {
                if (hc->target_slot == slot || lin->alive) lin_glass_shatter(b, lin, hc->target_slot, false);
            } else if (has_gl) {
                opb_set_buff_shield(b, h, "lin:glass", lin_glass_threshold(b, lin, hc->target_slot));
            }
        }
    }

    /* S1 sluggish on normal attack hit only (not glass shatter burst) */
    if (hc->source_slot == slot && aux && !aux->ab[2] && aux->ai[0] == 1 &&
        sh_kit_skill_active(sh_kit_runtime_for_battle(b), slot) && opb_valid_slot(b, hc->target_slot)) {
        double slug = sh_kit_bb(lin, "attack@sluggish", 0.8);
        if (slug > 0.0 && b->units[hc->target_slot].alive) {
            sh_kit_apply_status(b, hc->target_slot, slot, SH_STATUS_SLUGGISH, slug, 0.0);
        }
    }
}

static void lin_on_kill(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *lin = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, lin, false);
    if (!aux || aux->ab[2]) return; /* only normal attack kills, never recursive glass shatter kills */
    if (aux->ai[0] == 3 && sh_kit_skill_active(sh_kit_runtime_for_battle(b), slot)) {
        aux->ab[3] = true;
    }
}

static void lin_on_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *lin = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, lin, false);
    if (!aux || !aux->ab[3]) return;
    aux->ab[3] = false;
    if (aux->ai[0] == 3 && sh_kit_skill_active(sh_kit_runtime_for_battle(b), slot)) {
        if (sh_kit_has_buff(b, slot, "lin:glass")) lin_glass_shatter(b, lin, slot, true);
        else lin_glass_raise(b, lin, slot);
    }
}

static void lin_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (sh_kit_unit_up(u)) {
        lin_phalanx_skill_off(b, u);
        lin_glass_raise(b, u, slot);
    }
}

static void lin_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opb_valid_slot(b, slot) ||
        !opb_valid_slot(b, hc->target_slot) || b->units[hc->target_slot].side != SH_SIDE_ENEMY ||
        hc->dmg_type == SH_DMG_ELEMENTAL) return;
    ShUnit *u = &b->units[slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    double per = opb_hidden_bb(rt, u, "damage_scale", 0.0);
    int32_t cap = (int32_t)floor(opb_hidden_bb(rt, u, "max_valid_stack_cnt", 5.0));
    if (per > 0.0 && cap > 0) {
        int32_t foes[32];
        int32_t fn = sh_kit_enemies_in_range(b, slot, NULL, 0, true, false, false, foes, 32);
        if (fn > cap) fn = cap;
        if (fn > 0) hc->mul *= (1.0 + per * (double)fn);
    }
}

static void lin_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !opb_valid_slot(b, slot)) return;
    ShUnit *lin = &b->units[slot];
    for (int32_t i = 0; i < OPB_LIN_GLASS_CAP; i++) {
        OpbLinGlass *g = &g_opb_glass[i];
        if (!g->active || g->battle != b || g->lin_slot != slot) continue;
        if (g->shatter_pending) {
            /* Hit was absorbed whole (dealt == 0, so SH_HOOK_DAMAGED did not fire): refill shield */
            g->shatter_pending = false;
            if (opb_valid_slot(b, g->holder_slot) && opb_buff_source(b, &b->units[g->holder_slot], "lin:glass") == slot) {
                opb_set_buff_shield(b, &b->units[g->holder_slot], "lin:glass", lin_glass_threshold(b, lin, g->holder_slot));
            }
        }
        if (!g->waiting_regen) continue;
        if (b->time >= g->regen_at - 1e-9) {
            g->waiting_regen = false;
            if (opb_valid_slot(b, g->holder_slot) && b->units[g->holder_slot].alive &&
                b->units[g->holder_slot].deploy_seq == g->holder_seq &&
                !sh_kit_has_buff(b, g->holder_slot, "lin:glass")) {
                if (g->holder_slot == slot || sh_kit_skill_active(sh_kit_runtime_for_battle(b), slot)) {
                    lin_glass_raise(b, lin, g->holder_slot);
                }
            }
        }
    }
}

static bool kit_char_4080_lin(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opb_sel_skill(ctx, "skchr_lin_1", "skchr_lin_2", "skchr_lin_3", 3);
    OpbUnitAux *aux = opb_aux_init(b, u);
    if (aux) { aux->ai[0] = sel; aux->ai[3] = -1; aux->ab[3] = false; }

    lin_phalanx_skill_off(b, u);
    if (sh_kit_unit_up(u)) lin_glass_raise(b, u, u->slot);

    opb_hook(ctx, SH_HOOK_DEPLOY, lin_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_HP_DAMAGE, lin_on_hp_dmg, (void *)(intptr_t)u->slot, 50, false);
    opb_hook(ctx, SH_HOOK_DAMAGED, lin_on_damaged, (void *)(intptr_t)u->slot, 50, false);
    opb_hook(ctx, SH_HOOK_KILL, lin_on_kill, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_ATTACK, lin_on_attack, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_HIT, lin_on_hit, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_TICK, lin_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.50);
        sb.bat_pct = opb_skill_bat_mod(b, u, sh_kit_bb(u, "base_attack_time", 1.0));
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_SEARCH, SH_SP_TIME,
            opb_sp_cost(u, 5.0), opb_init_sp(u, 0.0), 0.0, &sb, lin_s1_start, lin_s1_end, NULL, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.aspd = sh_kit_bb(u, "attack_speed", 40.0);
        sb.taunt = sh_kit_bb(u, "taunt_level", -1.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SEARCH, SH_SP_TIME,
            opb_sp_cost(u, 30.0), opb_init_sp(u, 15.0), opb_dur(u, 25.0), &sb,
            lin_s2_start, lin_s2_end, lin_s2_tick, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.80);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_CUSTOM_RANGE, SH_SP_TIME,
            opb_sp_cost(u, 32.0), opb_init_sp(u, 20.0), opb_dur(u, 28.0), &sb,
            lin_s3_start, lin_s3_end, NULL, NULL);
        if (sk) {
            sk->no_range_extend = true;
            opb_set_trigger_grid(sk, OPB_GRID_X2, 21);
        }
    }
    return true;
}

/* =========================================================================
 * Operator 13: char_2023_ling (令 — Summoner Supporter)
 * ========================================================================= */

static void ling_t2_on_soul_leave(ShBattle *b, ShUnit *u) {
    if (!sh_kit_unit_up(u)) return;
    double sp = sh_kit_talent_bb(u, 1, "sp", 4.0);
    double atk = sh_kit_talent_bb(u, 1, "atk", 0.03);
    int32_t cap = (int32_t)floor(sh_kit_talent_bb(u, 1, "max_stack_cnt", 5.0));
    if (sp > 0.0) sh_kit_grant_sp(sh_kit_runtime_for_battle(b), u->slot, sp, SH_SP_REASON_GRANT);
    if (atk > 0.0) {
        ShKitBuffSpec bs = {0};
        bs.atk_pct = atk;
        bs.stacks = 1;
        bs.max_stacks = cap > 1 ? cap : 5;
        bs.refresh = SH_REFRESH_STACK;
        sh_kit_add_buff(b, u->slot, u->slot, "ling:t2", &bs);
    }
}

static void ling_evolve_soul3(ShBattle *b, int32_t sslot, int32_t owner_slot) {
    if (!opb_valid_slot(b, sslot)) return;
    ShUnit *s = &b->units[sslot];
    ShKitBuffSpec ev = {0};
    ev.hp_pct = 1.0;
    ev.atk_pct = 0.80;
    ev.def_pct = 0.80;
    ev.res_mul = 2.0;
    ev.bat_pct = opb_skill_bat_mod(b, s, 0.8);
    ev.block_cnt = 2.0;
    sh_kit_add_buff(b, sslot, owner_slot, "ling:soul3:advanced", &ev);
    ShAttackProfile *sp = opb_profile_mut(b, s);
    if (sp) sp->dmg_type = SH_DMG_ARTS;
    s->hp = sh_unit_stats_fast(b, s)->max_hp;
}

static void ling_spawn_soul(ShKitRuntime *rt, ShBattle *b, ShUnit *u, OpbUnitAux *aux) {
    if (!rt || !b || !u || !aux || !sh_kit_unit_up(u)) return;
    if (!opb_is_synthetic_arena(rt, u->slot)) return;
    int32_t deck_idx = aux->ai[1];
    if (deck_idx < 0 || deck_idx >= rt->deck_count) return;
    ShSummonDeck *dk = &rt->decks[deck_idx];
    if (dk->held <= 0) return;
    int32_t standing = 0;
    for (int32_t i = 0; i < aux->tok_count; i++) {
        if (opb_valid_slot(b, aux->tok_slots[i]) && sh_kit_unit_up(&b->units[aux->tok_slots[i]])) standing++;
    }
    if (standing >= dk->max_deployed) return;

    int32_t sel = aux->ai[0];
    int32_t r = 0, c = 0;
    bool ranged = (sel == 2);
    if (!sh_kit_free_tile_around(b, u, ranged, !ranged, &r, &c)) return;

    ShTokenSpec sp;
    sh_token_spec_init(&sp, ranged ? SH_TOK_SUMMON_RANGED : SH_TOK_SUMMON_MELEE);
    sp.ground = !ranged;
    sp.leaves_with_owner = true;
    sp.base.max_hp = sel == 3 ? 3800.0 : (sel == 1 ? 2600.0 : 1800.0);
    sp.base.atk = sel == 3 ? 850.0 : (sel == 1 ? 650.0 : 580.0);
    sp.base.def = sel == 3 ? 400.0 : 250.0;
    sp.base.res = 10.0;
    sp.base.block_cnt = sel == 3 ? 2.0 : (sel == 1 ? 1.0 : 0.0);
    sp.base.bat = sel == 3 ? 1.5 : 1.25;
    sp.base.aspd = 100.0;
    sp.profile.dmg_type = ranged ? SH_DMG_ARTS : SH_DMG_PHYS;
    sp.profile.ranged = ranged;
    sp.profile.can_hit_fly = ranged;
    sp.profile.max_targets = sel == 3 ? 2 : 1;
    sp.profile.dmg_mul = 1.0;

    int32_t sslot = sh_kit_spawn_token(rt, u->slot, dk->token_id, r, c, (ShDir)u->dir, &sp);
    if (sslot >= 0) {
        dk->held--;
        ShKitBuffSpec nh = {0};
        nh.flags = SH_FLAG_NO_HEAL;
        nh.persist = true;
        sh_kit_add_buff(b, sslot, u->slot, "ling:soul:abnormal", &nh);
        /* S3 Soul3 merge check with another adjacent basic soul3 */
        if (sel == 3) {
            for (int32_t i = 0; i < aux->tok_count; i++) {
                int32_t oslot = aux->tok_slots[i];
                if (opb_valid_slot(b, oslot) && sh_kit_unit_up(&b->units[oslot]) &&
                    !sh_kit_has_buff(b, oslot, "ling:soul3:advanced") &&
                    sh_kit_cheb_dist(&b->units[oslot], &b->units[sslot]) <= 1) {
                    ling_evolve_soul3(b, oslot, u->slot);
                    sh_token_retreat(&rt->tokens, b, sslot, true);
                    ling_t2_on_soul_leave(b, u);
                    return;
                }
            }
        }
        if (aux->tok_count < 8) {
            aux->tok_slots[aux->tok_count] = sslot;
            aux->tok_timers[aux->tok_count] = b->time;
            aux->tok_count++;
        }
    }
}

static void ling_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (aux && aux->ai[1] >= 0) sh_kit_summon_deck_gain(rt, aux->ai[1], (int32_t)floor(sh_kit_bb(u, "cnt", 1.0)));
    if (!aux) return;
    ShKitBuffSpec sb = {0};
    sb.atk_pct = sh_kit_bb(u, "atk", 0.60);
    sb.aspd = sh_kit_bb(u, "attack_speed", 60.0);
    for (int32_t i = 0; i < aux->tok_count; i++) {
        int32_t sslot = aux->tok_slots[i];
        if (!opb_valid_slot(b, sslot) || !sh_kit_unit_up(&b->units[sslot])) continue;
        sh_kit_add_buff(b, sslot, u->slot, "ling:s1:soul", &sb);
        ShAttackProfile *sp = opb_profile_mut(b, &b->units[sslot]);
        if (sp) sp->dmg_type = SH_DMG_ARTS;
    }
}

static void ling_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    for (int32_t i = 0; i < aux->tok_count; i++) {
        int32_t sslot = aux->tok_slots[i];
        if (!opb_valid_slot(b, sslot)) continue;
        sh_kit_remove_buff_tag(b, sslot, "ling:s1:soul");
        ShAttackProfile *sp = opb_profile_mut(b, &b->units[sslot]);
        if (sp) sp->dmg_type = SH_DMG_PHYS;
    }
}

static void ling_s2_recycle_cb(ShBattle *b, uint32_t sid, int32_t fc, void *ud) {
    (void)sid; (void)fc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!opb_valid_slot(b, slot) || !sh_kit_unit_up(&b->units[slot])) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux) return;
    double hpr = sh_kit_bb(u, "hp_ratio", 0.50);
    for (int32_t i = 0; i < aux->tok_count; i++) {
        int32_t sslot = aux->tok_slots[i];
        if (!opb_valid_slot(b, sslot) || !sh_kit_unit_up(&b->units[sslot])) continue;
        if (opb_hp_ratio(b, &b->units[sslot]) < hpr - 1e-9) {
            sh_kit_summon_deck_recall(rt, aux->ai[1], sslot);
            ling_t2_on_soul_leave(b, u);
        }
    }
}

static void ling_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    int32_t max_t = (int32_t)floor(sh_kit_bb(u, "value", 2.0));
    double sc = sh_kit_bb(u, "atk_scale", 3.5);
    double bind_dur = sh_kit_bb(u, "ling_s2_unmovable.duration", 3.0);
    int32_t foes[16];
    int32_t fn = sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, max_t, true, false, foes);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
    o.is_skill = true;
    for (int32_t i = 0; i < fn; i++) {
        sh_kit_deal_damage(b, u->slot, foes[i], &o);
        if (b->units[foes[i]].alive && bind_dur > 0.0) sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_BIND, bind_dur, 0.0);
    }
    if (aux) {
        for (int32_t i = 0; i < aux->tok_count; i++) {
            int32_t sslot = aux->tok_slots[i];
            if (!opb_valid_slot(b, sslot) || !sh_kit_unit_up(&b->units[sslot])) continue;
            int32_t sfoes[16];
            int32_t sfn = sh_kit_pick_n_targets(b, sslot, NULL, 0, SH_SORT_NEAREST_GOAL, max_t, true, false, sfoes);
            for (int32_t j = 0; j < sfn; j++) {
                sh_kit_deal_damage(b, sslot, sfoes[j], &o);
                if (b->units[sfoes[j]].alive && bind_dur > 0.0) sh_kit_apply_status(b, sfoes[j], sslot, SH_STATUS_BIND, bind_dur, 0.0);
            }
            b->units[sslot].atk_cd = sh_unit_stats_fast(b, &b->units[sslot])->interval;
        }
    }
    if (b->hooks) sh_sched_after(b->hooks, b->time, 1.2, ling_s2_recycle_cb, (void *)(intptr_t)u->slot, u->slot, false);
}

static void ling_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    ShKitBuffSpec sb = {0};
    sb.atk_pct = sh_kit_bb(u, "atk", 1.0);
    sb.def_pct = sh_kit_bb(u, "def", 1.0);
    for (int32_t i = 0; i < aux->tok_count; i++) {
        int32_t sslot = aux->tok_slots[i];
        if (!opb_valid_slot(b, sslot) || !sh_kit_unit_up(&b->units[sslot])) continue;
        sh_kit_add_buff(b, sslot, u->slot, "ling:s3:soul", &sb);
        aux->tok_timers[i] = b->time + sh_kit_bb(u, "interval", 0.5);
    }
}

static void ling_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)dt; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    double iv = sh_kit_bb(u, "interval", 0.5);
    double sc = sh_kit_bb(u, "atk_scale", 0.25);
    if (iv < 0.05) iv = 0.05;
    for (int32_t i = 0; i < aux->tok_count; i++) {
        int32_t sslot = aux->tok_slots[i];
        if (!opb_valid_slot(b, sslot) || !sh_kit_unit_up(&b->units[sslot])) continue;
        if (b->time + 1e-9 >= aux->tok_timers[i]) {
            aux->tok_timers[i] += iv;
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 0.0);
            o.flat_amount = sh_unit_stats_fast(b, u)->atk * sc;
            o.is_skill = true;
            o.is_splash = true;
            o.bypass_dodge = true;
            int32_t foes[32];
            int32_t fn = sh_kit_enemies_in_range(b, sslot, OPB_GRID_X5, 5, false, true, false, foes, 32);
            for (int32_t j = 0; j < fn; j++) sh_kit_deal_damage(b, u->slot, foes[j], &o);
        }
    }
}

static void ling_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (aux && r != SH_SK_END_DEATH && aux->ai[1] >= 0) {
        sh_kit_summon_deck_gain(rt, aux->ai[1], (int32_t)floor(sh_kit_bb(u, "cnt", 1.0)));
    }
    if (!aux) return;
    for (int32_t i = 0; i < aux->tok_count; i++) {
        if (opb_valid_slot(b, aux->tok_slots[i])) sh_kit_remove_buff_tag(b, aux->tok_slots[i], "ling:s3:soul");
    }
}

static void ling_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || !sh_kit_unit_up(u)) return;
    double dt = hc && hc->dt > 0.0 ? hc->dt : b->dt;
    aux->af[0] += dt;
    if (aux->af[0] >= 0.25) {
        aux->af[0] = 0.0;
        ling_spawn_soul(sh_kit_runtime_for_battle(b), b, u, aux);
    }
}

static void ling_on_death(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || hc->unit_slot == slot) return;
    for (int32_t i = 0; i < aux->tok_count; i++) {
        if (aux->tok_slots[i] == hc->unit_slot) {
            ling_t2_on_soul_leave(b, u);
            break;
        }
    }
}

static bool kit_char_2023_ling(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opb_sel_skill(ctx, "skchr_ling_1", "skchr_ling_2", "skchr_ling_3", 3);
    int32_t extra = opb_has_mod(ctx, "uniequip_002_ling", 1) ? (int32_t)floor(sh_kit_trait_bb(u, "cnt", 3.0)) : 0;
    int32_t max_dep = opb_has_mod(ctx, "uniequip_002_ling", 2) ? 4 : 3;
    int32_t cnt = (int32_t)floor(sh_kit_talent_bb(u, 0, "cnt", 5.0));
    const char *tid = sel == 1 ? "token_10020_ling_soul1" :
                      sel == 2 ? "token_10020_ling_soul2" : "token_10020_ling_soul3";
    int32_t didx = sh_kit_summon_deck_init(ctx->rt, u->slot, tid, cnt + extra, cnt, cnt + extra, max_dep);
    OpbUnitAux *aux = opb_aux_init(b, u);
    if (aux) { aux->ai[0] = sel; aux->ai[1] = didx; }

    opb_hook(ctx, SH_HOOK_TICK, ling_on_tick, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_DEATH, ling_on_death, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.60);
        sb.aspd = sh_kit_bb(u, "attack_speed", 60.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 30.0), opb_init_sp(u, 15.0), opb_dur(u, 25.0), &sb,
            ling_s1_start, ling_s1_end, NULL, NULL);
    } else if (sel == 2) {
        opb_setup_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 15.0), opb_init_sp(u, 10.0), opb_max_charges(u, 2),
            false, ling_s2_start, NULL, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.00);
        sb.def_pct = sh_kit_bb(u, "def", 1.00);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 45.0), opb_init_sp(u, 25.0), opb_dur(u, 30.0), &sb,
            ling_s3_start, ling_s3_end, ling_s3_tick, NULL);
    }
    return true;
}

/* =========================================================================
 * Operator 14: char_322_lmlee (老鲤 — Merchant Specialist)
 * ========================================================================= */

static void lmlee_burst_mark(ShBattle *b, ShUnit *u, OpbUnitAux *aux, bool use_saved_atk) {
    if (!aux || !aux->ab[0]) return;
    aux->ab[0] = false;
    int32_t tslot = aux->ai[1];
    if (!opb_valid_slot(b, tslot)) return;
    ShUnit *t = &b->units[tslot];
    char mkey[48];
    snprintf(mkey, sizeof(mkey), "lmlee:mark:%d", u->id);
    sh_kit_remove_buff_tag(b, tslot, mkey);
    double base_sc = sh_kit_bb(u, "default_atk_scale", 1.5);
    double fac_sc = sh_kit_bb(u, "factor_atk_scale", 0.15);
    double atk = use_saved_atk ? aux->af[1] : sh_unit_stats_fast(b, u)->atk;
    double amt = atk * (base_sc + (double)aux->ai[2] * fac_sc);
    if (amt > 0.0) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 0.0);
        o.flat_amount = amt;
        o.is_skill = true;
        aux->ab[3] = true;
        sh_kit_deal_splash(b, u->slot, t->x, t->y, 1.0, &o, true, false, 64, NULL);
        aux->ab[3] = false;
    }
}

static void lmlee_s2_expire_cb(ShBattle *b, uint32_t sid, int32_t fc, void *ud) {
    (void)sid; (void)fc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!opb_valid_slot(b, slot)) return;
    OpbUnitAux *aux = opb_aux_get(b, &b->units[slot], false);
    if (aux && aux->ab[0] && b->time >= aux->af[2] - 1e-6) {
        lmlee_burst_mark(b, &b->units[slot], aux, false);
    }
}

static void lmlee_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (!aux) return;
    if (aux->ab[0]) lmlee_burst_mark(b, u, aux, false);
    int32_t tg[1];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, tg) <= 0) return;
    double dur = sh_kit_bb(u, "paper_duration", 5.0);
    aux->ab[0] = true;
    aux->ai[1] = tg[0];
    aux->ai[2] = 0; /* hit count */
    aux->af[1] = sh_unit_stats_fast(b, u)->atk;
    aux->af[2] = b->time + dur;
    ShKitBuffSpec mb = {0};
    mb.taunt = sh_kit_bb(u, "taunt_level", 1.0);
    char mkey[48];
    snprintf(mkey, sizeof(mkey), "lmlee:mark:%d", u->id);
    sh_kit_add_timed_buff(b, tg[0], u->slot, mkey, dur + 0.1, &mb);
    if (b->hooks) sh_sched_after(b->hooks, b->time, dur, lmlee_s2_expire_cb, (void *)(intptr_t)u->slot, u->slot, false);
}

static void lmlee_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opb_apply_range(b, u, OPB_GRID_X4, 9);
}

static void lmlee_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    opb_restore_range(b, u);
}

/* Waive generic paused-timer SH_SUBPROF_MERCHANT pay so Lee's scheduled every(iv) drives upkeep faithfully. */
static void lmlee_on_merchant_pay(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot) return;
    hc->cancel = true;
}

static void lmlee_merchant_sched_cb(ShBattle *b, uint32_t sid, int32_t fc, void *ud) {
    (void)sid; (void)fc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!u->alive || !u->deployed) return;
    int32_t pidx = u->player_idx >= 0 ? u->player_idx : 0;
    if (pidx >= b->player_count) return;

    double base_cost = fabs(sh_kit_trait_bb(u, "cost", -3.0));
    double extra_cost = fabs(sh_kit_talent_bb(u, 1, "extra_cost", 5.0));
    double dp = b->players[pidx].dp;
    double cost = base_cost;
    /* T2: if DP >= extra_cost (with 1e-9 tolerance) and no guard held, pay extra_cost and gain guard */
    if (!sh_kit_has_buff(b, slot, "lmlee:guard") && extra_cost > 0.0 && dp + 1e-9 >= extra_cost) {
        cost = extra_cost;
        ShKitBuffSpec gb = {0};
        sh_kit_add_buff(b, slot, slot, "lmlee:guard", &gb);
    }

    /* Strict IEEE-754 DP check (dp >= cost) for both MER-Y stack and payment/auto-retreat */
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (b->players[pidx].dp >= cost) {
        double ma = opb_hidden_bb(rt, u, "atk", 0.0);
        int32_t cap = (int32_t)floor(opb_hidden_bb(rt, u, "max_stack_cnt", 5.0));
        if (ma > 0.0) {
            ShKitBuffSpec mb = {0};
            mb.atk_pct = ma;
            mb.stacks = 1;
            mb.max_stacks = cap > 1 ? cap : 5;
            mb.refresh = SH_REFRESH_STACK;
            sh_kit_add_buff(b, slot, slot, "trait:lmlee:merY", &mb);
        }
        b->players[pidx].dp -= cost;
        if (b->players[pidx].dp < 0.0) b->players[pidx].dp = 0.0;
    } else {
        sh_kit_retreat_self(rt, b, slot, -1.0);
    }
}

static void lmlee_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (!aux || !sh_kit_unit_up(u)) return;

    /* T1 Harmony Brings Wealth: ASPD +/- while blocking, x2 if alone enemies in X4 */
    if (u->blocking_count > 0 && u->ally_idx >= 0 && b->ally_ranges) {
        int32_t foes[32];
        int32_t fn = sh_kit_enemies_in_range(b, slot, OPB_GRID_X4, 9, true, false, false, foes, 32);
        int32_t alone = (int32_t)floor(sh_kit_talent_bb(u, 0, "cnt", 1.0));
        if (alone < 1) alone = 1;
        double k = (fn == alone) ? 2.0 : 1.0;
        double s_as = sh_kit_talent_bb(u, 0, "lmlee_t_1[self].attack_speed", 15.0) * k;
        double f_as = sh_kit_talent_bb(u, 0, "lmlee_t_1[enemy].attack_speed", -15.0) * k;
        ShKitBuffSpec sb = {0};
        sb.aspd = s_as;
        sh_kit_add_buff(b, slot, slot, "talent:lmlee:self", &sb);
        const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
        char fkey[48];
        snprintf(fkey, sizeof(fkey), "talent:lmlee:foe:%d", u->id);
        for (int32_t i = 0; i < u->blocking_count; i++) {
            int32_t eslot = ar->blocking[i];
            if (opb_valid_slot(b, eslot) && b->units[eslot].alive) {
                ShKitBuffSpec fb = {0};
                fb.aspd = f_as;
                sh_kit_add_timed_buff(b, eslot, slot, fkey, 0.1, &fb);
            }
        }
    } else {
        sh_kit_remove_buff_tag(b, slot, "talent:lmlee:self");
    }

    if (aux->ab[0] && opb_valid_slot(b, aux->ai[1])) {
        aux->ab[1] = (b->units[aux->ai[1]].blocked_by == slot);
        aux->af[1] = sh_unit_stats_fast(b, u)->atk;
    }
}

static void lmlee_on_before_status(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->target_slot != slot || hc->cancel) return;
    if ((hc->status == SH_STATUS_STUN || hc->status == SH_STATUS_FREEZE) &&
        sh_kit_has_buff(b, slot, "lmlee:guard")) {
        hc->cancel = true;
        sh_kit_remove_buff_tag(b, slot, "lmlee:guard");
        double stun = sh_kit_talent_bb(&b->units[slot], 1, "stun", 3.0);
        if (stun > 0.0 && opb_valid_slot(b, hc->source_slot) &&
            b->units[hc->source_slot].side == SH_SIDE_ENEMY && b->units[hc->source_slot].alive) {
            sh_kit_apply_status(b, hc->source_slot, slot, SH_STATUS_STUN, stun, 0.0);
        }
    }
}

static void lmlee_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux) return;

    /* S3 outside-range dodge */
    if (hc->target_slot == slot && aux->ai[0] == 3 && sh_kit_skill_active(rt, slot) &&
        (hc->dmg_type == SH_DMG_PHYS || hc->dmg_type == SH_DMG_ARTS)) {
        bool in_r = opb_valid_slot(b, hc->source_slot) && opb_unit_in_range(b, u, &b->units[hc->source_slot]);
        if (!in_r && sh_rng_chance(&b->rng, sh_kit_bb(u, "prob", 0.70))) hc->cancel = true;
    }

    /* S3 push other enemies in range on attack */
    if (hc->source_slot == slot && aux->ai[0] == 3 && sh_kit_skill_active(rt, slot)) {
        double p = sh_kit_bb(u, "attack@prob_knockback", 1.0);
        int32_t force = (int32_t)floor(sh_kit_bb(u, "attack@force", 0.0));
        if (p > 0.0 && (p >= 1.0 || sh_rng_chance(&b->rng, p))) {
            int32_t foes[32];
            int32_t fn = sh_kit_enemies_in_range(b, slot, NULL, 0, true, false, false, foes, 32);
            for (int32_t i = 0; i < fn; i++) {
                if (foes[i] != hc->target_slot && b->units[foes[i]].alive) {
                    sh_kit_push_from(b, slot, foes[i], u->x, u->y, force, false, false);
                }
            }
        }
    }
}

static void lmlee_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || !aux->ab[0] || aux->ab[3] || hc->target_slot != aux->ai[1]) return;
    if (hc->dmg_type == SH_DMG_ELEMENTAL) return;
    int32_t who = opb_valid_slot(b, hc->source_slot) ? hc->source_slot : hc->credit_slot;
    if (opb_valid_slot(b, who) && b->units[who].side == SH_SIDE_ALLY) {
        int32_t max_n = (int32_t)floor(sh_kit_bb(u, "max_stack_cnt", 20.0));
        if (max_n < 1) max_n = 1;
        aux->ai[2]++;
        if (aux->ai[2] >= max_n) lmlee_burst_mark(b, u, aux, false);
    }
}

static void lmlee_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    int32_t pidx = u->player_idx >= 0 ? u->player_idx : 0;
    if (pidx < b->player_count && b->players[pidx].dp < 0.0) {
        b->players[pidx].dp = 0.0;
    }
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (aux) aux->ab[2] = false;
}

static void lmlee_on_death(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || !aux->ab[0]) return;
    if (hc->unit_slot == aux->ai[1]) {
        /* Target died: only burst if killed (not leaked!) */
        if (hc->source_slot >= 0) lmlee_burst_mark(b, u, aux, false);
        else { aux->ab[0] = false; aux->ai[1] = -1; aux->ai[2] = 0; }
    } else if (hc->unit_slot == slot) {
        /* Lee left: burst only if killed or retreating while blocking the marked target */
        bool killed = (hc->source_slot >= 0);
        if (killed || aux->ab[1]) lmlee_burst_mark(b, u, aux, true);
        else { aux->ab[0] = false; aux->ai[1] = -1; aux->ai[2] = 0; }
    }
}

static bool kit_char_322_lmlee(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opb_sel_skill(ctx, "skchr_lmlee_1", "skchr_lmlee_2", "skchr_lmlee_3", 3);
    OpbUnitAux *aux = opb_aux_init(b, u);
    if (aux) aux->ai[0] = sel;

    opb_hook(ctx, SH_HOOK_DEPLOY, lmlee_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_TICK, lmlee_on_tick, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_MERCHANT_PAY, lmlee_on_merchant_pay, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_BEFORE_STATUS, lmlee_on_before_status, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_HIT, lmlee_on_hit, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_DAMAGED, lmlee_on_damaged, (void *)(intptr_t)u->slot, -20, false);
    opb_hook(ctx, SH_HOOK_DEATH, lmlee_on_death, (void *)(intptr_t)u->slot, 5, false);

    if (b->hooks) {
        double pay_iv = sh_kit_trait_bb(u, "interval", 3.0);
        if (pay_iv <= 0.0) pay_iv = 3.0;
        sh_sched_every(b->hooks, b->time, pay_iv, lmlee_merchant_sched_cb,
                       (void *)(intptr_t)u->slot, u->slot, false);
    }

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.65);
        sb.dodge_arts = sh_kit_bb(u, "prob", 0.50);
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            opb_sp_cost(u, 15.0), opb_init_sp(u, 0.0), 0.0, &sb, NULL, NULL, NULL, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec pb = {0};
        pb.aspd = sh_kit_bb(u, "attack_speed", 15.0);
        sh_kit_add_buff(b, u->slot, u->slot, "skill:lmlee:s2passive", &pb);
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 10.0), opb_init_sp(u, 5.0), false, lmlee_s2_start, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.60);
        sb.def_pct = sh_kit_bb(u, "def", 0.60);
        sb.taunt = sh_kit_bb(u, "taunt_level", 1.0);
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            opb_sp_cost(u, 12.0), opb_init_sp(u, 0.0), 0.0, &sb, lmlee_s3_start, lmlee_s3_end, NULL, NULL);
    }
    return true;
}

/* =========================================================================
 * Operator 15: char_4133_logos (逻各斯 — Core Caster)
 * ========================================================================= */

static void logos_lexicon(ShBattle *b, ShUnit *u) {
    if (!sh_kit_unit_up(u)) return;
    double prob = sh_kit_talent_bb(u, 0, "prob", 0.65);
    double sc = sh_kit_talent_bb(u, 0, "atk_scale", 0.60);
    double slug = sh_kit_talent_bb(u, 0, "sluggish", 0.8);
    double elem_sc = sh_kit_talent_bb(u, 0, "element_atk_scale", 0.0);
    int32_t emit = (int32_t)floor(sh_kit_talent_bb(u, 0, "emit_count", 1.0));
    if (emit < 1) emit = 1;
    if (prob <= 0.0 || sc <= 0.0) return;

    int32_t foes[64];
    for (int32_t k = 0; k < emit; k++) {
        if (!sh_kit_unit_up(u) || !sh_rng_chance(&b->rng, prob)) continue;
        int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, 64);
        if (fn <= 0) continue;
        int32_t pick = sh_kit_pick_random_target(b, foes, fn);
        if (!opb_valid_slot(b, pick)) continue;
        ShUnit *t = &b->units[pick];
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
        o.is_talent = true;
        OpbUnitAux *aux = opb_aux_get(b, u, false);
        if (aux) aux->ab[0] = true;
        sh_kit_deal_damage(b, u->slot, t->slot, &o);
        if (aux) aux->ab[0] = false;
        if (t->alive && slug > 0.0) sh_kit_apply_status(b, t->slot, u->slot, SH_STATUS_SLUGGISH, slug, 0.0);
        if (elem_sc > 0.0 && t->alive && opb_unit_in_burst(b, t, SH_STATUS_APOPTOSIS_BURST)) {
            ShKitDmgOpts eo;
            sh_kit_dmg_opts_default(&eo, SH_DMG_ELEMENTAL, elem_sc);
            eo.is_talent = true;
            eo.bypass_dodge = true;
            if (aux) aux->ab[0] = true;
            sh_kit_deal_damage(b, u->slot, t->slot, &eo);
            if (aux) aux->ab[0] = false;
        }
    }
}

static void logos_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opb_apply_range(b, u, OPB_GRID_3_3, 12);
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (aux) aux->id_count = 0; /* tried set */
}

static void logos_s1_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)dt; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || !sh_kit_unit_up(u)) return;
    int32_t foes[64];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, 64);

    /* Prune tried IDs no longer in range */
    int32_t kept = 0;
    for (int32_t i = 0; i < aux->id_count; i++) {
        bool still_in = false;
        for (int32_t j = 0; j < fn; j++) {
            if (b->units[foes[j]].id == aux->ids[i]) { still_in = true; break; }
        }
        if (still_in) aux->ids[kept++] = aux->ids[i];
    }
    aux->id_count = kept;

    double thr = sh_kit_bb(u, "attack@kill_atk_scale", 1.5) * sh_unit_stats_fast(b, u)->atk;
    double kdmg = sh_kit_bb(u, "attack@kill_damage", 9999999.0);
    for (int32_t i = 0; i < fn; i++) {
        ShUnit *e = &b->units[foes[i]];
        if (!e->alive || e->hp >= thr || opb_id_has(aux, e->id) || opb_id2_has(aux, e->id)) continue;
        opb_id_add(aux, e->id, 0.0, 0);
        double left_hp = e->hp;
        ShKitDmgOpts ko;
        sh_kit_dmg_opts_default(&ko, SH_DMG_TRUE, 0.0);
        ko.flat_amount = kdmg;
        ko.is_skill = true;
        ko.bypass_dodge = true;
        sh_kit_deal_damage(b, u->slot, e->slot, &ko);
        if (e->alive) {
            opb_id2_add(aux, e->id);
        } else {
            logos_lexicon(b, u);
        }
        /* Follow-up arts damage equal to victim's remaining HP to another random enemy in range */
        int32_t others[64];
        int32_t on = 0;
        for (int32_t j = 0; j < fn; j++) {
            if (foes[j] != e->slot && b->units[foes[j]].alive) others[on++] = foes[j];
        }
        if (on > 0 && left_hp > 0.0) {
            int32_t pick = sh_kit_pick_random_target(b, others, on);
            if (opb_valid_slot(b, pick)) {
                ShKitDmgOpts fo;
                sh_kit_dmg_opts_default(&fo, SH_DMG_ARTS, 0.0);
                fo.flat_amount = left_hp;
                fo.is_skill = true;
                aux->ab[1] = true;
                sh_kit_deal_damage(b, u->slot, pick, &fo);
                aux->ab[1] = false;
            }
        }
        if (!sh_kit_unit_up(u)) return;
    }
}

static void logos_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    opb_restore_range(b, u);
}

static void logos_s2_unlock(ShBattle *b, ShUnit *u, OpbUnitAux *aux) {
    if (!aux || aux->ai[1] < 0) return;
    if (opb_valid_slot(b, aux->ai[1])) sh_kit_remove_buff_tag(b, aux->ai[1], "logos:lockSlow");
    aux->ai[1] = -1;
    aux->ai[2] = 0;
    (void)u;
}

static void logos_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opb_save_profile(b, u);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) p->projectile_speed = 0.0; /* S2 beam: instant hit */
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (aux) { aux->ai[1] = -1; aux->ai[2] = 0; aux->af[0] = -1.0; }
}

static void logos_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)dt; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    double lock_iv = sh_kit_bb(u, "attack@cooldown", 0.5);
    if (aux->ai[1] >= 0) {
        bool ok = opb_can_act(b, u) && opb_valid_slot(b, aux->ai[1]) && b->units[aux->ai[1]].alive &&
                  (aux->af[0] < 0.0 || b->time - aux->af[0] <= lock_iv + 0.1 + 1e-9);
        if (!ok) logos_s2_unlock(b, u, aux);
    }
    if (!opb_can_act(b, u)) return;
    if (aux->af[0] < 0.0) {
        if (u->atk_cd > lock_iv) u->atk_cd = lock_iv;
    } else {
        double left = aux->af[0] + lock_iv - b->time;
        u->atk_cd = left > 1e-6 ? left + b->dt : 0.0;
    }
}

static void logos_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    logos_s2_unlock(b, u, opb_aux_get(b, u, false));
    opb_restore_profile(b, u);
}

static void logos_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opb_save_profile(b, u);
    opb_apply_range(b, u, OPB_GRID_LOGOS_S3, 18);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) {
        int32_t mt = (int32_t)floor(sh_kit_bb(u, "attack@max_target", 4.0));
        p->max_targets = mt > 1 ? mt : 4;
    }
}

static void logos_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)dt; (void)ud;
    double scale = sh_kit_bb(u, "projectile_move_scale", 0.05);
    for (int32_t i = 0; i < b->projectile_count; i++) {
        ShProjectile *pr = &b->projectiles[i];
        if (!pr->alive || !opb_valid_slot(b, pr->source_slot)) continue;
        if (b->units[pr->source_slot].side != SH_SIDE_ENEMY) continue;
        int32_t r = sh_js_round_i32_fast(pr->y), c = sh_js_round_i32_fast(pr->x);
        if (opb_tile_in_unit_range(b, u, r, c)) {
            if (pr->speed > 1.0) pr->speed *= scale;
            if (pr->max_age < pr->age + 1.0) pr->max_age = pr->age + 1.0;
        }
    }
}

static void logos_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)ud;
    if (r != SH_SK_END_DEATH && !(sh_unit_stats_fast(b, u)->flags & SH_FLAG_DISARM)) {
        for (int32_t i = 0; i < b->projectile_count; i++) {
            ShProjectile *pr = &b->projectiles[i];
            if (!pr->alive || !opb_valid_slot(b, pr->source_slot)) continue;
            if (b->units[pr->source_slot].side != SH_SIDE_ENEMY) continue;
            int32_t pr_r = sh_js_round_i32_fast(pr->y), pr_c = sh_js_round_i32_fast(pr->x);
            if (opb_tile_in_unit_range(b, u, pr_r, pr_c)) pr->alive = false;
        }
    }
    opb_restore_range(b, u);
    opb_restore_profile(b, u);
}

static void logos_on_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux) aux->af[0] = b->time;
    /* T1 lexicon rolls once per target of the attack (up to max_targets during S3) */
    int32_t nt = 1;
    const ShAttackProfile *p = sh_unit_profile_ro(b, u);
    if (p && p->max_targets > 1) {
        int32_t foes[16];
        int32_t fn = sh_kit_enemies_in_range(b, slot, NULL, 0, true, false, false, foes, 16);
        nt = fn < p->max_targets ? fn : p->max_targets;
        if (nt < 1) nt = 1;
    }
    for (int32_t i = 0; i < nt; i++) logos_lexicon(b, u);
}

static void logos_on_dmg_calc(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opb_valid_slot(b, slot) || !opb_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *t = &b->units[hc->target_slot];
    if (t->side != SH_SIDE_ENEMY) return;

    /* T2 Soul Rend: RES -10 + artsAttackAddition +165 before mitigation */
    double dur = sh_kit_talent_bb(u, 1, "duration", 5.0);
    double res = sh_kit_talent_bb(u, 1, "magic_resistance", -10.0);
    double add = sh_kit_talent_bb(u, 1, "atk_addition", 165.0);
    if (dur > 0.0 && (add > 0.0 || res != 0.0)) {
        ShKitBuffSpec sr = {0};
        sr.res_flat = res;
        sr.arts_attack_addition = add;
        sr.value = add;
        sh_kit_add_timed_buff(b, t->slot, slot, "logos:soulRend", dur, &sr);
    }

    /* S2 scaling lock (attacks only, never T1 lexicon hits) */
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux && !aux->ab[0] && aux->ai[0] == 2 && sh_kit_skill_active(sh_kit_runtime_for_battle(b), slot)) {
        if (aux->ai[1] != t->slot) {
            logos_s2_unlock(b, u, aux);
            aux->ai[1] = t->slot;
            aux->ai[2] = 0;
        }
        double base2 = sh_kit_bb(u, "attack@atk_scale_base", 0.50);
        double delta2 = sh_kit_bb(u, "attack@atk_scale_delta", 0.25);
        int32_t max_n = (int32_t)floor(sh_kit_bb(u, "attack@max_stack_cnt", 10.0));
        hc->amount *= (base2 + delta2 * (double)aux->ai[2]);
        if (aux->ai[2] < max_n) aux->ai[2]++;
        double ms = sh_kit_bb(u, "attack@move_speed", -0.04);
        double mv = fmax(0.0, 1.0 + ms * (double)aux->ai[2]);
        ShKitBuffSpec sl = {0};
        sl.move_mul = mv;
        if (mv <= 1e-9) sl.zero_move_mul = true;
        sh_kit_add_timed_buff(b, t->slot, slot, "logos:lockSlow", sh_kit_bb(u, "attack@cooldown", 0.5) + 0.3, &sl);
    }
}

static void logos_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opb_valid_slot(b, slot) || !opb_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *t = &b->units[hc->target_slot];
    if (t->side != SH_SIDE_ENEMY) return;
    /* CCR-D: 8% of arts damage as Apoptosis element */
    double ep = opb_hidden_bb(sh_kit_runtime_for_battle(b), u, "ep_damage_ratio", 0.0);
    if (ep > 0.0 && hc->dmg_type == SH_DMG_ARTS && hc->amount > 0.0 && t->alive) {
        sh_kit_deal_elem(b, slot, t->slot, SH_ELEM_APOPTOSIS, hc->amount * ep, 0.0, SH_DMG_ELEMENTAL, NULL);
    }
    /* CCR-Y: +1 SP on elite/boss normal attack or lexicon hit (not S1 execute/perish) */
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    double sp = sh_kit_trait_bb(u, "sp", 0.0);
    if (sp > 0.0 && hc->dmg_type == SH_DMG_ARTS && !(aux && aux->ab[1]) && sh_kit_is_elite_or_boss(b, t)) {
        sh_kit_grant_sp(sh_kit_runtime_for_battle(b), slot, sp, SH_SP_REASON_GRANT);
    }
}

static bool kit_char_4133_logos(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opb_sel_skill(ctx, "skchr_logos_1", "skchr_logos_2", "skchr_logos_3", 3);
    OpbUnitAux *aux = opb_aux_init(b, u);
    if (aux) { aux->ai[0] = sel; aux->ai[1] = -1; }
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) { p->dmg_type = SH_DMG_ARTS; p->can_hit_fly = true; }

    opb_hook(ctx, SH_HOOK_ATTACK, logos_on_attack, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_DAMAGE_CALCULATE, logos_on_dmg_calc, (void *)(intptr_t)u->slot, 10, false);
    opb_hook(ctx, SH_HOOK_DAMAGED, logos_on_damaged, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.60);
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 50.0), opb_init_sp(u, 0.0), 0.0, &sb,
            logos_s1_start, logos_s1_end, logos_s1_tick, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.res_flat = sh_kit_bb(u, "magic_resistance", 25.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 25.0), opb_init_sp(u, 10.0), opb_dur(u, 20.0), &sb,
            logos_s2_start, logos_s2_end, logos_s2_tick, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.80);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            opb_sp_cost(u, 45.0), opb_init_sp(u, 30.0), opb_dur(u, 30.0), &sb,
            logos_s3_start, logos_s3_end, logos_s3_tick, NULL);
        opb_set_trigger_grid(sk, OPB_GRID_LOGOS_S3, 18);
    }
    return true;
}

/* =========================================================================
 * Operator 16: char_4217_makoto (结城理 — Dollkeeper Specialist)
 * ========================================================================= */

static void makoto_set_persona(ShBattle *b, ShUnit *u, OpbUnitAux *aux, int32_t kind) {
    /* kind: 1=orpheus, 2=thanatos, 3=thanatosEx, 4=orpheusEx */
    aux->ai[1] = kind;
    opb_save_profile(b, u);
    opb_apply_range(b, u, OPB_GRID_X1, 13);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) {
        p->ranged = true;
        p->can_hit_fly = false;
        p->dmg_type = SH_DMG_ARTS;
        p->no_attack = (kind == 4);
        if (kind == 1) {
            p->dmg_mul = sh_kit_bb(u, "attack@atk_scale", 1.4);
            p->max_targets = 1;
        } else if (kind == 2 || kind == 3) {
            p->dmg_mul = sh_kit_bb(u, "attack@atk_scale", 1.6);
            int32_t mt = (int32_t)floor(sh_kit_bb(u, "attack@max_target", 3.0));
            p->max_targets = mt > 1 ? mt : 3;
        }
    }
    ShKitBuffSpec pb = {0};
    pb.atk_pct = sh_kit_talent_bb(u, 0, "atk", 0.30);
    pb.hp_pct = sh_kit_talent_bb(u, 0, "max_hp_t1", 0.30) + sh_kit_trait_bb(u, "max_hp", 0.0);
    pb.bat_pct = opb_skill_bat_mod(b, u, sh_kit_talent_bb(u, 0, "base_attack_time", 0.3));
    if (kind == 3) pb.aspd = sh_kit_bb(u, "talent@attack_speed", 30.0);
    sh_kit_add_buff(b, u->slot, u->slot, "makoto:persona", &pb);
    if (kind == 4) {
        ShKitBuffSpec ox = {0};
        ox.block_cnt = sh_kit_bb(u, "attack@block_cnt", 3.0);
        ox.flags = SH_FLAG_DISARM;
        sh_kit_add_buff(b, u->slot, u->slot, "makoto:orpheusEx", &ox);
        u->hp = sh_unit_stats_fast(b, u)->max_hp;
    }
}

static void makoto_leave_persona(ShBattle *b, ShUnit *u, OpbUnitAux *aux, bool all_out) {
    if (!aux || aux->ai[1] == 0) return;
    aux->ai[1] = 0;
    sh_kit_remove_buff_tag(b, u->slot, "makoto:persona");
    sh_kit_remove_buff_tag(b, u->slot, "makoto:orpheusEx");
    opb_restore_profile(b, u);
    opb_restore_range(b, u);
    if (all_out && u->alive) {
        /* T2 S.E.E.S. Leader All-Out Attack */
        double sc = sh_kit_talent_bb(u, 1, "atk_scale", 3.5);
        if (sc > 0.0) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_TRUE, sc);
            o.is_skill = true;
            sh_kit_deal_in_range(b, u->slot, OPB_GRID_X1, 13, &o, true, false, 64, NULL);
        }
    }
}

static void makoto_enter_doll(ShBattle *b, ShUnit *u, OpbUnitAux *aux) {
    if (!aux) return;
    if (!aux->doll.in_doll) {
        aux->doll.in_doll = true;
        aux->doll.swap_left = aux->doll.swap_dur;
        aux->id_count = 0; /* executed set */
        double sl = sh_kit_talent_bb(u, 0, "sluggish", 3.0);
        if (sl > 0.0) {
            int32_t foes[64];
            int32_t fn = sh_kit_enemies_in_range(b, u->slot, OPB_GRID_X1, 13, true, false, false, foes, 64);
            for (int32_t i = 0; i < fn; i++) sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_SLUGGISH, sl, 0.0);
        }
        makoto_set_persona(b, u, aux, aux->ai[0] == 1 ? 1 : (aux->ai[0] == 2 ? 2 : 3));
        u->hp = sh_unit_stats_fast(b, u)->max_hp;
    } else if (aux->ai[1] == 3) {
        makoto_set_persona(b, u, aux, 4); /* Thanatos Ex -> Orpheus Ex */
    }
}

static void makoto_skill_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    makoto_enter_doll(b, u, opb_aux_get(b, u, true));
}

static void makoto_on_fatal(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || hc->prevented || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    if (!aux->doll.in_doll) {
        hc->prevented = true;
        makoto_enter_doll(b, u, aux);
    } else if (aux->ai[1] == 3) {
        hc->prevented = true;
        makoto_set_persona(b, u, aux, 4);
    }
}

static void makoto_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opb_valid_slot(b, slot) || !opb_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *t = &b->units[hc->target_slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || t->side != SH_SIDE_ENEMY) return;

    if (aux->ai[1] == 2) {
        /* Thanatos fear on hit */
        double prob = sh_kit_bb(u, "attack@prob", 0.50);
        double fd = sh_kit_bb(u, "attack@fear", 3.0);
        if (prob > 0.0 && fd > 0.0 && sh_rng_chance(&b->rng, prob)) {
            sh_kit_apply_fear(sh_kit_runtime_for_battle(b), b, slot, t->slot, fd, false);
        }
    } else if (aux->ai[1] == 3 && (hc->dmg_type == SH_DMG_PHYS || hc->dmg_type == SH_DMG_ARTS)) {
        /* Thanatos Ex weakness damage: pick phys vs arts whichever deals more (arts on tie) */
        const ShUnitStats *us = sh_unit_stats_fast(b, u);
        const ShUnitStats *ts = sh_unit_stats_fast(b, t);
        double dp = sh_mitigate(hc->amount, SH_DMG_PHYS, ts->def, ts->res,
                                us->def_ignore_flat, us->def_ignore_pct, 0.0, 0.0, 0.0);
        double da = sh_mitigate(hc->amount, SH_DMG_ARTS, ts->def, ts->res,
                                0.0, 0.0, us->res_ignore_flat, us->res_ignore_pct, 0.0);
        if (dp > da + 1e-6 * fmax(1.0, hc->amount)) hc->dmg_type = SH_DMG_PHYS;
        else hc->dmg_type = SH_DMG_ARTS;
    }
}

static void makoto_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || !sh_kit_unit_up(u) || !aux->doll.in_doll) return;
    double dt = hc && hc->dt > 0.0 ? hc->dt : b->dt;

    aux->doll.swap_left -= dt;
    if (aux->doll.swap_left <= 1e-9) {
        aux->doll.in_doll = false;
        makoto_leave_persona(b, u, aux, true);
        u->hp = sh_unit_stats_fast(b, u)->max_hp;
        return;
    }

    if (aux->ai[1] == 1 && u->atk_cd <= 0.0 && opb_can_act(b, u)) {
        /* Orpheus: heal lowest ally <= 50% HP in range */
        int32_t allies[16];
        int32_t an = sh_kit_allies_in_range(b, slot, NULL, 0, false, false, allies, 16);
        int32_t best = -1;
        double br = 0.50 + 1e-9;
        for (int32_t i = 0; i < an; i++) {
            ShUnit *a = &b->units[allies[i]];
            if (a->kind == SH_KIND_DEVICE || (sh_unit_stats_fast(b, a)->flags & SH_FLAG_NO_HEAL)) continue;
            double r = opb_hp_ratio(b, a);
            if (r <= br) { br = r; best = allies[i]; }
        }
        if (best >= 0) {
            sh_kit_heal(b, slot, best, sh_unit_stats_fast(b, u)->atk * sh_kit_bb(u, "attack@heal_scale", 1.5),
                        false, 0.0, false);
            u->atk_cd = sh_unit_stats_fast(b, u)->interval;
        }
    } else if (aux->ai[1] == 2) {
        /* Thanatos: execute Feared enemies below kill_atk_scale * atk every 0.1s */
        aux->af[0] += dt;
        if (aux->af[0] >= 0.1 - 1e-9) {
            aux->af[0] = 0.0;
            int32_t foes[64];
            int32_t fn = sh_kit_enemies_in_range(b, slot, NULL, 0, true, false, false, foes, 64);
            double thr = sh_unit_stats_fast(b, u)->atk * sh_kit_bb(u, "attack@kill_atk_scale", 2.0);
            for (int32_t i = 0; i < fn; i++) {
                ShUnit *e = &b->units[foes[i]];
                if (!e->alive || opb_id_has(aux, e->id)) continue;
                if ((sh_unit_stats_fast(b, e)->flags & SH_FLAG_FEAR) && e->hp < thr) {
                    opb_id_add(aux, e->id, 0.0, 0);
                    ShKitDmgOpts ko;
                    sh_kit_dmg_opts_default(&ko, SH_DMG_TRUE, 0.0);
                    ko.flat_amount = sh_kit_bb(u, "attack@kill_damage", 9999999.0);
                    ko.bypass_dodge = true;
                    sh_kit_deal_damage(b, slot, e->slot, &ko);
                }
            }
        }
    } else if (aux->ai[1] == 4) {
        /* Orpheus Ex: periodic heal + phys/arts dodge aura */
        double iv = sh_kit_bb(u, "attack@interval", 1.0);
        aux->af[0] += dt;
        if (aux->af[0] >= iv - 1e-9) {
            aux->af[0] -= iv;
            int32_t max_h = (int32_t)floor(sh_kit_bb(u, "attack@max_target_heal", 3.0));
            double amt = sh_unit_stats_fast(b, u)->atk * sh_kit_bb(u, "attack@heal_scale", 0.80);
            sh_kit_heal_lowest(b, slot, 0.0, true, max_h, amt, false, 0.0, false, 1.0, NULL, NULL);
        }
        double dp = sh_kit_bb(u, "attack@prob", 0.50);
        if (dp > 0.0) {
            int32_t allies[32];
            int32_t an = sh_kit_allies_in_range(b, slot, NULL, 0, false, false, allies, 32);
            for (int32_t i = 0; i < an; i++) {
                if (b->units[allies[i]].kind != SH_KIND_DEVICE) {
                    sh_kit_add_dodge(b, allies[i], slot, "makoto:orpheusEx:dodge", dp, dp, 0.30);
                }
            }
        }
    }
}

static bool kit_char_4217_makoto(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opb_sel_skill(ctx, "skchr_makoto_1", "skchr_makoto_2", "skchr_makoto_3", 3);
    OpbUnitAux *aux = opb_aux_init(b, u);
    if (aux) {
        aux->ai[0] = sel;
        sh_doll_init(&aux->doll, 20.0, 1.0, false);
    }

    opb_hook(ctx, SH_HOOK_FATAL, makoto_on_fatal, (void *)(intptr_t)u->slot, -60, false);
    opb_hook(ctx, SH_HOOK_HIT, makoto_on_hit, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_TICK, makoto_on_tick, (void *)(intptr_t)u->slot, 0, false);

    sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_SKILL_RANGE, SH_SP_TIME,
        opb_sp_cost(u, sel == 1 ? 20.0 : (sel == 2 ? 25.0 : 30.0)),
        opb_init_sp(u, 15.0), false, makoto_skill_start, NULL, NULL);
    return true;
}

/* =========================================================================
 * Operator 17: char_4204_mantra (真言 — Primal Caster)
 * ========================================================================= */

static void mantra_riders(ShBattle *b, ShUnit *u, int32_t dst_slot, double dealt, double share, double elem_sc) {
    if (!opb_valid_slot(b, dst_slot)) return;
    ShUnit *t = &b->units[dst_slot];
    if (t->side != SH_SIDE_ENEMY) return;
    if (share > 0.0 && dealt > 0.0 && t->alive) {
        sh_kit_deal_elem(b, u->slot, dst_slot, SH_ELEM_NEURAL, dealt * share, 0.0, SH_DMG_ELEMENTAL, NULL);
    }
    if (elem_sc > 0.0 && t->alive && opb_unit_in_burst(b, t, SH_STATUS_NEURAL_BURST)) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ELEMENTAL, elem_sc);
        o.is_skill = true;
        o.bypass_dodge = true;
        sh_kit_deal_damage(b, u->slot, dst_slot, &o);
    }
}

static void mantra_s3_bounce(ShBattle *b, ShUnit *u, int32_t holder_slot) {
    if (!opb_valid_slot(b, holder_slot)) return;
    double sc = sh_kit_bb(u, "atk_scale", 1.5);
    if (sc <= 0.0) return;
    int32_t max_t = (int32_t)floor(sh_kit_bb(u, "max_target", 2.0));
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ELEMENTAL, sc);
    o.is_skill = true;
    o.bypass_dodge = true;
    sh_kit_deal_chain(b, u->slot, holder_slot, &o, max_t > 1 ? max_t : 2, 1.0, 2.0, 0.0, true, NULL, NULL);
}

static void mantra_s3_grant(ShBattle *b, ShUnit *u, OpbUnitAux *aux) {
    if (!aux || aux->ai[1] <= 0 || !sh_kit_skill_active(sh_kit_runtime_for_battle(b), u->slot)) return;
    int32_t foes[64];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, 64);
    if (fn <= 0) return;
    aux->ai[1]--;
    int32_t per = (int32_t)floor(sh_kit_bb(u, "per_active", 1.0));
    if (per < 1) per = 1;
    for (int32_t i = 0; i < fn; i++) {
        sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_PALSY, INFINITY, (double)per);
    }
}

static void mantra_s3_grant_cb(ShBattle *b, uint32_t sid, int32_t fc, void *ud) {
    (void)sid; (void)fc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!opb_valid_slot(b, slot)) return;
    mantra_s3_grant(b, &b->units[slot], opb_aux_get(b, &b->units[slot], false));
}

static void mantra_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t tg[1];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, tg) <= 0) return;
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sh_kit_bb(u, "atk_scale", 2.0));
    o.is_attack = true;
    o.is_skill = true;
    double dealt = sh_kit_deal_damage(b, u->slot, tg[0], &o);
    mantra_riders(b, u, tg[0], dealt, sh_kit_bb(u, "ep_damage_ratio", 0.50), sh_kit_bb(u, "element_atk_scale", 1.0));
}

static void mantra_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opb_save_profile(b, u);
    opb_apply_range(b, u, OPB_GRID_3_17, 15);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) {
        int32_t mt = (int32_t)floor(sh_kit_bb(u, "attack@max_target", 3.0));
        p->max_targets = mt > 1 ? mt : 3;
    }
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (aux) {
        aux->ai[1] = (int32_t)floor(sh_kit_bb(u, "max_trigger_cnt", 5.0));
        aux->mantra_count = 0;
    }
    if (b->hooks) sh_sched_after(b->hooks, b->time, 0.1, mantra_s3_grant_cb, (void *)(intptr_t)u->slot, u->slot, false);
}

static void mantra_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    int32_t foes[64];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, true, foes, 64);
    double trig_iv = sh_kit_bb(u, "interval_projectile_trigger", 1.5);
    for (int32_t i = 0; i < fn; i++) {
        ShUnit *e = &b->units[foes[i]];
        if (sh_unit_stats_fast(b, e)->flags & SH_FLAG_STEALTH) {
            sh_kit_apply_status(b, e->slot, u->slot, SH_STATUS_REVEAL, 2.0 * dt + 0.05, 0.0);
        }
        /* Find or create mantra overflow record */
        OpbMantraRec *rec = NULL;
        for (int32_t j = 0; j < aux->mantra_count; j++) {
            if (aux->mantra_recs[j].active && aux->mantra_recs[j].enemy_slot == e->slot) {
                rec = &aux->mantra_recs[j]; break;
            }
        }
        if (!rec && aux->mantra_count < OPB_MANTRA_CAP) {
            rec = &aux->mantra_recs[aux->mantra_count++];
            rec->active = true;
            rec->enemy_slot = e->slot;
            rec->enemy_id = e->id;
            rec->overflow = 0;
            rec->next_at = INFINITY;
        }
        if (rec && rec->overflow > 0 && b->time >= rec->next_at - 1e-9) {
            rec->overflow--;
            rec->next_at = b->time + trig_iv;
            mantra_s3_bounce(b, u, e->slot);
        }
    }
}

static void mantra_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux) {
        for (int32_t i = 0; i < aux->mantra_count; i++) {
            OpbMantraRec *rec = &aux->mantra_recs[i];
            if (!rec->active) continue;
            while (rec->overflow > 0) {
                rec->overflow--;
                mantra_s3_bounce(b, u, rec->enemy_slot);
            }
            rec->active = false;
        }
        aux->mantra_count = 0;
    }
    opb_restore_range(b, u);
    opb_restore_profile(b, u);
}

static void mantra_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opb_valid_slot(b, slot) || !opb_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || aux->ai[0] != 2 || !sh_kit_skill_active(sh_kit_runtime_for_battle(b), slot)) return;
    if (aux->ab[0]) return; /* anti-recursion during chain */
    aux->ab[0] = true;
    double share = sh_kit_bb(u, "attack@ep_damage_ratio", 0.40);
    double elem_sc = sh_kit_bb(u, "attack@element_atk_scale", 0.80);
    mantra_riders(b, u, hc->target_slot, hc->amount, share, elem_sc);
    int32_t jumps = (int32_t)floor(sh_kit_bb(u, "chain_times", 3.0));
    if (jumps > 0) {
        int32_t hits[16];
        int32_t hcnt = 0;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sh_kit_bb(u, "attack@chain.atk_scale", 0.85));
        o.is_skill = true;
        o.is_chain = true;
        sh_kit_deal_chain(b, slot, hc->target_slot, &o, jumps + 1, 1.0, 2.0, 0.0, true, hits, &hcnt);
        for (int32_t i = 1; i < hcnt; i++) {
            mantra_riders(b, u, hits[i], sh_unit_stats_fast(b, u)->atk * o.atk_scale, share, elem_sc);
        }
    }
    aux->ab[0] = false;
}

static void mantra_on_palsy_trigger(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opb_valid_slot(b, slot) || !opb_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (!sh_kit_unit_up(u) || !e->alive) return;
    double sc = sh_kit_talent_bb(u, 0, "atk_scale", 1.45);
    double prob = sh_kit_talent_bb(u, 0, "prob", 0.13);
    if (sc > 0.0) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ELEMENTAL, sc);
        o.is_talent = true;
        o.is_dot = true;
        o.bypass_dodge = true;
        sh_kit_deal_damage(b, slot, e->slot, &o);
    }
    if (prob > 0.0 && sh_rng_chance(&b->rng, prob)) hc->keep = true;
}

static void mantra_on_enemy_spawn(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opb_valid_slot(b, slot) || !opb_valid_slot(b, hc->unit_slot)) return;
    ShUnit *u = &b->units[slot];
    if (!sh_kit_unit_up(u)) return;
    /* T2 Global Insight: enemies spawning at nearest start tile get 1 palsy */
    sh_kit_apply_status(b, hc->unit_slot, slot, SH_STATUS_PALSY, INFINITY, 1.0);
}

static void mantra_on_before_status(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->status != SH_STATUS_PALSY || !opb_valid_slot(b, slot) || !opb_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || aux->ai[0] != 3 || !sh_kit_skill_active(sh_kit_runtime_for_battle(b), slot)) return;
    for (int32_t i = 0; i < aux->mantra_count; i++) {
        OpbMantraRec *rec = &aux->mantra_recs[i];
        if (!rec->active || rec->enemy_slot != hc->target_slot) continue;
        int32_t n = (int32_t)floor(hc->value > 1.0 ? hc->value : 1.0);
        int32_t cur = sh_kit_buff_stacks(b, hc->target_slot, "palsy");
        int32_t room = 2 - cur;
        if (room < 0) room = 0;
        if (n > room) {
            if (room > 0) hc->value = (double)room;
            else hc->cancel = true;
            rec->overflow += (n - room);
            rec->overflow--;
            rec->next_at = b->time + sh_kit_bb(u, "interval_projectile_trigger", 1.5);
            mantra_s3_bounce(b, u, hc->target_slot);
        }
        break;
    }
}

static void mantra_on_skill_start(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot == slot || !opb_valid_slot(b, slot) || !opb_valid_slot(b, hc->unit_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *other = &b->units[hc->unit_slot];
    if (other->kind != SH_KIND_OP || !opb_tile_in_unit_range(b, u, other->tile_r, other->tile_c)) return;
    mantra_s3_grant(b, u, opb_aux_get(b, u, false));
}

static bool kit_char_4204_mantra(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opb_sel_skill(ctx, "skchr_mantra_1", "skchr_mantra_2", "skchr_mantra_3", 3);
    OpbUnitAux *aux = opb_aux_init(b, u);
    if (aux) aux->ai[0] = sel;
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) { p->dmg_type = SH_DMG_ARTS; p->can_hit_fly = true; }

    /* PRI-X burst damage up */
    double ds = sh_kit_trait_bb(u, "damage_scale", 0.0);
    if (ds > 1.0) {
        ShTraitModSpec tm = {0};
        tm.kind = SH_TRAIT_MOD_BURST_DMG_UP;
        tm.value = ds;
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }

    opb_hook(ctx, SH_HOOK_DAMAGED, mantra_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_PALSY_TRIGGER, mantra_on_palsy_trigger, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_ENEMY_SPAWN, mantra_on_enemy_spawn, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_BEFORE_STATUS, mantra_on_before_status, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_SKILL_START, mantra_on_skill_start, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        opb_setup_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            opb_sp_cost(u, 4.0), opb_init_sp(u, 0.0), opb_max_charges(u, 2),
            true, NULL, NULL, mantra_s1_atk, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.bat_pct = opb_skill_bat_mod(b, u, sh_kit_bb(u, "base_attack_time", -0.6));
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 30.0), opb_init_sp(u, 15.0), opb_dur(u, 25.0), &sb, NULL, NULL, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.20);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            opb_sp_cost(u, 50.0), opb_init_sp(u, 30.0), opb_dur(u, 40.0), &sb,
            mantra_s3_start, mantra_s3_end, mantra_s3_tick, NULL);
        opb_set_trigger_grid(sk, OPB_GRID_MANTRA_S3, 18);
    }
    return true;
}

/* =========================================================================
 * Operator 18: char_4141_marcil (玛露西尔 — Splash Caster)
 * ========================================================================= */

static void marcil_s3_blast(ShBattle *b, ShUnit *u, OpbUnitAux *aux) {
    double cost = sh_kit_bb(u, "sp_cost_extra", 8.0);
    if (!aux || aux->af[0] < cost - 1e-9 || !sh_kit_unit_up(u)) return;
    aux->af[0] -= cost;
    int32_t dr = 0, dc = 1;
    sh_dir_vec((ShDir)u->dir, &dr, &dc);
    const ShGrid *g = sh_battle_grid_ro(b);
    int32_t r = u->tile_r, c = u->tile_c;
    for (int32_t k = 2; k >= 0; k--) {
        int32_t nr = u->tile_r + dr * k, nc = u->tile_c + dc * k;
        if (g && sh_grid_in_rect(g, nr, nc)) { r = nr; c = nc; break; }
    }
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sh_kit_bb(u, "atk_scale", 2.5));
    o.is_skill = true;
    sh_kit_deal_splash(b, u->slot, (double)c, (double)r, 2.0, &o, true, false, 64, NULL);
    /* Stun around high tiles inside blast */
    double stun = sh_kit_bb(u, "stun", 2.0);
    if (stun > 0.0 && g) {
        int32_t foes[64];
        int32_t fn = sh_kit_enemies_in_radius(b, u->slot, (double)c, (double)r, 2.5, true, false, false, foes, 64);
        for (int32_t i = 0; i < fn; i++) {
            sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_STUN, stun, 0.0);
        }
    }
}

static void marcil_on_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !sh_kit_skill_active(rt, slot)) return;
    if (aux->ai[0] == 1) {
        double cost = sh_kit_bb(u, "sp_cost", 2.0);
        aux->af[0] = fmax(0.0, aux->af[0] - cost);
        if (aux->af[0] < sh_kit_bb(u, "skill_cost_min_sp", 2.0) - 1e-9) {
            sh_kit_force_end_skill(rt, slot, SH_SK_END_DURATION);
        }
    }
}

static void marcil_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opb_valid_slot(b, slot) || !opb_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || aux->ai[0] != 2 || !sh_kit_skill_active(sh_kit_runtime_for_battle(b), slot)) return;
    ShUnit *t = &b->units[hc->target_slot];
    if (!t->alive) return;
    double slug = sh_kit_bb(u, "attack@sluggish", 1.0);
    if (slug > 0.0) sh_kit_apply_status(b, t->slot, slot, SH_STATUS_SLUGGISH, slug, 0.0);
    if (aux->ai[1] >= 2) {
        double st = sh_kit_bb(u, "attack@stun", 1.5);
        if (st > 0.0) sh_kit_apply_status(b, t->slot, slot, SH_STATUS_STUN, st, 0.0);
    }
}

static void marcil_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    double dt = hc && hc->dt > 0.0 ? hc->dt : b->dt;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShSkillRuntime *sk = sh_kit_skill_rt(rt, slot);
    double cap = sh_kit_bb(u, "mana_max", 80.0);

    if (!sh_kit_unit_up(u)) {
        /* Off-field mana regen */
        double iv = sh_kit_talent_bb(u, 0, "interval", 1.0);
        aux->af[1] += dt;
        if (aux->af[1] >= iv - 1e-9) {
            aux->af[1] -= iv;
            aux->af[0] = fmin(cap, aux->af[0] + sh_kit_talent_bb(u, 0, "mana_add", 1.0));
        }
        return;
    }

    if (sk) sk->sp = aux->af[0];

    /* T1: mana >= 1 => ATK +atk & splash radius 1.5 */
    bool has_mana = aux->af[0] >= 1.0 - 1e-9;
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) p->splash_radius = has_mana ? 1.5 : 1.1;
    ShKitBuffSpec pw = {0};
    pw.atk_pct = sh_kit_talent_bb(u, 0, "atk", 0.25);
    sh_kit_hold_buff(b, slot, slot, "marcil:power", has_mana && pw.atk_pct > 0.0, &pw);

    /* Chant timer handling */
    if (aux->ab[0]) {
        if (!opb_can_act(b, u) || (sh_unit_stats_fast(b, u)->flags & SH_FLAG_SILENCE)) {
            aux->ab[0] = false;
            sh_kit_remove_buff_tag(b, slot, "marcil:chant");
            return;
        }
        aux->af[2] -= dt;
        if (aux->af[2] <= 1e-9) {
            aux->ab[0] = false;
            sh_kit_remove_buff_tag(b, slot, "marcil:chant");
            if (aux->ai[0] == 1 && sk) {
                sh_skill_rt_cast(sk, b, u);
            } else if (aux->ai[0] == 2 && sk) {
                double cost = sh_kit_bb(u, "sp_cost", 35.0);
                if (aux->af[0] >= cost - 1e-9) {
                    aux->af[0] -= cost;
                    aux->ai[1]++;
                    if (!sk->active) sh_skill_rt_cast(sk, b, u);
                    if (aux->ai[1] >= 2) {
                        ShKitBuffSpec f2 = {0};
                        f2.aspd = sh_kit_bb(u, "attack_speed", 30.0);
                        f2.range_extend = 1.0;
                        sh_kit_add_buff(b, slot, slot, "marcil:familiar2", &f2);
                    }
                }
            } else if (aux->ai[0] == 3) {
                if (!aux->ab[1]) {
                    /* First blast + begin extra chant */
                    marcil_s3_blast(b, u, aux);
                    aux->ab[1] = true;
                    aux->ab[0] = true;
                    aux->af[2] = sh_kit_bb(u, "extra_chant_duration", 10.0);
                    ShKitBuffSpec ch = {0};
                    ch.flags = SH_FLAG_DISARM;
                    sh_kit_add_buff(b, slot, slot, "marcil:chant", &ch);
                } else {
                    /* Extra chant done -> start barrage */
                    aux->ab[1] = false;
                    aux->ai[2] = (int32_t)floor(sh_kit_bb(u, "trig_cnt", 49.0));
                    aux->af[3] = 0.0;
                }
            }
        }
        return;
    }

    /* S3 barrage ticks */
    if (aux->ai[0] == 3 && aux->ai[2] > 0) {
        aux->af[3] -= dt;
        if (aux->af[3] <= 1e-9) {
            double cost = sh_kit_bb(u, "sp_cost_extra", 8.0);
            if (aux->af[0] >= cost - 1e-9) {
                marcil_s3_blast(b, u, aux);
                aux->ai[2]--;
                aux->af[3] = sh_kit_bb(u, "interval", 0.45);
            } else {
                aux->ai[2] = 0;
            }
        }
        return;
    }

    /* Auto-start chants when enemies in range */
    int32_t foes[8];
    bool has_enemy = sh_kit_enemies_in_range(b, slot, NULL, 0, true, false, false, foes, 8) > 0;
    if (aux->ai[0] == 1) {
        double min_sp = sh_kit_bb(u, "skill_cost_min_sp", 2.0);
        if (sk && !sk->active && has_enemy && aux->af[0] >= min_sp - 1e-9) {
            aux->ab[0] = true;
            aux->af[2] = sh_kit_bb(u, "chant_duration", 1.5);
            ShKitBuffSpec ch = {0};
            ch.flags = SH_FLAG_DISARM;
            sh_kit_add_buff(b, slot, slot, "marcil:chant", &ch);
        } else if (sk && sk->active && !has_enemy && u->atk_cd <= 0.0 && aux->af[0] >= min_sp - 1e-9) {
            /* Heal lowest injured ally if no enemy */
            double healed = sh_kit_heal_lowest(b, slot, 0.0, true, 1, sh_unit_stats_fast(b, u)->atk,
                                               false, 0.0, false, 1.0, NULL, NULL);
            if (healed > 0.0) {
                aux->af[0] = fmax(0.0, aux->af[0] - sh_kit_bb(u, "sp_cost", 2.0));
                u->atk_cd = sh_unit_stats_fast(b, u)->interval;
            }
        }
    } else if (aux->ai[0] == 2) {
        double cost = sh_kit_bb(u, "sp_cost", 35.0);
        if ((aux->ai[1] == 0 && has_enemy && aux->af[0] >= cost - 1e-9) ||
            (aux->ai[1] == 1 && aux->af[0] >= cost - 1e-9)) {
            aux->ab[0] = true;
            aux->af[2] = sh_kit_bb(u, "chant_duration", 11.0);
            ShKitBuffSpec ch = {0};
            ch.flags = SH_FLAG_DISARM;
            sh_kit_add_buff(b, slot, slot, "marcil:chant", &ch);
        }
    } else if (aux->ai[0] == 3) {
        double cost = sh_kit_bb(u, "sp_cost_extra", 8.0);
        if (has_enemy && aux->af[0] >= cost - 1e-9 && aux->ai[2] <= 0) {
            aux->ab[0] = true;
            aux->ab[1] = false;
            aux->af[2] = sh_kit_bb(u, "chant_duration", 5.0);
            ShKitBuffSpec ch = {0};
            ch.flags = SH_FLAG_DISARM;
            sh_kit_add_buff(b, slot, slot, "marcil:chant", &ch);
        }
    }
}

static bool kit_char_4141_marcil(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opb_sel_skill(ctx, "skchr_marcil_1", "skchr_marcil_2", "skchr_marcil_3", 2);
    OpbUnitAux *aux = opb_aux_init(b, u);
    double cap = sh_kit_bb(u, "mana_max", 80.0);
    double init_m = fmin(cap, sh_kit_bb(u, "mana_init", 40.0) + sh_kit_talent_bb(u, 1, "mana_init", 20.0));
    if (aux) { aux->ai[0] = sel; aux->af[0] = init_m; }

    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) { p->dmg_type = SH_DMG_ARTS; p->splash_radius = 1.5; p->splash_mul = 1.0; p->can_hit_fly = true; }

    opb_hook(ctx, SH_HOOK_TICK, marcil_on_tick, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_ATTACK, marcil_on_attack, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_DAMAGED, marcil_on_damaged, (void *)(intptr_t)u->slot, 0, false);

    ShKitBuffSpec sb = {0};
    sb.atk_pct = sh_kit_bb(u, "atk", sel == 1 ? 0.80 : (sel == 2 ? 0.90 : 0.0));
    sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_NEVER, SH_SP_NONE,
        cap, init_m, 0.0, (sel == 1 || sel == 2) ? &sb : NULL, NULL, NULL, NULL, NULL);
    return true;
}

/* =========================================================================
 * Operator 19: char_4230_mcnist (机械师 — Sentinel Defender)
 * ========================================================================= */

static void mcnist_grant_barrier(ShBattle *b, ShUnit *mcn, int32_t holder_slot, const char *key, double ratio) {
    if (!opb_valid_slot(b, holder_slot) || !b->units[holder_slot].alive || ratio <= 0.0) return;
    double amt = sh_unit_stats_fast(b, &b->units[holder_slot])->max_hp * ratio;
    uint8_t mask = (uint8_t)((1u << SH_DMG_PHYS) | (1u << SH_DMG_ARTS));
    sh_kit_add_shield(b, holder_slot, mcn->slot, key, amt, INFINITY, mask);
}

static void mcnist_bind_placed_graf(ShBattle *b, ShUnit *u, OpbUnitAux *aux) {
    if (!b || !u || !aux) return;
    if (aux->tok_count > 0 && opb_valid_slot(b, aux->tok_slots[0]) &&
        b->units[aux->tok_slots[0]].kind == SH_KIND_TOKEN &&
        b->units[aux->tok_slots[0]].owner_slot == u->slot) {
        return;
    }
    for (int32_t i = 0; i < b->unit_count; i++) {
        ShUnit *t = &b->units[i];
        if (t->side == SH_SIDE_ALLY && t->kind == SH_KIND_TOKEN && t->owner_slot == u->slot) {
            aux->tok_slots[0] = i;
            aux->tok_count = 1;
            if (!sh_kit_has_buff(b, i, "mcnist:graf:abnormal")) {
                ShKitBuffSpec nh = {0};
                nh.flags = SH_FLAG_NO_HEAL;
                nh.persist = true;
                sh_kit_add_buff(b, i, u->slot, "mcnist:graf:abnormal", &nh);
            }
            return;
        }
    }
}

static void mcnist_spawn_graf(ShKitRuntime *rt, ShBattle *b, ShUnit *u, OpbUnitAux *aux) {
    if (!rt || !b || !u || !aux || !sh_kit_unit_up(u)) return;
    mcnist_bind_placed_graf(b, u, aux);
    if (!opb_is_synthetic_arena(rt, u->slot)) return;
    if (aux->tok_count > 0 && opb_valid_slot(b, aux->tok_slots[0]) && sh_kit_unit_up(&b->units[aux->tok_slots[0]])) return;
    if (b->time < aux->af[0] - 1e-9) return;
    int32_t r = 0, c = 0;
    if (!sh_kit_free_tile_around(b, u, false, true, &r, &c)) return;
    ShTokenSpec sp;
    sh_token_spec_init(&sp, SH_TOK_SUMMON_MELEE);
    sp.ground = true;
    sp.leaves_with_owner = true;
    sp.life_sec = 30.0;
    sp.base.max_hp = 4000.0;
    sp.base.atk = 700.0;
    sp.base.def = 600.0;
    sp.base.block_cnt = 3.0;
    sp.base.bat = 1.5;
    sp.base.aspd = 100.0;
    int32_t gslot = sh_kit_spawn_token(rt, u->slot, "token_10069_mcnist_mcgraf", r, c, (ShDir)u->dir, &sp);
    if (gslot >= 0) {
        aux->tok_slots[0] = gslot;
        aux->tok_count = 1;
        ShKitBuffSpec nh = {0};
        nh.flags = SH_FLAG_NO_HEAL;
        nh.persist = true;
        sh_kit_add_buff(b, gslot, u->slot, "mcnist:graf:abnormal", &nh);
        mcnist_grant_barrier(b, u, gslot, "mcnist:t2:barrier", sh_kit_talent_bb(u, 1, "hp_ratio", 0.30));
        if (aux->ai[0] == 2 && sh_kit_skill_active(rt, u->slot)) {
            mcnist_grant_barrier(b, u, gslot, "mcnist:s2:barrier", sh_kit_bb(u, "hp_ratio", 0.35));
        }
        if (aux->ai[0] == 3 && sh_kit_skill_active(rt, u->slot)) aux->af[1] = b->time; /* weaken aura start */
    }
}

static void mcnist_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opb_save_profile(b, u);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) {
        p->dmg_mul = sh_kit_bb(u, "attack@atk_scale", 0.85);
        p->splash_radius = sh_kit_bb(u, "attack@projectile_range", 1.1);
        p->splash_mul = 1.0;
    }
}

static void mcnist_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    opb_restore_profile(b, u);
}

static void mcnist_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)b; (void)u; (void)io_no_ammo; (void)ud;
    /* Follow-up waves are spawned at projectile impact in mcnist_on_hit (exact match to attack.onHit). */
}

static void mcnist_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    double hpr = sh_kit_bb(u, "hp_ratio", 0.35);
    mcnist_grant_barrier(b, u, u->slot, "mcnist:s2:barrier", hpr);
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux && aux->tok_count > 0 && opb_valid_slot(b, aux->tok_slots[0]) && sh_kit_unit_up(&b->units[aux->tok_slots[0]])) {
        mcnist_grant_barrier(b, u, aux->tok_slots[0], "mcnist:s2:barrier", hpr);
    }
}

static void mcnist_s2_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)b; (void)u; (void)ud;
    if (io_no_ammo) *io_no_ammo = true; /* bullets spent only on barrier break */
}

static void mcnist_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (!aux || aux->tok_count <= 0 || !opb_valid_slot(b, aux->tok_slots[0])) return;
    ShUnit *t = &b->units[aux->tok_slots[0]];
    if (!sh_kit_unit_up(t)) return;
    /* Graf charge forward to farthest free low tile */
    int32_t fr = 0, fc = 1;
    sh_dir_vec((ShDir)t->dir, &fr, &fc);
    const ShGrid *g = sh_battle_grid_ro(b);
    int32_t sr = t->tile_r, sc = t->tile_c;
    for (int32_t k = 1; k < 12; k++) {
        int32_t nr = t->tile_r + fr * k, nc = t->tile_c + fc * k;
        if (!g || !sh_grid_in_rect(g, nr, nc) || !sh_grid_ground_passable(g, nr, nc, false) ||
            g->tiles[nr * SH_COLS + nc].height != SH_HEIGHT_LOW) break;
        if (b->occ[nr * SH_COLS + nc] < 0) { sr = nr; sc = nc; }
    }
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sh_kit_bb(u, "atk_scale", 3.0));
    o.is_skill = true;
    sh_kit_deal_splash(b, u->slot, (double)sc, (double)sr, sh_kit_bb(u, "projectile_range", 1.5),
                       &o, true, false, 64, NULL);
    opb_move_unit(b, t, sr, sc, (ShDir)t->dir);
    t->hp = sh_unit_stats_fast(b, t)->max_hp;
    mcnist_grant_barrier(b, u, t->slot, "mcnist:t2:barrier", sh_kit_talent_bb(u, 1, "hp_ratio", 0.30));
    aux->af[1] = b->time;
}

static void mcnist_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (sh_kit_unit_up(u)) {
        mcnist_grant_barrier(b, u, slot, "mcnist:t2:barrier", sh_kit_talent_bb(u, 1, "hp_ratio", 0.30));
    }
}

static void mcnist_on_before_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->cancel || hc->source_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || !opb_valid_slot(b, hc->target_slot)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!sh_kit_skill_active(rt, slot)) return;
    ShUnit *tg = &b->units[hc->target_slot];
    if (aux->ai[0] == 1) {
        aux->ai[3]++; /* count pending S1 impact waves to spawn on projectile hit */
    } else if (aux->ai[0] == 3) {
        /* S3 replaces normal attack with 0.8s delayed x-6 Arts cross */
        OpbProj *p = opb_proj_alloc(b, OPB_PROJ_MCNIST_S3, slot);
        p->iparam1 = sh_js_round_i32_fast(tg->y);
        p->iparam2 = sh_js_round_i32_fast(tg->x);
        p->atk = sh_unit_stats_fast(b, u)->atk;
        p->scale1 = sh_kit_bb(u, "attack@atk_scale", 2.0);
        p->wait = 0.8;
        u->last_attack_at = b->time;
        u->stat_attacks++;
        hc->cancel = true;
    }
}

static void mcnist_trigger_s2_break(ShBattle *b, ShUnit *u, OpbUnitAux *aux, int32_t hslot) {
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || aux->ai[0] != 2 || !sh_kit_skill_active(rt, u->slot)) return;
    if (!opb_valid_slot(b, hslot) || !b->units[hslot].alive) return;
    ShUnit *h = &b->units[hslot];
    double r = sh_kit_bb(u, "range_radius", 1.5);
    double sc = sh_kit_bb(u, "atk_scale", 2.0);
    double trem = sh_kit_bb(u, "not_combat", 2.0);
    int32_t foes[64];
    int32_t fn = sh_kit_enemies_in_radius(b, u->slot, h->x, h->y, r, true, false, false, foes, 64);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
    o.is_skill = true;
    for (int32_t i = 0; i < fn; i++) {
        double dealt = sh_kit_deal_damage(b, u->slot, foes[i], &o);
        if (dealt > 0.0 && b->units[foes[i]].alive && trem > 0.0) {
            sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_TREMBLE, trem, 0.0);
        }
    }
    sh_kit_consume_ammo(rt, u->slot);
    if (h->alive) mcnist_grant_barrier(b, u, h->slot, "mcnist:s2:barrier", sh_kit_bb(u, "hp_ratio", 0.35));
}

static void mcnist_on_hp_dmg(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    bool is_self = (hc->target_slot == slot);
    bool is_graf = (!is_self && aux->tok_count > 0 && hc->target_slot == aux->tok_slots[0]);
    if (!is_self && !is_graf) return;
    if (hc->dmg_type != SH_DMG_PHYS && hc->dmg_type != SH_DMG_ARTS) return;
    ShUnit *h = &b->units[hc->target_slot];
    double tot = opb_buff_shield(b, h, "mcnist:t2:barrier") + opb_buff_shield(b, h, "mcnist:s2:barrier");
    if (tot <= 1e-9) return;
    /* Excess protection (pre-shield): if mitigated damage >= total barrier, cap damage to exact barrier
     * using exact inverse of sh_mitigate so sh_deal_damage breaks barrier to 0 with 0 overflow HP damage! */
    opb_cap_pre_mitigated(b, hc, h, tot);
}

static void mcnist_check_s2_breaks(ShBattle *b, ShUnit *u, OpbUnitAux *aux);

static void mcnist_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->cancel || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    /* S1 impact: spawn remaining (times - 1) follow-up waves from impact point */
    if (hc->source_slot == slot && aux->ai[0] == 1 && aux->ai[3] > 0 && !aux->ab[4] &&
        opb_valid_slot(b, hc->target_slot) && b->units[hc->target_slot].side == SH_SIDE_ENEMY) {
        aux->ai[3]--;
        int32_t times = (int32_t)floor(sh_kit_bb(u, "attack@times", 5.0));
        double iv = sh_kit_bb(u, "attack@interval", 0.2);
        double r = sh_kit_bb(u, "attack@projectile_range", 1.1);
        double sc = sh_kit_bb(u, "attack@atk_scale", 0.85);
        if (times > 1 && iv > 0.0) {
            ShUnit *tg = &b->units[hc->target_slot];
            OpbProj *p = opb_proj_alloc(b, OPB_PROJ_MCNIST_S1, slot);
            p->x = tg->x;
            p->y = tg->y;
            p->atk = sh_unit_stats_fast(b, u)->atk;
            p->scale1 = sc;
            p->blast_radius = r;
            p->param1 = iv;
            p->wait = iv;
            p->iparam1 = times - 1;
        }
    }
    bool is_self = (hc->target_slot == slot);
    bool is_graf = (!is_self && aux->tok_count > 0 && hc->target_slot == aux->tok_slots[0]);
    if (!is_self && !is_graf) return;
    /* Flush any S2 barrier break from a prior hit in the same tick before evaluating this hit */
    mcnist_check_s2_breaks(b, u, aux);
    if (hc->dmg_type == SH_DMG_PHYS || hc->dmg_type == SH_DMG_ARTS) {
        ShUnit *h = &b->units[hc->target_slot];
        double s2_sh = opb_buff_shield(b, h, "mcnist:s2:barrier");
        int32_t bi_s2 = is_self ? 1 : 3;
        if (s2_sh > 1e-9) aux->ab[bi_s2] = true;
    }
}

static void mcnist_check_s2_breaks(ShBattle *b, ShUnit *u, OpbUnitAux *aux) {
    if (!b || !u || !aux) return;
    if (aux->ab[1] && opb_buff_shield(b, u, "mcnist:s2:barrier") <= 1e-9) {
        aux->ab[1] = false;
        mcnist_trigger_s2_break(b, u, aux, u->slot);
    }
    if (aux->ab[3] && aux->tok_count > 0 && opb_valid_slot(b, aux->tok_slots[0])) {
        ShUnit *g = &b->units[aux->tok_slots[0]];
        if (opb_buff_shield(b, g, "mcnist:s2:barrier") <= 1e-9) {
            aux->ab[3] = false;
            mcnist_trigger_s2_break(b, u, aux, g->slot);
        }
    }
}

static void mcnist_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    mcnist_check_s2_breaks(b, u, aux);
}

static void mcnist_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    mcnist_check_s2_breaks(b, u, aux);
    double dt = hc && hc->dt > 0.0 ? hc->dt : b->dt;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);

    /* Step delayed S1 waves and S3 crosses (even if Mechanist moves/retreats) */
    for (int32_t i = 0; i < OPB_PROJ_CAP; i++) {
        OpbProj *p = &g_opb_proj[i];
        if (!p->active || p->battle != b || p->owner_slot != slot) continue;
        if (p->kind == OPB_PROJ_MCNIST_S1) {
            p->wait -= dt;
            if (p->wait <= 1e-9) {
                ShKitDmgOpts o;
                sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 0.0);
                o.flat_amount = p->atk * p->scale1;
                o.is_attack = true;
                o.is_splash = true;
                o.is_skill = true;
                aux->ab[4] = true;
                for (int32_t j = 0; j < b->enemy_count; j++) {
                    int32_t eslot = b->enemy_slots[j];
                    if (!opb_valid_slot(b, eslot)) continue;
                    ShUnit *e = &b->units[eslot];
                    if (!sh_kit_can_target_enemy(b, u, e, true, false, false)) continue;
                    if (sh_body_dist(e, p->x, p->y) <= p->blast_radius + 1e-9) {
                        sh_kit_deal_damage(b, slot, eslot, &o);
                    }
                }
                aux->ab[4] = false;
                p->iparam1--;
                if (p->iparam1 <= 0) p->active = false;
                else p->wait += p->param1;
            }
        } else if (p->kind == OPB_PROJ_MCNIST_S3) {
            p->wait -= dt;
            if (p->wait <= 1e-9) {
                p->active = false;
                ShKitDmgOpts o;
                sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 0.0);
                o.flat_amount = p->atk * p->scale1;
                o.is_attack = true;
                o.is_skill = true;
                int32_t cr = p->iparam1, cc = p->iparam2;
                uint64_t bits[(SH_TILES + 63) / 64];
                memset(bits, 0, sizeof(bits));
                for (int32_t k = 0; k < 9; k++) {
                    int32_t nr = cr + OPB_GRID_X6[k * 2];
                    int32_t nc = cc + OPB_GRID_X6[k * 2 + 1];
                    if (nr >= 0 && nr < SH_ROWS && nc >= 0 && nc < SH_COLS) {
                        int32_t tk = nr * SH_COLS + nc;
                        bits[tk >> 6] |= (UINT64_C(1) << (tk & 63));
                    }
                }
                for (int32_t j = 0; j < b->enemy_count; j++) {
                    int32_t eslot = b->enemy_slots[j];
                    if (!opb_valid_slot(b, eslot)) continue;
                    ShUnit *e = &b->units[eslot];
                    if (!e->alive || !sh_kit_can_target_enemy(b, u, e, true, false, false)) continue;
                    int32_t ckeys[32];
                    int32_t cn = sh_collider_keys(e, ckeys, 32);
                    for (int32_t ci = 0; ci < cn; ci++) {
                        int32_t ek = ckeys[ci];
                        if (ek >= 0 && ek < SH_TILES && (bits[ek >> 6] & (UINT64_C(1) << (ek & 63)))) {
                            sh_kit_deal_damage(b, slot, eslot, &o);
                            break;
                        }
                    }
                }
            }
        }
    }

    if (!sh_kit_unit_up(u)) return;
    mcnist_spawn_graf(rt, b, u, aux);

    /* S3 graf decaying weaken aura */
    if (aux->ai[0] == 3 && sh_kit_skill_active(rt, slot) && aux->tok_count > 0 &&
        opb_valid_slot(b, aux->tok_slots[0]) && sh_kit_unit_up(&b->units[aux->tok_slots[0]])) {
        ShUnit *t = &b->units[aux->tok_slots[0]];
        double steps = floor(b->time - aux->af[1] + 1e-9);
        double wv = fmax(0.0, 0.50 - 0.025 * steps);
        if (wv > 0.0) {
            int32_t foes[32];
            int32_t fn = sh_kit_enemies_in_radius(b, t->slot, t->x, t->y, 1.5, true, false, false, foes, 32);
            for (int32_t i = 0; i < fn; i++) sh_kit_apply_status(b, foes[i], t->slot, SH_STATUS_WEAKEN, 0.25, wv);
        }
    }
}

static bool kit_char_4230_mcnist(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opb_sel_skill(ctx, "skchr_mcnist_1", "skchr_mcnist_2", "skchr_mcnist_3", 3);
    OpbUnitAux *aux = opb_aux_init(b, u);
    if (aux) {
        aux->ai[0] = sel;
        mcnist_bind_placed_graf(b, u, aux);
    }

    if (sh_kit_unit_up(u)) {
        mcnist_grant_barrier(b, u, u->slot, "mcnist:t2:barrier", sh_kit_talent_bb(u, 1, "hp_ratio", 0.30));
    }

    opb_hook(ctx, SH_HOOK_DEPLOY, mcnist_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_TICK, mcnist_on_tick, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_HIT, mcnist_on_hit, (void *)(intptr_t)u->slot, -100, false);
    opb_hook(ctx, SH_HOOK_HP_DAMAGE, mcnist_on_hp_dmg, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_DAMAGED, mcnist_on_damaged, (void *)(intptr_t)u->slot, -50, false);
    opb_hook(ctx, SH_HOOK_BEFORE_ATTACK, mcnist_on_before_attack, (void *)(intptr_t)u->slot, -10, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.bat_pct = opb_skill_bat_mod(b, u, sh_kit_bb(u, "base_attack_time", 1.3));
        int32_t ammo = (int32_t)floor(sh_kit_bb(u, "attack@trigger_time", 3.0));
        sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            opb_sp_cost(u, 6.0), opb_init_sp(u, 0.0), ammo > 0 ? ammo : 3, &sb,
            mcnist_s1_start, mcnist_s1_end, mcnist_s1_atk, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.80);
        int32_t ammo = (int32_t)floor(sh_kit_bb(u, "trigger_time", 6.0));
        sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 30.0), opb_init_sp(u, 15.0), ammo > 0 ? ammo : 6, &sb,
            mcnist_s2_start, NULL, mcnist_s2_atk, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.50);
        sb.bat_pct = opb_skill_bat_mod(b, u, sh_kit_bb(u, "base_attack_time", 2.3));
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 45.0), opb_init_sp(u, 25.0), opb_dur(u, 40.0), &sb,
            mcnist_s3_start, NULL, NULL, NULL);
    }
    return true;
}

/* =========================================================================
 * Operator 20: char_248_mgllan (麦哲伦 — Summoner Supporter)
 * ========================================================================= */

static void mgllan_spawn_drone(ShKitRuntime *rt, ShBattle *b, ShUnit *u, OpbUnitAux *aux) {
    if (!rt || !b || !u || !aux || !sh_kit_unit_up(u)) return;
    if (!opb_is_synthetic_arena(rt, u->slot)) return;
    int32_t didx = aux->ai[1];
    if (didx < 0 || didx >= rt->deck_count) return;
    ShSummonDeck *dk = &rt->decks[didx];
    if (dk->held <= 0) return;
    int32_t standing = 0;
    for (int32_t i = 0; i < aux->tok_count; i++) {
        if (opb_valid_slot(b, aux->tok_slots[i]) && sh_kit_unit_up(&b->units[aux->tok_slots[i]])) standing++;
    }
    if (standing >= dk->max_deployed) return;

    int32_t sel = aux->ai[0];
    int32_t r = 0, c = 0;
    bool ranged = (sel != 2);
    if (!sh_kit_free_tile_around(b, u, ranged, !ranged, &r, &c)) return;

    ShTokenSpec sp;
    sh_token_spec_init(&sp, SH_TOK_SUMMON_RANGED);
    sp.ground = !ranged;
    sp.leaves_with_owner = true;
    sp.base.max_hp = 1400.0;
    sp.base.atk = sel == 1 ? 0.0 : (sel == 2 ? 480.0 : 620.0);
    sp.base.def = 200.0;
    sp.base.block_cnt = 0.0;
    sp.base.bat = sel == 2 ? 1.0 : 2.0;
    sp.base.aspd = 100.0;
    sp.profile.no_attack = (sel == 1);
    sp.profile.dmg_type = sel == 2 ? SH_DMG_ARTS : SH_DMG_PHYS;
    sp.profile.ranged = ranged;
    sp.profile.can_hit_fly = (sel == 3);
    sp.profile.splash_radius = sel == 3 ? 0.75 : 0.0;
    sp.profile.splash_mul = 1.0;

    int32_t dslot = sh_kit_spawn_token(rt, u->slot, dk->token_id, r, c, (ShDir)u->dir, &sp);
    if (dslot >= 0) {
        dk->held--;
        if (aux->tok_count < 8) {
            aux->tok_slots[aux->tok_count] = dslot;
            aux->tok_timers[aux->tok_count] = b->time;
            aux->tok_count++;
        }
        ShKitBuffSpec nh = {0};
        nh.flags = SH_FLAG_NO_HEAL;
        nh.persist = true;
        sh_kit_add_buff(b, dslot, u->slot, "mgllan:drone:abnormal", &nh);
        double hdur = aux->ab[0] ? 28.0 : 22.0;
        sh_kit_apply_status(b, dslot, u->slot, SH_STATUS_STEALTH, hdur, 0.0);
    }
}

static void mgllan_sync_drones(ShBattle *b, ShUnit *u, OpbUnitAux *aux, bool active) {
    if (!aux) return;
    int32_t sel = aux->ai[0];
    for (int32_t i = 0; i < aux->tok_count; i++) {
        int32_t dslot = aux->tok_slots[i];
        if (!opb_valid_slot(b, dslot) || !sh_kit_unit_up(&b->units[dslot])) continue;
        if (sel == 2) {
            ShKitBuffSpec sb = {0};
            sb.aspd = sh_kit_bb(u, "attack_speed", 60.0);
            sh_kit_hold_buff(b, dslot, u->slot, "mgllan:s2:drone", active, &sb);
            ShAttackProfile *dp = opb_profile_mut(b, &b->units[dslot]);
            if (dp) dp->range_aoe = active;
        } else if (sel == 3) {
            ShKitBuffSpec sb = {0};
            sb.atk_pct = sh_kit_bb(u, "atk", 0.90);
            sh_kit_hold_buff(b, dslot, u->slot, "mgllan:s3:drone", active, &sb);
            ShAttackProfile *dp = opb_profile_mut(b, &b->units[dslot]);
            if (dp) dp->splash_radius = active ? 1.25 : 0.75;
        }
    }
}

static void mgllan_skill_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux) {
        aux->af[1] = b->time + sh_kit_bb(u, "attack@interval", 3.0);
        mgllan_sync_drones(b, u, aux, true);
    }
}

static void mgllan_skill_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    mgllan_sync_drones(b, u, aux, false);
    aux->af[1] = b->time + sh_kit_bb(u, "attack@interval", 3.0);
    if (r == SH_SK_END_DEATH) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    for (int32_t i = 0; i < aux->tok_count; i++) {
        int32_t dslot = aux->tok_slots[i];
        if (!opb_valid_slot(b, dslot) || !sh_kit_unit_up(&b->units[dslot])) continue;
        ShUnit *d = &b->units[dslot];
        if (opb_can_act(b, d) && !(sh_unit_stats_fast(b, d)->flags & SH_FLAG_SILENCE)) {
            sh_kit_summon_deck_recall(rt, aux->ai[1], dslot);
        }
    }
}

static void mgllan_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || !sh_kit_unit_up(u)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    double dt = hc && hc->dt > 0.0 ? hc->dt : b->dt;

    aux->af[0] += dt;
    if (aux->af[0] >= 0.25) {
        aux->af[0] = 0.0;
        mgllan_spawn_drone(rt, b, u, aux);
    }

    /* SUM-X stage 2+: Magallan stealth while in X5 of stealthed drone */
    if (aux->ab[0]) {
        bool want = false;
        for (int32_t i = 0; i < aux->tok_count; i++) {
            int32_t dslot = aux->tok_slots[i];
            if (!opb_valid_slot(b, dslot) || !sh_kit_unit_up(&b->units[dslot])) continue;
            if (b->time < aux->tok_timers[i] + 28.0 - 1e-9 &&
                (abs(b->units[dslot].tile_r - u->tile_r) + abs(b->units[dslot].tile_c - u->tile_c)) <= 1) {
                want = true;
                break;
            }
        }
        ShKitBuffSpec sb = {0};
        sb.flags = SH_FLAG_STEALTH;
        sh_kit_hold_buff(b, slot, slot, "mgllan:eHidden", want, &sb);
    }

    /* S1 periodic sluggish (passive) / bind (active) pulse on her + drones' ranges */
    if (aux->ai[0] == 1 && b->time + 1e-9 >= aux->af[1]) {
        double iv = sh_kit_bb(u, "attack@interval", 3.0);
        if (iv < 0.2) iv = 3.0;
        aux->af[1] += iv;
        bool sk_on = sh_kit_skill_active(rt, slot);
        ShStatusId st = sk_on ? SH_STATUS_BIND : SH_STATUS_SLUGGISH;
        double dur = sk_on ? sh_kit_bb(u, "attack@frozen_duration", 2.5) : sh_kit_bb(u, "attack@sluggish", 1.5);
        int32_t foes[64];
        int32_t fn = sh_kit_enemies_in_range(b, slot, NULL, 0, true, false, false, foes, 64);
        for (int32_t i = 0; i < fn; i++) sh_kit_apply_status(b, foes[i], slot, st, dur, 0.0);
        for (int32_t i = 0; i < aux->tok_count; i++) {
            int32_t dslot = aux->tok_slots[i];
            if (!opb_valid_slot(b, dslot) || !sh_kit_unit_up(&b->units[dslot])) continue;
            fn = sh_kit_enemies_in_range(b, dslot, OPB_GRID_X4, 9, true, false, false, foes, 64);
            for (int32_t j = 0; j < fn; j++) sh_kit_apply_status(b, foes[j], dslot, st, dur, 0.0);
        }
    }
}

static bool kit_char_248_mgllan(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opb_sel_skill(ctx, "skchr_mgllan_1", "skchr_mgllan_2", "skchr_mgllan_3", 3);
    int32_t extra = opb_has_mod(ctx, "uniequip_003_mgllan", 1) ? (int32_t)floor(sh_kit_trait_bb(u, "cnt", 3.0)) : 0;
    int32_t max_dep = opb_has_mod(ctx, "uniequip_003_mgllan", 2) ? 4 : 3;
    int32_t cnt = (int32_t)floor(sh_kit_talent_bb(u, 0, "cnt", 5.0));
    const char *tid = sel == 1 ? "token_10005_mgllan_drone1" :
                      sel == 2 ? "token_10005_mgllan_drone2" : "token_10005_mgllan_drone3";
    int32_t didx = sh_kit_summon_deck_init(ctx->rt, u->slot, tid, cnt + extra, cnt, cnt + extra, max_dep);
    OpbUnitAux *aux = opb_aux_init(b, u);
    if (aux) {
        aux->ai[0] = sel;
        aux->ai[1] = didx;
        aux->ab[0] = opb_has_mod(ctx, "uniequip_002_mgllan", 2);
        aux->af[1] = b->time + sh_kit_bb(u, "attack@interval", 3.0);
    }

    opb_hook(ctx, SH_HOOK_TICK, mgllan_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 25.0), opb_init_sp(u, 10.0), opb_dur(u, 15.0), NULL,
            mgllan_skill_start, mgllan_skill_end, NULL, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.aspd = sh_kit_bb(u, "attack_speed", 60.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 25.0), opb_init_sp(u, 10.0), opb_dur(u, 15.0), &sb,
            mgllan_skill_start, mgllan_skill_end, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.90);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 30.0), opb_init_sp(u, 15.0), opb_dur(u, 15.0), &sb,
            mgllan_skill_start, mgllan_skill_end, NULL, NULL);
    }
    return true;
}

/* =========================================================================
 * Operator 21: char_4179_monstr (Mon3tr — Chain Medic + Reconstruct)
 * ========================================================================= */

static void monstr_chain_from(ShBattle *b, ShUnit *u, int32_t main_slot, double base_amt,
                              int32_t max_cnt, bool main_done, bool self_free) {
    if (!opb_valid_slot(b, main_slot)) return;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    int32_t rslot = (aux && aux->tok_count > 0) ? aux->tok_slots[0] : -1;
    double step = sh_kit_trait_bb(u, "attack@chain.atk_scale", 0.75);
    int32_t extra = (int32_t)floor(sh_kit_talent_bb(u, 0, "attack@chain.extra_cnt", 0.0));

    if (!main_done) sh_kit_heal(b, u->slot, main_slot, base_amt, false, 0.0, true);
    bool main_free = (main_slot == rslot) || (self_free && main_slot == u->slot);
    int32_t counted = main_free ? 0 : 1;
    int32_t calm = main_free ? (1 + extra) : 0;
    int32_t seen[16];
    int32_t seen_cnt = 0;
    seen[seen_cnt++] = main_slot;
    int32_t cur = main_slot;
    double amt = base_amt;

    while (counted < max_cnt && seen_cnt < 16) {
        int32_t best = -1;
        double br = 2.0;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t aslot = b->ally_slots[i];
            if (!opb_valid_slot(b, aslot)) continue;
            ShUnit *a = &b->units[aslot];
            if (!sh_kit_unit_up(a) || a->kind == SH_KIND_DEVICE) continue;
            if (aslot != rslot && (sh_unit_stats_fast(b, a)->flags & SH_FLAG_NO_HEAL)) continue;
            if (sh_kit_cheb_dist(&b->units[cur], a) > 1) continue;
            bool dup = false;
            for (int32_t j = 0; j < seen_cnt; j++) if (seen[j] == aslot) { dup = true; break; }
            if (dup) continue;
            double r = opb_hp_ratio(b, a);
            if (r < br - 1e-9) { br = r; best = aslot; }
        }
        if (best < 0) break;
        seen[seen_cnt++] = best;
        if (calm > 0) calm--;
        else amt *= step;
        sh_kit_heal(b, u->slot, best, amt, false, 0.0, true);
        bool is_free = (best == rslot) || (self_free && best == u->slot);
        if (is_free) calm = 1 + extra;
        else counted++;
        cur = best;
    }
}

static void monstr_s2_extra_cb(ShBattle *b, uint32_t sid, int32_t fc, void *ud) {
    (void)sid; (void)fc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!opb_valid_slot(b, slot) || !sh_kit_unit_up(&b->units[slot])) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || aux->tok_count <= 0 || !opb_valid_slot(b, aux->tok_slots[0]) || !sh_kit_unit_up(&b->units[aux->tok_slots[0]])) return;
    int32_t cnt = (int32_t)floor(sh_kit_trait_bb(u, "attack@chain.max_target", 3.0));
    monstr_chain_from(b, u, aux->tok_slots[0], sh_unit_stats_fast(b, u)->atk, cnt, false, false);
}

static void monstr_spawn_prosts(ShKitRuntime *rt, ShBattle *b, ShUnit *u, OpbUnitAux *aux) {
    if (!rt || !b || !u || !aux || !sh_kit_unit_up(u)) return;
    if (!opb_is_synthetic_arena(rt, u->slot)) return;
    if (aux->ab[0]) return; /* S3 active */
    if (aux->tok_count > 0 && opb_valid_slot(b, aux->tok_slots[0]) && sh_kit_unit_up(&b->units[aux->tok_slots[0]])) return;
    if (b->time < aux->af[0] - 1e-9) return;
    int32_t r = 0, c = 0;
    if (!sh_kit_free_tile_around(b, u, false, true, &r, &c)) return;
    ShTokenSpec sp;
    sh_token_spec_init(&sp, SH_TOK_SUMMON_MELEE);
    sp.ground = true;
    sp.leaves_with_owner = true;
    sp.base.max_hp = 2000.0;
    sp.base.block_cnt = 0.0;
    sp.profile.no_attack = true;
    int32_t rslot = sh_kit_spawn_token(rt, u->slot, "token_10050_monstr_prosts", r, c, (ShDir)u->dir, &sp);
    if (rslot >= 0) {
        aux->tok_slots[0] = rslot;
        aux->tok_count = 1;
        aux->af[1] = b->time + 1.0; /* bleed starts 1s after deploy */
        ShKitBuffSpec ab = {0};
        ab.flags = SH_FLAG_NO_HEAL | SH_FLAG_NO_BLOCK;
        ab.taunt = -1.0;
        ab.persist = true;
        sh_kit_add_buff(b, rslot, u->slot, "monstr:prosts:abnormal", &ab);
    }
}

static void monstr_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    double amt = sh_unit_stats_fast(b, u)->atk * sh_kit_bb(u, "heal_scale", 1.8);
    int32_t cnt = (int32_t)floor(sh_kit_bb(u, "chain.max_target", 4.0));
    int32_t allies[16];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, false, allies, 16);
    if (an > 0) {
        int32_t best = allies[0];
        double br = opb_hp_ratio(b, &b->units[best]);
        for (int32_t i = 1; i < an; i++) {
            double r = opb_hp_ratio(b, &b->units[allies[i]]);
            if (r < br) { br = r; best = allies[i]; }
        }
        monstr_chain_from(b, u, best, amt, cnt, false, false);
    }
}

static void monstr_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (!aux || aux->tok_count <= 0 || !opb_valid_slot(b, aux->tok_slots[0]) || !sh_kit_unit_up(&b->units[aux->tok_slots[0]])) {
        sh_skill_rt_end(sk, b, u, SH_SK_END_WITHDRAWN);
        return;
    }
    ShUnit *r = &b->units[aux->tok_slots[0]];
    int32_t tr = r->tile_r, tc = r->tile_c;
    aux->home_r = u->tile_r;
    aux->home_c = u->tile_c;
    aux->home_dir = (ShDir)u->dir;
    sh_token_retreat(&sh_kit_runtime_for_battle(b)->tokens, b, r->slot, true);
    if (!opb_move_unit(b, u, tr, tc, (ShDir)u->dir)) {
        sh_skill_rt_end(sk, b, u, SH_SK_END_WITHDRAWN);
        return;
    }
    aux->ab[0] = true; /* s3 moved */
    aux->ab[1] = false; /* s3 fatal */
    aux->af[2] = 0.0; /* bleed acc */
    opb_save_profile(b, u);
    opb_apply_range(b, u, OPB_GRID_X4, 9);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) {
        p->is_heal = false;
        p->dmg_type = SH_DMG_TRUE;
        p->ranged = false;
        p->can_hit_fly = false;
        p->ground_only = true;
        p->max_targets = 3;
    }
}

static void monstr_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || !aux->ab[0]) return;
    if (aux->ab[1]) {
        sh_skill_rt_end(sk, b, u, SH_SK_END_DURATION);
        return;
    }
    aux->af[2] += dt;
    if (aux->af[2] >= 0.1 - 1e-9) {
        aux->af[2] -= 0.1;
        double dps = sh_kit_bb(u, "damage_per_second", 80.0);
        if (dps > 0.0) sh_deal_hp_lose(b, u->slot, u->slot, dps * 0.1);
    }
}

static void monstr_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)r; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    sh_kit_remove_buff_tag(b, u->slot, "skill:monstr:undead");
    opb_restore_range(b, u);
    opb_restore_profile(b, u);
    if (aux && aux->ab[0]) {
        aux->ab[0] = false;
        aux->ab[1] = false;
        if (sh_kit_unit_up(u)) {
            opb_move_unit(b, u, aux->home_r, aux->home_c, aux->home_dir);
            if (sk) { sk->sp = 0.0; sk->charges = 0; }
            aux->af[3] = b->time + 1.0; /* 1s return undying */
        }
    }
}

static void monstr_on_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    int32_t cnt = (int32_t)floor(sh_kit_trait_bb(u, "attack@chain.max_target", 3.0));
    if (aux->ab[0] && !aux->ab[1]) {
        /* S3 attack triggers chain heal from self (self free) */
        double amt = sh_unit_stats_fast(b, u)->atk * sh_kit_bb(u, "attack@heal_scale", 0.50);
        monstr_chain_from(b, u, slot, amt, cnt, false, true);
    } else if (opb_valid_slot(b, hc->target_slot) && b->units[hc->target_slot].side == SH_SIDE_ALLY) {
        monstr_chain_from(b, u, hc->target_slot, sh_unit_stats_fast(b, u)->atk, cnt, true, false);
        if (aux->ai[0] == 2 && sh_kit_skill_active(sh_kit_runtime_for_battle(b), slot) &&
            aux->tok_count > 0 && hc->target_slot == aux->tok_slots[0] && b->hooks) {
            sh_sched_after(b->hooks, b->time, 0.6, monstr_s2_extra_cb, (void *)(intptr_t)slot, slot, false);
        }
    }
}

static void monstr_on_heal(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opb_valid_slot(b, slot) || !opb_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    double dur = sh_kit_talent_bb(u, 1, "buff_duration", 6.0);
    double v = sh_kit_talent_bb(u, 1, "attack_speed", 20.0);
    if (aux && aux->ai[0] == 2 && sh_kit_skill_active(sh_kit_runtime_for_battle(b), slot)) {
        v *= sh_kit_bb(u, "talent_scale", 2.0);
    }
    if (dur > 0.0 && v > 0.0) {
        ShKitBuffSpec bs = {0};
        bs.aspd = v;
        bs.value = v;
        sh_kit_add_timed_buff(b, hc->target_slot, slot, "talent:monstr:aspd", dur, &bs);
        if (hc->target_slot != slot && u->alive) sh_kit_add_timed_buff(b, slot, slot, "talent:monstr:aspd", dur, &bs);
    }
}

static void monstr_on_fatal(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    if (aux->ab[0]) {
        hc->prevented = true;
        if (!aux->ab[1]) {
            aux->ab[1] = true;
            ShKitBuffSpec ub = {0};
            ub.flags = SH_FLAG_UNTARGETABLE | SH_FLAG_NO_BLOCK;
            sh_kit_add_buff(b, slot, slot, "skill:monstr:undead", &ub);
            opb_release_blocked(b, u);
        }
        return;
    }
    if (b->time < aux->af[3] - 1e-9) hc->prevented = true;
}

static void monstr_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || !sh_kit_unit_up(u)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    double dt = hc && hc->dt > 0.0 ? hc->dt : b->dt;

    monstr_spawn_prosts(rt, b, u, aux);

    bool r_up = aux->tok_count > 0 && opb_valid_slot(b, aux->tok_slots[0]) && sh_kit_unit_up(&b->units[aux->tok_slots[0]]);
    if (aux->ai[0] == 3) {
        ShSkillRuntime *sk = sh_kit_skill_rt(rt, slot);
        if (sk && !sk->active) {
            sk->trigger = r_up ? SH_TRIG_DEFAULT : SH_TRIG_NEVER;
        }
    }

    if (r_up) {
        ShUnit *r = &b->units[aux->tok_slots[0]];
        /* Reconstruct bleed 80/s after 1s */
        if (b->time >= aux->af[1] - 1e-9) {
            sh_deal_hp_lose(b, r->slot, r->slot, 80.0 * dt);
        }
        /* Reconstruct ATK +20%/30% aura in X4 */
        double tatk = sh_kit_talent_bb(u, 0, "atk", 0.20);
        if (tatk > 0.0) {
            int32_t allies[16];
            int32_t an = sh_kit_allies_in_range(b, r->slot, OPB_GRID_X4, 9, true, false, allies, 16);
            ShKitBuffSpec ab = {0};
            ab.atk_pct = tatk;
            ab.value = tatk;
            for (int32_t i = 0; i < an; i++) sh_kit_add_timed_buff(b, allies[i], r->slot, "talent:monstr:prostsAtk", 0.25, &ab);
        }
        /* S2: heal Reconstruct even at full HP */
        if (aux->ai[0] == 2 && sh_kit_skill_active(rt, slot) && u->atk_cd <= 0.0 && opb_can_act(b, u) &&
            opb_tile_in_unit_range(b, u, r->tile_r, r->tile_c)) {
            int32_t cnt = (int32_t)floor(sh_kit_trait_bb(u, "attack@chain.max_target", 3.0));
            monstr_chain_from(b, u, r->slot, sh_unit_stats_fast(b, u)->atk, cnt, false, false);
            u->atk_cd = sh_unit_stats_fast(b, u)->interval;
            if (b->hooks) sh_sched_after(b->hooks, b->time, 0.6, monstr_s2_extra_cb, (void *)(intptr_t)slot, slot, false);
        }
    }
}

static bool kit_char_4179_monstr(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opb_sel_skill(ctx, "skchr_monstr_1", "skchr_monstr_2", "skchr_monstr_3", 3);
    OpbUnitAux *aux = opb_aux_init(b, u);
    if (aux) { aux->ai[0] = sel; aux->af[3] = -INFINITY; }
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) { p->is_heal = true; p->dmg_type = SH_DMG_HEAL; }

    opb_hook(ctx, SH_HOOK_TICK, monstr_on_tick, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_ATTACK, monstr_on_attack, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_HEAL, monstr_on_heal, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_FATAL, monstr_on_fatal, (void *)(intptr_t)u->slot, 10, false);

    if (sel == 1) {
        opb_setup_charges(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_ATTACK,
            opb_sp_cost(u, 3.0), opb_init_sp(u, 0.0), opb_max_charges(u, 2),
            true, NULL, NULL, monstr_s1_atk, NULL);
    } else if (sel == 2) {
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SKILL_RANGE, SH_SP_TIME,
            opb_sp_cost(u, 35.0), opb_init_sp(u, 20.0), opb_dur(u, 30.0), NULL, NULL, NULL, NULL, NULL);
        opb_set_trigger_grid(sk, OPB_GRID_MONSTR_S2, 12);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.80);
        sb.bat_pct = opb_skill_bat_mod(b, u, sh_kit_bb(u, "base_attack_time", -1.5));
        sb.block_cnt = sh_kit_bb(u, "block_cnt", 3.0);
        sb.hp_flat = sh_kit_bb(u, "max_hp", 5000.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot,
            opb_is_synthetic_arena(ctx->rt, u->slot) ? SH_TRIG_DEFAULT : SH_TRIG_NEVER, SH_SP_TIME,
            opb_sp_cost(u, 45.0), opb_init_sp(u, 25.0), opb_dur(u, 25.0), &sb,
            monstr_s3_start, monstr_s3_end, monstr_s3_tick, NULL);
    }
    return true;
}

/* =========================================================================
 * Operator 22: char_4138_narant (娜仁图亚 — Loopshooter Sniper)
 * ========================================================================= */

static void narant_steal_apply_enemy(ShBattle *b, int32_t eslot) {
    if (!opb_valid_slot(b, eslot) || !b->units[eslot].alive) return;
    double max_a = 0.0, max_d = 0.0;
    for (int32_t i = 0; i < OPB_STEAL_CAP; i++) {
        if (!g_opb_steal[i].active || g_opb_steal[i].battle != b || g_opb_steal[i].enemy_slot != eslot) continue;
        if (g_opb_steal[i].atk_stolen > max_a) max_a = g_opb_steal[i].atk_stolen;
        if (g_opb_steal[i].def_stolen > max_d) max_d = g_opb_steal[i].def_stolen;
    }
    if (max_a <= 0.0 && max_d <= 0.0) {
        sh_kit_remove_buff_tag(b, eslot, "narant:stolen");
        return;
    }
    ShKitBuffSpec sb = {0};
    sb.atk_flat = -max_a;
    sb.def_flat = -max_d;
    sh_kit_add_buff(b, eslot, -1, "narant:stolen", &sb);
}

static void narant_steal_on_hit(ShBattle *b, ShUnit *u, OpbUnitAux *aux, ShUnit *e) {
    if (!aux || !sh_kit_unit_up(u) || !e || !e->alive || e->side != SH_SIDE_ENEMY) return;
    double sa = sh_kit_talent_bb(u, 0, "attack@steal_atk", 27.0);
    double sd = sh_kit_talent_bb(u, 0, "attack@steal_def", 21.0);
    double cap_a = sh_kit_talent_bb(u, 0, "attack@steal_atk_max", 270.0);
    double cap_d = sh_kit_talent_bb(u, 0, "attack@steal_def_max", 210.0);
    if (sa <= 0.0 && sd <= 0.0) return;
    int32_t times = (aux->ab[0] && sh_kit_cheb_dist(u, e) <= 1) ? 2 : 1;

    OpbStealRec *rec = NULL;
    int32_t free_idx = -1;
    for (int32_t i = 0; i < OPB_STEAL_CAP; i++) {
        if (g_opb_steal[i].active) {
            if (g_opb_steal[i].battle == b && g_opb_steal[i].thief_slot == u->slot &&
                g_opb_steal[i].enemy_slot == e->slot && g_opb_steal[i].enemy_id == e->id) {
                rec = &g_opb_steal[i]; break;
            }
        } else if (free_idx < 0) free_idx = i;
    }
    if (!rec && free_idx >= 0) {
        rec = &g_opb_steal[free_idx];
        memset(rec, 0, sizeof(*rec));
        rec->active = true;
        rec->battle = b;
        rec->thief_slot = u->slot;
        rec->thief_id = u->id;
        rec->enemy_slot = e->slot;
        rec->enemy_id = e->id;
    }
    for (int32_t t = 0; t < times; t++) {
        aux->af[0] = fmin(cap_a, aux->af[0] + sa);
        aux->af[1] = fmin(cap_d, aux->af[1] + sd);
        if (rec) {
            rec->atk_stolen = fmin(cap_a, rec->atk_stolen + sa);
            rec->def_stolen = fmin(cap_d, rec->def_stolen + sd);
        }
    }
    ShKitBuffSpec lb = {0};
    lb.atk_flat = aux->af[0];
    lb.def_flat = aux->af[1];
    sh_kit_add_buff(b, u->slot, u->slot, "talent:narant:loot", &lb);
    narant_steal_apply_enemy(b, e->slot);
}

static void narant_s3_recall_blast(ShBattle *b, ShUnit *u) {
    if (!sh_kit_unit_up(u)) return;
    int32_t n = (int32_t)floor(sh_kit_bb(u, "attack@aoe.max_target", 3.0));
    double sc = sh_kit_bb(u, "atk_scale_aoe", 1.8);
    double slug = sh_kit_bb(u, "sluggish", 1.5);
    int32_t foes[32];
    int32_t fn = sh_kit_pick_n_targets(b, u->slot, OPB_GRID_X4, 9, SH_SORT_NEAREST_GOAL, n > 0 ? n : 3, true, false, foes);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
    o.is_skill = true;
    for (int32_t i = 0; i < fn; i++) {
        sh_kit_deal_damage(b, u->slot, foes[i], &o);
        if (b->units[foes[i]].alive && slug > 0.0) sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_SLUGGISH, slug, 0.0);
    }
}

static OpbNarantBoom *narant_boom_get(const ShBattle *b, const ShUnit *u, bool create) {
    int32_t free_idx = -1;
    for (int32_t i = 0; i < OPB_NBOOM_CAP; i++) {
        if (g_opb_nboom[i].active) {
            if (g_opb_nboom[i].battle == b && g_opb_nboom[i].owner_slot == u->slot &&
                g_opb_nboom[i].owner_id == u->id) {
                return &g_opb_nboom[i];
            }
        } else if (free_idx < 0) {
            free_idx = i;
        }
    }
    if (!create || free_idx < 0) return NULL;
    OpbNarantBoom *bm = &g_opb_nboom[free_idx];
    memset(bm, 0, sizeof(*bm));
    bm->active = true;
    bm->battle = b;
    bm->owner_slot = u->slot;
    bm->owner_id = u->id;
    bm->deploy_seq = u->deploy_seq;
    bm->phase = 0;
    return bm;
}

static void narant_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    /* Shorten each row by its own farthest column */
    if (u->ally_idx >= 0 && b->ally_ranges) {
        const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
        int32_t drop = (int32_t)lround(-sh_kit_bb(u, "ability_range_forward_extend", -1.0));
        if (drop < 0) drop = 0;
        int32_t rel[SH_MAX_RANGE_CELLS * 2];
        int32_t rcnt = 0;
        for (int32_t i = 0; i < ar->rel_range_count; i++) {
            int32_t ri = ar->rel_range_rc[i * 2];
            int32_t ci = ar->rel_range_rc[i * 2 + 1];
            int32_t row_max = ci;
            for (int32_t j = 0; j < ar->rel_range_count; j++) {
                if (ar->rel_range_rc[j * 2] == ri && ar->rel_range_rc[j * 2 + 1] > row_max) {
                    row_max = ar->rel_range_rc[j * 2 + 1];
                }
            }
            if (ci <= row_max - drop) {
                rel[rcnt * 2] = ri;
                rel[rcnt * 2 + 1] = ci;
                rcnt++;
            }
        }
        if (rcnt > 0) opb_apply_range(b, u, rel, rcnt);
    }
}

static void narant_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    opb_restore_range(b, u);
}

static void narant_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)b; (void)u; (void)ud;
}

static void narant_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)b; (void)u; (void)r; (void)ud;
}

static void narant_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)b; (void)u; (void)ud;
}

static void narant_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)b; (void)u; (void)r; (void)ud;
}

static void narant_miss_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)ud;
    if (!b || !hc || hc->cancel) return;
    if (hc->dmg_type != SH_DMG_PHYS && hc->dmg_type != SH_DMG_ARTS) return;
    if (!opb_valid_slot(b, hc->source_slot)) return;
    ShUnit *e = &b->units[hc->source_slot];
    if (e->side != SH_SIDE_ENEMY) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!rt) return;
    double best = 0.0;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t as = b->ally_slots[i];
        if (!opb_valid_slot(b, as)) continue;
        if (strcmp(rt->states[as].char_id, "char_4138_narant") != 0) continue;
        ShUnit *nu = &b->units[as];
        if (!sh_kit_unit_up(nu) || sh_kit_cheb_dist(nu, e) > 1) continue;
        double cut = (hc->dmg_type == SH_DMG_ARTS)
            ? fabs(sh_kit_talent_bb(nu, 1, "damage_hitrate_magical", -0.20))
            : fabs(sh_kit_talent_bb(nu, 1, "damage_hitrate_physical", -0.20));
        if (cut > best) best = cut;
    }
    if (best > 0.0 && sh_rng_chance(&b->rng, fmin(1.0, best))) {
        hc->cancel = true;
        hc->stop_propagation = true;
    }
}

static void narant_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->cancel || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);

    /* Outgoing attack: LPS-X near bonus (attack hits only, not S3 recall blast) */
    if (hc->source_slot == slot && opb_valid_slot(b, hc->target_slot) && !(aux && aux->ab[2])) {
        ShUnit *t = &b->units[hc->target_slot];
        double near_mul = sh_kit_trait_bb(u, "atk_scale", 1.0);
        if (near_mul != 1.0 && sh_kit_cheb_dist(u, t) <= 1) hc->amount *= near_mul;
    }
}

static void narant_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (aux) {
        aux->af[0] = 0.0;
        aux->af[1] = 0.0;
        aux->af[2] = -INFINITY;
        aux->ai[3] = -1;
    }
    OpbNarantBoom *bm = narant_boom_get(b, u, false);
    if (bm) { bm->phase = 0; bm->deploy_seq = u->deploy_seq; }
}

static void narant_on_hit_steal(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->cancel || hc->prevented || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    /* T1 steal runs before mitigation and before target can die (damageBeforeApply) on attack hits only */
    if (hc->source_slot == slot && opb_valid_slot(b, hc->target_slot) && !aux->ab[2] &&
        hc->dmg_type != SH_DMG_HEAL && hc->dmg_type != SH_DMG_ELEMENTAL) {
        ShUnit *t = &b->units[hc->target_slot];
        if (t->side == SH_SIDE_ENEMY && t->alive) narant_steal_on_hit(b, u, aux, t);
    }
}

static void narant_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    if (hc->target_slot == slot && hc->amount > 0.0) aux->af[2] = b->time; /* last hurt */
}

static void narant_on_death(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot) return;
    OpbNarantBoom *bm = narant_boom_get(b, &b->units[slot], false);
    if (bm) bm->phase = 0;
    for (int32_t i = 0; i < OPB_STEAL_CAP; i++) {
        if (g_opb_steal[i].active && g_opb_steal[i].battle == b && g_opb_steal[i].thief_slot == slot) {
            int32_t eslot = g_opb_steal[i].enemy_slot;
            g_opb_steal[i].active = false;
            narant_steal_apply_enemy(b, eslot);
        }
    }
}

static bool narant_start_s1_bounce(ShBattle *b, ShUnit *u, OpbNarantBoom *bm) {
    if (bm->bounces_left <= 0 || !sh_kit_unit_up(u) || u->deploy_seq != bm->deploy_seq) return false;
    int32_t foes[32];
    int32_t fn = sh_kit_enemies_in_radius(b, u->slot, bm->x, bm->y, 1.7, true, false, false, foes, 32);
    int32_t best = -1;
    int32_t best_seen = 2;
    double best_d2 = INFINITY;
    int32_t best_seq = INT32_MAX;
    for (int32_t k = 0; k < fn; k++) {
        int32_t es = foes[k];
        if (es == bm->on_slot || !b->units[es].alive) continue;
        int32_t is_seen = 0;
        for (int32_t j = 0; j < bm->seen_count; j++) { if (bm->seen_slots[j] == es) { is_seen = 1; break; } }
        double dx = b->units[es].x - bm->x, dy = b->units[es].y - bm->y;
        double d2 = dx * dx + dy * dy;
        int32_t seq = b->units[es].spawn_seq;
        if (is_seen < best_seen ||
            (is_seen == best_seen && (d2 < best_d2 - 1e-12 || (fabs(d2 - best_d2) <= 1e-12 && seq < best_seq)))) {
            best_seen = is_seen; best_d2 = d2; best_seq = seq; best = es;
        }
    }
    if (best < 0) return false;
    bm->bounces_left--;
    bm->target_slot = best;
    bm->target_id = b->units[best].id;
    bm->tx = b->units[best].x;
    bm->ty = b->units[best].y;
    bm->phase = 2;
    bm->speed = 6.0;
    return true;
}

static void narant_enter_return(ShUnit *u, OpbNarantBoom *bm) {
    bm->phase = 4;
    bm->speed = 3.75;
    bm->tx = u->x;
    bm->ty = u->y;
    bm->passed_count = 0;
}

static void narant_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux || !rt) return;
    double dt = (hc && hc->dt > 0.0) ? hc->dt : SH_TICK;

    /* LPS-Y stage 3: unhurt ATK bonus */
    double atk = opb_hidden_bb(rt, u, "atk", 0.0);
    double iv = opb_hidden_bb(rt, u, "interval", 0.0);
    if (atk > 0.0 && iv > 0.0) {
        ShKitBuffSpec cb = {0};
        cb.atk_pct = atk;
        sh_kit_hold_buff(b, slot, slot, "talent:narant:calm",
                         sh_kit_unit_up(u) && (b->time - aux->af[2] >= iv - 1e-9), &cb);
    }

    if (!sh_kit_unit_up(u)) return;
    OpbNarantBoom *bm = narant_boom_get(b, u, true);
    if (!bm) return;

    /* Step active Loopshooter boomerang */
    if (bm->phase != 0) {
        if (u->deploy_seq != bm->deploy_seq) {
            bm->phase = 0;
        } else {
            if (bm->phase == 1 || bm->phase == 2) {
                if (opb_valid_slot(b, bm->target_slot) && b->units[bm->target_slot].id == bm->target_id &&
                    b->units[bm->target_slot].alive && !b->units[bm->target_slot].hidden) {
                    bm->tx = b->units[bm->target_slot].x;
                    bm->ty = b->units[bm->target_slot].y;
                }
            } else if (bm->phase == 4) {
                bm->tx = u->x;
                bm->ty = u->y;
            }
            double dx = bm->tx - bm->x, dy = bm->ty - bm->y;
            double dist = sh_hypot_fast(dx, dy);
            double step = bm->speed * dt;
            bool arrived = (dist <= step + 1e-9);
            if (arrived) {
                bm->x = bm->tx;
                bm->y = bm->ty;
            } else if (dist > 1e-12) {
                bm->x += (dx / dist) * step;
                bm->y += (dy / dist) * step;
            }
            /* S2 return sweep hits every enemy within projectile_range once */
            if (bm->phase == 4 && bm->is_skill && bm->mode == 2) {
                double r = sh_kit_bb(u, "attack@projectile_range", 1.0);
                double cb_sc = sh_kit_bb(u, "attack@atk_scale_comeback", 1.4);
                int32_t foes[32];
                int32_t fn = sh_kit_enemies_in_radius(b, slot, bm->x, bm->y, r, true, false, false, foes, 32);
                ShKitDmgOpts o;
                sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, cb_sc);
                o.is_attack = true;
                o.is_skill = true;
                for (int32_t i = 0; i < fn; i++) {
                    int32_t eid = b->units[foes[i]].id;
                    bool seen = false;
                    for (int32_t j = 0; j < bm->passed_count; j++) {
                        if (bm->passed_ids[j] == eid) { seen = true; break; }
                    }
                    if (seen) continue;
                    if (bm->passed_count < 32) bm->passed_ids[bm->passed_count++] = eid;
                    sh_kit_deal_damage(b, slot, foes[i], &o);
                }
            }
            if (arrived) {
                if (bm->phase == 1) {
                    /* Outbound hit */
                    bool tgt_ok = opb_valid_slot(b, bm->target_slot) &&
                                  b->units[bm->target_slot].id == bm->target_id &&
                                  b->units[bm->target_slot].alive;
                    if (tgt_ok) {
                        ShKitDmgOpts o;
                        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, bm->dmg_scale);
                        o.is_attack = true;
                        o.is_skill = bm->is_skill;
                        int32_t nh = (bm->is_skill && bm->mode == 3) ? bm->s3_cnt : 1;
                        for (int32_t h = 0; h < nh && b->units[bm->target_slot].alive; h++) {
                            sh_kit_deal_damage(b, slot, bm->target_slot, &o);
                        }
                        if (bm->is_skill && bm->mode == 2 && b->units[bm->target_slot].alive) {
                            double sl = sh_kit_bb(u, "attack@sluggish", 1.0);
                            if (sl > 0.0) sh_kit_apply_status(b, bm->target_slot, slot, SH_STATUS_SLUGGISH, sl, 0.0);
                        }
                    }
                    if (bm->is_skill && bm->mode == 1) {
                        bm->seen_count = 0;
                        if (tgt_ok) bm->seen_slots[bm->seen_count++] = bm->target_slot;
                        bm->on_slot = tgt_ok ? bm->target_slot : -1;
                        bm->bounces_left = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "attack@times", 3.0)));
                        if (!narant_start_s1_bounce(b, u, bm)) narant_enter_return(u, bm);
                    } else if (bm->is_skill && bm->mode == 2) {
                        double vx = bm->x - u->x, vy = bm->y - u->y;
                        double vlen = sh_hypot_fast(vx, vy);
                        if (vlen > 1e-9) { vx /= vlen; vy /= vlen; }
                        else { int32_t dr = 0, dc = 0; sh_dir_vec((ShDir)u->dir, &dr, &dc); vx = (double)dc; vy = (double)dr; }
                        double ahead = fmax(0.0, sh_kit_bb(u, "attack@move_ahead_time", 0.5));
                        bm->tx = bm->x + vx * ahead;
                        bm->ty = bm->y + vy * ahead;
                        bm->phase = 3;
                        bm->speed = 1.0;
                    } else {
                        narant_enter_return(u, bm);
                    }
                } else if (bm->phase == 2) {
                    /* S1 bounce hit */
                    bool tgt_ok = opb_valid_slot(b, bm->target_slot) &&
                                  b->units[bm->target_slot].id == bm->target_id &&
                                  b->units[bm->target_slot].alive;
                    if (tgt_ok) {
                        if (bm->seen_count < 16) bm->seen_slots[bm->seen_count++] = bm->target_slot;
                        bm->on_slot = bm->target_slot;
                        ShKitDmgOpts o;
                        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, bm->dmg_scale);
                        o.is_attack = true;
                        o.is_skill = true;
                        sh_kit_deal_damage(b, slot, bm->target_slot, &o);
                    } else {
                        bm->on_slot = -1;
                    }
                    if (!narant_start_s1_bounce(b, u, bm)) narant_enter_return(u, bm);
                } else if (bm->phase == 3) {
                    /* S2 dash complete -> start return sweep */
                    narant_enter_return(u, bm);
                } else if (bm->phase == 4) {
                    /* Caught! */
                    bool flight_s3 = (bm->is_skill && bm->mode == 3);
                    int32_t s3_cnt = bm->s3_cnt;
                    bm->phase = 0;
                    /* LPS-Y catch counter */
                    int32_t every = (int32_t)floor(sh_kit_trait_bb(u, "come_back_cnt", 0.0));
                    double sp = sh_kit_trait_bb(u, "sp", 0.0);
                    if (every > 0 && sp > 0.0) {
                        aux->ai[1] += flight_s3 ? s3_cnt : 1;
                        while (aux->ai[1] >= every) {
                            aux->ai[1] -= every;
                            sh_kit_grant_sp(rt, slot, sp, SH_SP_REASON_GRANT);
                        }
                    }
                    if (flight_s3) {
                        aux->ab[2] = true;
                        narant_s3_recall_blast(b, u);
                        aux->ab[2] = false;
                    }
                }
            }
        }
    }

    /* Throw new boomerang when idle, atk_cd ready, and able to act */
    if (bm->phase == 0 && u->atk_cd <= 0.0) {
        const ShUnitStats *us = sh_unit_stats_fast(b, u);
        if (!(us->flags & (SH_FLAG_STUN | SH_FLAG_FREEZE | SH_FLAG_SLEEP | SH_FLAG_DISARM | SH_FLAG_FEAR))) {
            int32_t tgt = -1;
            if (sh_kit_pick_n_targets(b, slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, &tgt) > 0) {
                ShSkillRuntime *sk = sh_kit_skill_rt(rt, slot);
                bool sk_on = (sk && sk->active);
                u->atk_cd = us->interval;
                u->last_attack_at = b->time;
                u->stat_attacks++;
                if (sk && !sk->active && sk->sp_type == SH_SP_ATTACK && !(us->flags & SH_FLAG_NO_SP)) {
                    sh_kit_grant_sp(rt, slot, 1.0, SH_SP_REASON_ATTACK);
                }
                bm->deploy_seq = u->deploy_seq;
                bm->phase = 1;
                bm->is_skill = sk_on;
                bm->mode = sk_on ? aux->ai[0] : 0;
                bm->target_slot = tgt;
                bm->target_id = b->units[tgt].id;
                bm->x = u->x;
                bm->y = u->y;
                bm->tx = b->units[tgt].x;
                bm->ty = b->units[tgt].y;
                bm->speed = 15.0;
                bm->s3_cnt = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "cnt", 3.0)));
                if (sk_on && aux->ai[0] == 1) bm->dmg_scale = sh_kit_bb(u, "attack@atk_scale", 1.6);
                else if (sk_on && aux->ai[0] == 2) bm->dmg_scale = sh_kit_bb(u, "attack@atk_scale", 1.9);
                else if (sk_on && aux->ai[0] == 3) bm->dmg_scale = sh_kit_bb(u, "attack@atk_scale", 1.25);
                else bm->dmg_scale = 1.0;
            }
        }
    }
}

static bool kit_char_4138_narant(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opb_sel_skill(ctx, "skchr_narant_1", "skchr_narant_2", "skchr_narant_3", 3);
    OpbUnitAux *aux = opb_aux_init(b, u);
    if (aux) {
        aux->ai[0] = sel;
        aux->ai[3] = -1;
        aux->ab[0] = opb_has_mod(ctx, "uniequip_002_narant", 2); /* double steal near */
        aux->af[2] = -INFINITY;
    }

    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) { p->can_hit_fly = true; p->no_attack = true; }

    /* T2 permanent phys+arts dodge (persist across redeploys!) */
    double dp = sh_kit_talent_bb(u, 1, "prob", 0.38);
    if (dp > 0.0) {
        ShKitBuffSpec db = {0};
        db.dodge_phys = dp;
        db.dodge_arts = dp;
        db.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "talent:narant:dodge", &db);
    }

    opb_hook(ctx, SH_HOOK_DEPLOY, narant_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    if (sh_kit_once(ctx->rt, "opb:narant:miss")) {
        opb_hook(ctx, SH_HOOK_HIT, narant_miss_on_hit, NULL, 300, false);
    }
    opb_hook(ctx, SH_HOOK_HIT, narant_on_hit, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_HIT, narant_on_hit_steal, (void *)(intptr_t)u->slot, -1000, false);
    opb_hook(ctx, SH_HOOK_DAMAGED, narant_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_DEATH, narant_on_death, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_TICK, narant_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 15.0), opb_init_sp(u, 0.0), 0.0, NULL, narant_s1_start, narant_s1_end, NULL, NULL);
    } else if (sel == 2) {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            opb_sp_cost(u, 18.0), opb_init_sp(u, 10.0), opb_dur(u, 30.0), NULL,
            narant_s2_start, narant_s2_end, NULL, NULL);
    } else {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 35.0), opb_init_sp(u, 20.0), opb_dur(u, 20.0), NULL,
            narant_s3_start, narant_s3_end, NULL, NULL);
    }
    return true;
}

/* =========================================================================
 * Operator 23: char_4212_nasti (娜斯提 — Artificer Supporter)
 * ========================================================================= */

static void nasti_add_shield(ShBattle *b, ShUnit *owner, int32_t dst_slot, const char *key,
                             double each_ratio, double cap_ratio) {
    if (!opb_valid_slot(b, dst_slot) || !b->units[dst_slot].alive || !sh_kit_unit_up(owner)) return;
    double omhp = sh_unit_stats_fast(b, owner)->max_hp;
    double cap = omhp * cap_ratio;
    double have = opb_buff_shield(b, &b->units[dst_slot], key);
    double next = fmin(cap, have + omhp * each_ratio);
    if (next > have + 1e-9) {
        if (sh_kit_has_buff(b, dst_slot, key)) opb_set_buff_shield(b, &b->units[dst_slot], key, next);
        else sh_kit_add_shield(b, dst_slot, owner->slot, key, next, INFINITY, 0u);
    }
}

static void nasti_spawn_device(ShKitRuntime *rt, ShBattle *b, ShUnit *u, OpbUnitAux *aux) {
    if (!rt || !b || !u || !aux || !sh_kit_unit_up(u) || aux->ai[1] <= 0) return;
    if (!opb_is_synthetic_arena(rt, u->slot)) return;
    int32_t alive = 0;
    for (int32_t i = 0; i < aux->tok_count; i++) {
        if (aux->tok_meta[i] != 99 && opb_valid_slot(b, aux->tok_slots[i]) && sh_kit_unit_up(&b->units[aux->tok_slots[i]])) alive++;
    }
    if (alive >= 2) return;
    int32_t r = 0, c = 0;
    if (!sh_kit_free_tile_around(b, u, false, true, &r, &c)) return;

    ShTokenSpec sp;
    sh_token_spec_init(&sp, SH_TOK_SUMMON_RANGED);
    sp.ground = true;
    sp.untargetable = true;
    sp.leaves_with_owner = true;
    sp.base.max_hp = aux->ai[0] == 2 ? 8.0 : 1200.0;
    sp.base.block_cnt = 0.0;
    sp.profile.no_attack = true;
    const char *tid = aux->ai[0] == 1 ? "token_10059_nasti_nstdef" :
                      aux->ai[0] == 2 ? "token_10060_nasti_nstchr" : "token_10061_nasti_nstbld";
    int32_t dslot = sh_kit_spawn_token(rt, u->slot, tid, r, c, (ShDir)u->dir, &sp);
    if (dslot >= 0) {
        aux->ai[1]--;
        if (aux->ai[0] == 2) b->units[dslot].hp = 3.0; /* init_hp = 3/8 */
        if (aux->tok_count < 8) {
            aux->tok_slots[aux->tok_count] = dslot;
            aux->tok_timers[aux->tok_count] = b->time;
            aux->tok_meta[aux->tok_count] = 0;
            aux->tok_count++;
        }
        ShKitBuffSpec db = {0};
        db.flags = SH_FLAG_UNTARGETABLE | SH_FLAG_INVULNERABLE | SH_FLAG_NO_HEAL;
        db.persist = true;
        sh_kit_add_buff(b, dslot, u->slot, "nasti:device", &db);

        /* S3: 小工程师 builds Platform ahead on free low tile if none exists */
        if (aux->ai[0] == 3 && (aux->ai[3] < 0 || !opb_valid_slot(b, aux->ai[3]) || !sh_kit_unit_up(&b->units[aux->ai[3]]))) {
            int32_t fr = 0, fc = 1;
            sh_dir_vec((ShDir)u->dir, &fr, &fc);
            int32_t pr = r + fr, pc = c + fc;
            const ShGrid *g = sh_battle_grid_ro(b);
            if (g && sh_grid_in_rect(g, pr, pc) && b->occ[pr * SH_COLS + pc] < 0 && g->tiles[pr * SH_COLS + pc].height == SH_HEIGHT_LOW) {
                ShTokenSpec psp;
                sh_token_spec_init(&psp, SH_TOK_SUMMON_MELEE);
                psp.ground = true;
                psp.base.max_hp = 2000.0;
                psp.base.def = 200.0;
                psp.base.block_cnt = 0.0;
                psp.profile.no_attack = true;
                int32_t pslot = sh_kit_spawn_token(rt, u->slot, "token_10061_nasti_nstbld", pr, pc, (ShDir)u->dir, &psp);
                if (pslot >= 0) {
                    aux->ai[3] = pslot;
                    aux->ai[4] = 0; /* platform level 0..3 */
                    aux->af[4] = 0.0; /* platform SP */
                    ShKitBuffSpec pin = {0};
                    pin.flags = SH_FLAG_UNTARGETABLE | SH_FLAG_INVULNERABLE | SH_FLAG_NO_HEAL;
                    pin.persist = true;
                    sh_kit_add_buff(b, pslot, u->slot, "nasti:platform:inert", &pin);
                }
            }
        }
    }
}

static void nasti_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux && aux->ai[1] < aux->ai[2]) aux->ai[1]++;
    opb_save_profile(b, u);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) p->max_targets = 2;
}

static void nasti_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    opb_restore_profile(b, u);
}

static void nasti_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opb_save_profile(b, u);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) p->no_attack = true;
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (!aux) return;
    aux->af[2] = 0.0; /* self shield acc */
    aux->af[3] = 0.05; /* device pulse acc */
    for (int32_t i = 0; i < aux->tok_count; i++) {
        if (opb_valid_slot(b, aux->tok_slots[i]) && sh_kit_unit_up(&b->units[aux->tok_slots[i]])) aux->tok_meta[i] = 1;
    }
}

static void nasti_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    double sev = sh_kit_bb(u, "attack@nasti_s2[update_shield].interval", 0.5);
    double seach = sh_kit_bb(u, "attack@nasti_s2[update_shield].shield_each_hp_rate", 0.15);
    double smax = sh_kit_bb(u, "attack@nasti_s2[update_shield].shield_max_hp_rate", 1.20);
    aux->af[2] += dt;
    if (aux->af[2] >= sev - 1e-9) {
        aux->af[2] -= sev;
        nasti_add_shield(b, u, u->slot, "nasti:s2shield", seach, smax);
    }
    aux->af[3] -= dt;
    if (aux->af[3] <= 1e-9) {
        aux->af[3] += 0.5;
        ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
        double teach = sh_kit_bb(u, "talent@shield_each_hp_rate", 0.15);
        double tcap = sh_kit_bb(u, "talent@shield_max_hp_rate", 1.00);
        for (int32_t i = 0; i < aux->tok_count; i++) {
            int32_t dslot = aux->tok_slots[i];
            if (aux->tok_meta[i] != 1 || !opb_valid_slot(b, dslot) || !sh_kit_unit_up(&b->units[dslot])) continue;
            int32_t allies[16];
            int32_t an = sh_kit_allies_in_range(b, dslot, OPB_GRID_FRONT1, 2, true, true, allies, 16);
            for (int32_t j = 0; j < an; j++) {
                sh_kit_grant_sp(rt, allies[j], 1.0, SH_SP_REASON_GRANT);
                nasti_add_shield(b, u, allies[j], "nasti:shield", teach, tcap);
            }
            sh_deal_hp_lose(b, dslot, dslot, 1.0);
        }
    }
}

static void nasti_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    opb_restore_profile(b, u);
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    for (int32_t i = 0; i < aux->tok_count; i++) {
        if (aux->tok_meta[i] == 1 && opb_valid_slot(b, aux->tok_slots[i]) && sh_kit_unit_up(&b->units[aux->tok_slots[i]])) {
            sh_battle_kill_unit(b, aux->tok_slots[i], -1);
            aux->tok_meta[i] = 0;
        }
    }
    if (aux->ai[1] < aux->ai[2]) aux->ai[1]++;
}

static void nasti_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux && aux->ai[1] < aux->ai[2]) aux->ai[1]++;
}

static void nasti_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || !sh_kit_unit_up(u)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    double dt = hc && hc->dt > 0.0 ? hc->dt : b->dt;
    bool sk_on = sh_kit_skill_active(rt, slot);

    aux->af[0] += dt;
    if (aux->af[0] >= 0.25) {
        aux->af[0] = 0.0;
        nasti_spawn_device(rt, b, u, aux);
        /* T2 Safety First: check ranged enemies -> upgrade Protect + SP to ranged ops */
        if (!aux->ab[0]) {
            for (int32_t i = 0; i < b->enemy_count; i++) {
                int32_t eslot = b->enemy_slots[i];
                if (opb_valid_slot(b, eslot) && b->units[eslot].alive && b->units[eslot].is_ranged_enemy) {
                    aux->ab[0] = true; break;
                }
            }
        }
        double res_base = sh_kit_talent_bb(u, 1, "nasti_t2[res].damage_resistance", 0.12);
        double res_plus = sh_kit_talent_bb(u, 1, "nasti_t2[res_plus].damage_resistance", 0.18);
        if (!aux->ab[0]) {
            opb_hold_protect(b, slot, slot, res_base, 0.35);
        } else {
            opb_hold_protect(b, slot, slot, res_plus, 0.35);
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t aslot = b->ally_slots[i];
                if (aslot == slot || !opb_valid_slot(b, aslot)) continue;
                ShUnit *a = &b->units[aslot];
                if (a->kind == SH_KIND_OP && sh_kit_unit_up(a) && !a->ground) {
                    opb_hold_protect(b, aslot, slot, res_plus, 0.35);
                }
            }
        }
    }

    if (aux->ab[0]) {
        double sp_iv = sh_kit_talent_bb(u, 1, "nasti_t2[add_sp].interval", 6.0);
        aux->af[1] += dt;
        if (sp_iv > 0.0 && aux->af[1] >= sp_iv - 1e-9) {
            aux->af[1] -= sp_iv;
            sh_kit_grant_sp(rt, slot, 1.0, SH_SP_REASON_GRANT);
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t aslot = b->ally_slots[i];
                if (aslot == slot || !opb_valid_slot(b, aslot)) continue;
                ShUnit *a = &b->units[aslot];
                if (a->kind == SH_KIND_OP && sh_kit_unit_up(a) && !a->ground) {
                    sh_kit_grant_sp(rt, aslot, 1.0, SH_SP_REASON_GRANT);
                }
            }
        }
    }

    /* Device ticking (S1 DEF aura + bleed, S2 self-heal, S3 platform SP/upgrade) */
    for (int32_t i = 0; i < aux->tok_count; i++) {
        int32_t dslot = aux->tok_slots[i];
        if (!opb_valid_slot(b, dslot) || !sh_kit_unit_up(&b->units[dslot])) continue;
        ShUnit *dev = &b->units[dslot];
        if (aux->ai[0] == 1) {
            int32_t allies[16];
            int32_t an = sh_kit_allies_in_range(b, dslot, OPB_GRID_FRONT1, 2, true, true, allies, 16);
            ShKitBuffSpec db = {0};
            db.def_pct = sk_on ? sh_kit_bb(u, "talent@def", 0.50) : 0.25;
            if (sk_on) db.block_cnt = 1.0;
            for (int32_t j = 0; j < an; j++) sh_kit_add_timed_buff(b, allies[j], dslot, "nasti:nstdef", 0.35, &db);
            if (sk_on && b->time - aux->tok_timers[i] >= 1.0 - 1e-9) {
                aux->tok_timers[i] += 1.0;
                sh_deal_hp_lose(b, dslot, dslot, sh_unit_stats_fast(b, dev)->max_hp * 0.025);
            }
        } else if (aux->ai[0] == 2) {
            if (!sk_on && dev->hp < sh_unit_stats_fast(b, dev)->max_hp - 1e-6 && b->time - aux->tok_timers[i] >= 6.0 - 1e-9) {
                aux->tok_timers[i] = b->time;
                sh_kit_heal(b, dslot, dslot, 1.0, false, 0.0, true);
            }
        } else if (aux->ai[0] == 3 && aux->ai[3] >= 0 && opb_valid_slot(b, aux->ai[3]) && sh_kit_unit_up(&b->units[aux->ai[3]])) {
            if (b->time - aux->tok_timers[i] >= 1.0 - 1e-9) {
                aux->tok_timers[i] += 1.0;
                ShUnit *plat = &b->units[aux->ai[3]];
                if (aux->ai[4] < 3) {
                    aux->af[4] += sk_on ? 3.0 : 2.0; /* self + engineer SP */
                    if (aux->af[4] >= 50.0) {
                        aux->af[4] = 0.0;
                        aux->ai[4]++;
                        if (aux->ai[4] == 1) {
                            sh_kit_remove_buff_tag(b, plat->slot, "nasti:platform:inert");
                            ShKitBuffSpec pb = {0};
                            pb.block_cnt = 1.0;
                            pb.flags = SH_FLAG_NO_HEAL;
                            pb.persist = true;
                            sh_kit_add_buff(b, plat->slot, slot, "nasti:platform:block", &pb);
                        } else {
                            ShKitBuffSpec pa = {0};
                            pa.hp_flat = aux->ai[4] == 2 ? 1000.0 : 2000.0;
                            pa.def_flat = aux->ai[4] == 2 ? 100.0 : 200.0;
                            pa.res_flat = aux->ai[4] == 2 ? 5.0 : 10.0;
                            pa.persist = true;
                            sh_kit_add_buff(b, plat->slot, slot, "nasti:platform:attr", &pa);
                        }
                    }
                }
                if (aux->ai[4] >= 1 && plat->hp < sh_unit_stats_fast(b, plat)->max_hp - 1e-6) {
                    double h = sh_kit_heal(b, dslot, plat->slot, sh_unit_stats_fast(b, plat)->max_hp * (sk_on ? 0.10 : 0.05), false, 0.0, true);
                    if (h > 0.0) sh_deal_hp_lose(b, dslot, dslot, sh_unit_stats_fast(b, dev)->max_hp * (sk_on ? 0.04 : 0.02));
                }
            }
        }
    }
}

static bool kit_char_4212_nasti(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opb_sel_skill(ctx, "skchr_nasti_1", "skchr_nasti_2", "skchr_nasti_3", 2);
    int32_t cap = (int32_t)floor(sh_kit_talent_bb(u, 0, "cnt", 3.0) + sh_kit_trait_bb(u, "cnt", 0.0));
    OpbUnitAux *aux = opb_aux_init(b, u);
    if (aux) { aux->ai[0] = sel; aux->ai[1] = cap; aux->ai[2] = cap; aux->ai[3] = -1; }

    opb_hook(ctx, SH_HOOK_TICK, nasti_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.80);
        sb.def_pct = sh_kit_bb(u, "def", 0.80);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 35.0), opb_init_sp(u, 20.0), opb_dur(u, 40.0), &sb,
            nasti_s1_start, nasti_s1_end, NULL, NULL);
    } else if (sel == 2) {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 25.0), opb_init_sp(u, 15.0), opb_dur(u, 4.0), NULL,
            nasti_s2_start, nasti_s2_end, nasti_s2_tick, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.90);
        sb.def_pct = sh_kit_bb(u, "def", 0.90);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 30.0), opb_init_sp(u, 15.0), opb_dur(u, 15.0), &sb,
            nasti_s3_start, NULL, NULL, NULL);
    }
    return true;
}

/* =========================================================================
 * Operator 24: char_450_necras (死芒 — Shaper Caster)
 * ========================================================================= */

static void necras_queue_push(OpbUnitAux *aux, int32_t n, bool has_hint, int32_t r, int32_t c) {
    if (!aux) return;
    for (int32_t i = 0; i < n && aux->nq_count < OPB_NECRAS_Q_CAP; i++) {
        int32_t tail = (aux->nq_head + aux->nq_count) % OPB_NECRAS_Q_CAP;
        aux->nq[tail].has_hint = has_hint;
        aux->nq[tail].r = r;
        aux->nq[tail].c = c;
        aux->nq_count++;
    }
}

static void necras_s1_strike(ShBattle *b, ShUnit *u, OpbUnitAux *aux, int32_t sslot) {
    if (!aux || aux->ai[0] != 1 || !sh_kit_unit_up(u) || !opb_valid_slot(b, sslot)) return;
    double sc = sh_kit_bb(u, "atk_scale", 1.8);
    double rad = sh_kit_bb(u, "range_radius", 1.5);
    if (sc <= 0.0) return;
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
    o.is_skill = true;
    sh_kit_deal_splash(b, u->slot, b->units[sslot].x, b->units[sslot].y, rad, &o, true, false, 64, NULL);
}

static void necras_upgrade_dragon(ShBattle *b, ShUnit *u, OpbUnitAux *aux) {
    if (!aux || aux->ai[1] < 0 || !opb_valid_slot(b, aux->ai[1])) return;
    ShUnit *d = &b->units[aux->ai[1]];
    if (!sh_kit_unit_up(d)) return;
    int32_t cap = (int32_t)floor(sh_kit_bb(u, "attack@max_stack_cnt", 6.0));
    if (aux->ai[2] < cap) aux->ai[2]++;
    int32_t n = aux->ai[2];
    int32_t third = n / 3;
    ShKitBuffSpec ub = {0};
    ub.hp_pct = sh_kit_bb(u, "attack@max_hp", 0.80) * (double)n;
    ub.atk_pct = sh_kit_bb(u, "attack@atk", 0.80) * (double)n;
    ub.def_pct = sh_kit_bb(u, "attack@def", 0.40) * (double)n;
    ub.block_cnt = (double)third;
    ub.range_extend = (double)third;
    ub.persist = true;
    sh_kit_add_buff(b, d->slot, u->slot, "necras:dragonUp", &ub);
    sh_kit_heal(b, d->slot, d->slot, sh_unit_stats_fast(b, d)->max_hp * sh_kit_bb(u, "attack@hp_ratio", 0.50),
                false, 0.0, true);
}

static void necras_step_queue(ShBattle *b, ShUnit *u, OpbUnitAux *aux) {
    if (!aux || aux->nq_count <= 0 || !sh_kit_unit_up(u)) return;
    OpbNecrasQ item = aux->nq[aux->nq_head];
    aux->nq_head = (aux->nq_head + 1) % OPB_NECRAS_Q_CAP;
    aux->nq_count--;

    int32_t max_cnt = (int32_t)floor(sh_kit_talent_bb(u, 0, "max_token_cnt", 3.0));
    int32_t alive = 0;
    for (int32_t i = 0; i < aux->tok_count; i++) {
        if (opb_valid_slot(b, aux->tok_slots[i]) && sh_kit_unit_up(&b->units[aux->tok_slots[i]])) alive++;
    }
    if (alive < max_cnt) {
        int32_t r = item.r, c = item.c;
        const ShGrid *g = sh_battle_grid_ro(b);
        bool ok = item.has_hint && g && sh_grid_in_rect(g, r, c) && b->occ[r * SH_COLS + c] < 0 &&
                  sh_grid_can_stand(g, r, c, false);
        if (!ok) ok = sh_kit_free_tile_around(b, u, false, true, &r, &c);
        if (ok) {
            ShTokenSpec sp;
            sh_token_spec_init(&sp, SH_TOK_SUMMON_MELEE);
            sp.ground = true;
            sp.leaves_with_owner = true;
            sp.base.max_hp = 2200.0;
            sp.base.atk = 620.0;
            sp.base.def = 280.0;
            sp.base.res = 15.0;
            sp.base.block_cnt = 1.0;
            sp.base.bat = 1.5;
            sp.base.aspd = 100.0;
            sp.profile.dmg_type = SH_DMG_ARTS;
            int32_t sslot = sh_kit_spawn_token(sh_kit_runtime_for_battle(b), u->slot,
                                               "token_10043_necras_skeltn", r, c, (ShDir)u->dir, &sp);
            if (sslot >= 0) {
                ShKitBuffSpec nh = {0};
                nh.flags = SH_FLAG_NO_HEAL;
                nh.persist = true;
                sh_kit_add_buff(b, sslot, u->slot, "necras:healFree", &nh);
                if (aux->tok_count < 8) {
                    aux->tok_slots[aux->tok_count] = sslot;
                    aux->tok_meta[aux->tok_count] = 0;
                    aux->tok_timers[aux->tok_count] = 0.0;
                    aux->tok_count++;
                }
                /* S3: first skeleton becomes Special Dragon form */
                bool has_dragon = aux->ai[1] >= 0 && opb_valid_slot(b, aux->ai[1]) && sh_kit_unit_up(&b->units[aux->ai[1]]);
                if (aux->ai[0] == 3 && !has_dragon) {
                    aux->ai[1] = sslot;
                    aux->ai[2] = 0;
                    ShKitBuffSpec dr = {0};
                    dr.hp_pct = 2.0;
                    dr.atk_pct = 2.0;
                    dr.def_pct = 1.0;
                    dr.res_flat = 10.0;
                    dr.bat_pct = opb_skill_bat_mod(b, &b->units[sslot], 0.7);
                    dr.block_cnt = 1.0;
                    dr.persist = true;
                    sh_kit_add_buff(b, sslot, u->slot, "necras:dragon", &dr);
                    b->units[sslot].hp = sh_unit_stats_fast(b, &b->units[sslot])->max_hp;
                }
                necras_s1_strike(b, u, aux, sslot);
                return;
            }
        }
    }
    /* At cap: upgrade un-upgraded normal skeleton (lowest HP) and heal to full */
    int32_t best = -1;
    bool best_fresh = false;
    double best_hp = 1e18;
    for (int32_t i = 0; i < aux->tok_count; i++) {
        int32_t sslot = aux->tok_slots[i];
        if (sslot == aux->ai[1] || !opb_valid_slot(b, sslot) || !sh_kit_unit_up(&b->units[sslot])) continue;
        bool fresh = !sh_kit_has_buff(b, sslot, "necras:upgrade");
        if (best < 0 || (fresh && !best_fresh) || (fresh == best_fresh && b->units[sslot].hp < best_hp)) {
            best = sslot; best_fresh = fresh; best_hp = b->units[sslot].hp;
        }
    }
    if (best >= 0) {
        if (best_fresh) {
            ShKitBuffSpec upb = {0};
            upb.hp_pct = sh_kit_talent_bb(u, 0, "max_hp", 0.50);
            upb.atk_pct = sh_kit_talent_bb(u, 0, "atk", 0.50);
            upb.def_pct = sh_kit_talent_bb(u, 0, "def", 0.50);
            upb.block_cnt = sh_kit_talent_bb(u, 0, "block_cnt", 1.0);
            upb.persist = true;
            sh_kit_add_buff(b, best, u->slot, "necras:upgrade", &upb);
            necras_s1_strike(b, u, aux, best);
        }
        sh_kit_heal(b, best, best, sh_unit_stats_fast(b, &b->units[best])->max_hp, false, 0.0, true);
    }
}

static void necras_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (!aux) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    int32_t n = 0;
    for (int32_t i = 0; i < aux->tok_count; i++) {
        int32_t sslot = aux->tok_slots[i];
        if (!opb_valid_slot(b, sslot) || !sh_kit_unit_up(&b->units[sslot])) continue;
        n += sh_kit_has_buff(b, sslot, "necras:upgrade") ? 2 : 1;
        sh_token_retreat(&rt->tokens, b, sslot, true);
    }
    necras_queue_push(aux, n > 0 ? n : 1, false, 0, 0);
}

static void necras_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    opb_save_profile(b, u);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) p->no_attack = true;
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (!aux) return;
    int32_t max_t = (int32_t)floor(sh_kit_bb(u, "max_target", 2.0));
    int32_t foes[16];
    int32_t fn = sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, max_t > 0 ? max_t : 2, true, false, foes);
    aux->id_count = 0;
    aux->af[1] = 0.0;
    for (int32_t i = 0; i < fn; i++) {
        opb_id_add(aux, foes[i], 0.0, b->units[foes[i]].deploy_seq);
        sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_SLEEP, sk->time_left, 0.0);
    }
}

static void necras_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    uint64_t fl = sh_unit_stats_fast(b, u)->flags;
    if (fl & (SH_FLAG_STUN | SH_FLAG_FREEZE | SH_FLAG_SILENCE)) {
        sh_skill_rt_end(sk, b, u, SH_SK_END_MANUAL);
        return;
    }
    double iv = sh_kit_bb(u, "interval", 0.5);
    double sc = sh_kit_bb(u, "atk_scale", 0.90);
    aux->af[1] += dt;
    int32_t alive_links = 0;
    bool fire = aux->af[1] >= iv - 1e-9;
    if (fire) aux->af[1] -= iv;
    for (int32_t i = 0; i < aux->id_count; i++) {
        int32_t eslot = aux->ids[i];
        if (!opb_valid_slot(b, eslot)) continue;
        ShUnit *e = &b->units[eslot];
        if (!e->alive || e->hidden || e->deploy_seq != aux->id_ints[i]) continue;
        alive_links++;
        if (fire) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
            o.is_skill = true;
            o.ignore_select = true;
            sh_kit_deal_damage(b, u->slot, eslot, &o);
        }
    }
    if (alive_links == 0) sh_skill_rt_end(sk, b, u, SH_SK_END_DURATION);
}

static void necras_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux) {
        for (int32_t i = 0; i < aux->id_count; i++) {
            if (opb_valid_slot(b, aux->ids[i])) sh_kit_remove_buff_tag(b, aux->ids[i], "sleep");
        }
        aux->id_count = 0;
    }
    opb_restore_profile(b, u);
}

static void necras_s3_strike_once(ShBattle *b, ShUnit *u, OpbUnitAux *aux) {
    double sc = sh_kit_bb(u, "attack@atk_scale", 3.5);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
    o.is_skill = true;
    sh_kit_deal_in_range(b, u->slot, NULL, 0, &o, true, false, 64, NULL);
    /* Consume earliest normal skeleton to upgrade dragon */
    int32_t prey = -1;
    int32_t best_seq = 0x7fffffff;
    for (int32_t i = 0; i < aux->tok_count; i++) {
        int32_t sslot = aux->tok_slots[i];
        if (sslot == aux->ai[1] || !opb_valid_slot(b, sslot) || !sh_kit_unit_up(&b->units[sslot])) continue;
        if (b->units[sslot].deploy_seq < best_seq) { best_seq = b->units[sslot].deploy_seq; prey = sslot; }
    }
    if (prey >= 0) {
        bool twice = sh_kit_has_buff(b, prey, "necras:upgrade");
        sh_token_retreat(&sh_kit_runtime_for_battle(b)->tokens, b, prey, true);
        necras_upgrade_dragon(b, u, aux);
        if (twice) necras_upgrade_dragon(b, u, aux);
    }
}

static void necras_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opb_save_profile(b, u);
    opb_apply_range(b, u, OPB_GRID_3_3, 12);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) p->no_attack = true;
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (!aux) return;
    aux->ai[3] = (int32_t)floor(sh_kit_bb(u, "attack@necras_s_3[attack_cnt].max_stack_cnt", 2.0));
    aux->af[2] = 0.0;
    necras_s3_strike_once(b, u, aux);
    aux->ai[3]--;
    if (aux->ai[3] <= 0) sh_skill_rt_end(sk, b, u, SH_SK_END_DURATION);
    else aux->af[2] = sh_unit_stats_fast(b, u)->interval;
}

static void necras_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || aux->ai[3] <= 0) return;
    aux->af[2] -= dt;
    if (aux->af[2] <= 1e-9 && opb_can_act(b, u)) {
        necras_s3_strike_once(b, u, aux);
        aux->ai[3]--;
        if (aux->ai[3] <= 0) sh_skill_rt_end(sk, b, u, SH_SK_END_DURATION);
        else aux->af[2] = sh_unit_stats_fast(b, u)->interval;
    }
}

static void necras_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    opb_restore_range(b, u);
    opb_restore_profile(b, u);
}

static void necras_on_death(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || !opb_valid_slot(b, hc->unit_slot)) return;
    if (hc->unit_slot == slot) { aux->nq_count = 0; return; }
    ShUnit *e = &b->units[hc->unit_slot];
    if (e->side != SH_SIDE_ENEMY || !sh_kit_unit_up(u)) return;

    /* T1 enemy killed in range -> queue summon */
    bool mine = opb_unit_in_range(b, u, e);
    if (mine) {
        necras_queue_push(aux, 1, true, sh_js_round_i32_fast(e->y), sh_js_round_i32_fast(e->x));
        ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
        double kat = opb_hidden_bb(rt, u, "atk", 0.0);
        double kdur = opb_hidden_bb(rt, u, "atk_duration", 10.0);
        if (kat > 0.0) {
            ShKitBuffSpec kb = {0};
            kb.atk_pct = kat;
            sh_kit_add_timed_buff(b, slot, slot, "necras:killAtk", kdur, &kb);
        }
    }
    /* S2 linked enemy killed -> additional summons */
    if (aux->ai[0] == 2 && sh_kit_skill_active(sh_kit_runtime_for_battle(b), slot)) {
        for (int32_t i = 0; i < aux->id_count; i++) {
            if (aux->ids[i] == e->slot) {
                necras_queue_push(aux, (int32_t)floor(sh_kit_bb(u, "additional_token_cnt", 2.0)), false, 0, 0);
                break;
            }
        }
    }
}

static void necras_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opb_valid_slot(b, slot) || !opb_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *t = &b->units[hc->target_slot];
    if (t->side != SH_SIDE_ENEMY) return;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    bool is_mine = (hc->source_slot == slot);
    bool is_skel = false;
    if (!is_mine && aux) {
        for (int32_t i = 0; i < aux->tok_count; i++) {
            if (aux->tok_slots[i] == hc->source_slot) { is_skel = true; break; }
        }
    }
    if (!is_mine && !is_skel) return;
    /* SOC-X vs enemy blocked by her skeleton */
    if (is_mine && aux && t->blocked_by >= 0) {
        double ts = sh_kit_trait_bb(u, "atk_scale", 1.0);
        if (ts != 1.0) {
            for (int32_t i = 0; i < aux->tok_count; i++) {
                if (aux->tok_slots[i] == t->blocked_by) { hc->amount *= ts; break; }
            }
        }
    }
    /* T2 Dim Afterglow: < hp_ratio => *damage_scale */
    double hpr = sh_kit_talent_bb(u, 1, "hp_ratio", 0.60);
    double mul = sh_kit_talent_bb(u, 1, "damage_scale", 1.45);
    if (hpr > 0.0 && mul != 1.0 && opb_hp_ratio(b, t) < hpr) hc->mul *= mul;
}

static void necras_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || !sh_kit_unit_up(u)) return;
    double dt = hc && hc->dt > 0.0 ? hc->dt : b->dt;
    aux->af[0] += dt;
    if (aux->nq_count > 0 && aux->af[0] >= 0.1 - 1e-9) {
        aux->af[0] = 0.0;
        necras_step_queue(b, u, aux);
    }
}

static bool kit_char_450_necras(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opb_sel_skill(ctx, "skchr_necras_1", "skchr_necras_2", "skchr_necras_3", 3);
    OpbUnitAux *aux = opb_aux_init(b, u);
    if (aux) { aux->ai[0] = sel; aux->ai[1] = -1; }
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) { p->dmg_type = SH_DMG_ARTS; p->can_hit_fly = true; }

    opb_hook(ctx, SH_HOOK_DEATH, necras_on_death, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_HIT, necras_on_hit, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_TICK, necras_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 15.0), opb_init_sp(u, 5.0), false, necras_s1_start, NULL, NULL);
    } else if (sel == 2) {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 30.0), opb_init_sp(u, 15.0), opb_dur(u, 12.0), NULL,
            necras_s2_start, necras_s2_end, necras_s2_tick, NULL);
    } else {
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SKILL_RANGE, SH_SP_TIME,
            opb_sp_cost(u, 45.0), opb_init_sp(u, 25.0), 60.0, NULL,
            necras_s3_start, necras_s3_end, necras_s3_tick, NULL);
        opb_set_trigger_grid(sk, OPB_GRID_3_3, 12);
    }
    return true;
}

/* =========================================================================
 * Operator 25: char_2014_nian (年 — Protector Defender)
 * ========================================================================= */

static void nian_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opb_save_profile(b, u);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) p->dmg_type = SH_DMG_ARTS;
}

static void nian_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    opb_restore_profile(b, u);
}

static void nian_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opb_save_profile(b, u);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) p->no_attack = true;
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (aux) aux->ab[0] = true;
}

static void nian_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux) aux->ab[0] = false;
    opb_restore_profile(b, u);
}

static void nian_iron_guard(ShBattle *b, ShUnit *u) {
    double adef = sh_kit_bb(u, "nian_s_3[ally].def", 0.80);
    double ablk = sh_kit_bb(u, "nian_s_3[ally].block_cnt", 1.0);
    double res = fmax(0.0, fmin(0.95, -sh_kit_bb(u, "one_minus_status_resistance", -0.5)));
    int32_t allies[32];
    int32_t an = sh_kit_allies_in_range(b, u->slot, OPB_GRID_X2, 21, true, true, allies, 32);
    ShKitBuffSpec gb = {0};
    gb.def_pct = adef;
    gb.block_cnt = ablk;
    gb.value = adef;
    uint32_t ghash = sh_key_hash("skill:nian:ironGuard");
    for (int32_t i = 0; i < an; i++) {
        ShUnit *a = &b->units[allies[i]];
        int32_t bi = sh_unit_find_buff(b, a, ghash);
        bool keep_stronger = false;
        if (bi >= 0 && b->buff_pool) {
            const ShBuff *cur = &b->buff_pool[a->buff_ids[bi]];
            if (cur->source_uid != u->id && cur->value > adef && cur->time_left > 0.05) {
                keep_stronger = true;
            }
        }
        if (!keep_stronger) {
            sh_kit_add_timed_buff(b, allies[i], u->slot, "skill:nian:ironGuard", 0.25, &gb);
        }
        if (res > 0.0) sh_kit_apply_status(b, allies[i], u->slot, SH_STATUS_RESIST, 0.25, res);
    }
}

static void nian_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (aux) aux->af[0] = 0.0;
    nian_iron_guard(b, u);
}

static void nian_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (!aux) return;
    aux->af[0] += dt;
    if (aux->af[0] + 1e-9 < 0.2) return;
    aux->af[0] -= 0.2;
    nian_iron_guard(b, u);
}

static void nian_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    uint32_t ghash = sh_key_hash("skill:nian:ironGuard");
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t aslot = b->ally_slots[i];
        if (!opb_valid_slot(b, aslot)) continue;
        ShUnit *a = &b->units[aslot];
        int32_t bi = sh_unit_find_buff(b, a, ghash);
        if (bi >= 0 && b->buff_pool && b->buff_pool[a->buff_ids[bi]].source_uid == u->id) {
            sh_kit_remove_buff_tag(b, aslot, "skill:nian:ironGuard");
        }
    }
}

static void nian_apply_shield_breaks(ShBattle *b, ShUnit *u, int32_t broken) {
    if (broken <= 0 || !u->alive) return;
    int32_t slot = u->slot;
    double atk = sh_kit_talent_bb(u, 1, "atk", 0.0);
    double def = sh_kit_talent_bb(u, 1, "def", 0.0);
    double sp = sh_kit_talent_bb(u, 1, "sp", 0.0);
    int32_t cap = (int32_t)floor(sh_kit_talent_bb(u, 1, "max_stack_cnt", 3.0));
    if (cap < 1) cap = 1;
    for (int32_t i = 0; i < broken; i++) {
        if (atk > 0.0 || def > 0.0) {
            ShKitBuffSpec bb = {0};
            bb.atk_pct = atk;
            bb.def_pct = def;
            bb.stacks = 1;
            bb.max_stacks = cap;
            bb.refresh = SH_REFRESH_STACK;
            sh_kit_add_buff(b, slot, slot, "talent:nian:shieldBreak", &bb);
        }
        if (sp > 0.0) sh_kit_grant_sp(sh_kit_runtime_for_battle(b), slot, sp, SH_SP_REASON_GRANT);
    }
}

static void nian_s2_counter(ShBattle *b, ShUnit *u, int32_t src_slot) {
    if (!u->alive || !opb_valid_slot(b, src_slot)) return;
    ShUnit *src = &b->units[src_slot];
    if (src->side != SH_SIDE_ENEMY || !src->alive) return;
    double sc = sh_kit_bb(u, "atk_scale", 0.90);
    double sil = sh_kit_bb(u, "silence", 5.0);
    if (sc > 0.0) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
        o.is_skill = true;
        o.bypass_dodge = true;
        o.ignore_select = true;
        sh_kit_deal_damage(b, u->slot, src->slot, &o);
    }
    if (sil > 0.0 && src->alive) sh_kit_apply_status(b, src->slot, u->slot, SH_STATUS_SILENCE, sil, 0.0);
}

static void nian_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    int32_t times = (int32_t)floor(sh_kit_talent_bb(u, 1, "times", 3.0));
    if (times > 0) {
        sh_kit_add_barrier(b, slot, slot, "talent:nian:shield", times, INFINITY, 0u);
        OpbUnitAux *aux = opb_aux_get(b, u, true);
        if (aux) aux->ai[1] = times;
    }
}

static void nian_on_block(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->target_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || !u->alive) return;
    int32_t left = opb_buff_shield_hits(b, u, "talent:nian:shield");
    int32_t broken = aux->ai[1] - left;
    if (broken > 0) {
        aux->ai[1] = left;
        nian_apply_shield_breaks(b, u, broken);
    }
}

static void nian_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->target_slot != slot || hc->cancel || hc->prevented || !opb_valid_slot(b, slot)) return;
    if (hc->dmg_type == SH_DMG_HEAL || hc->dmg_type == SH_DMG_ELEMENTAL) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || !u->alive) return;
    if (sh_unit_stats_fast(b, u)->flags & SH_FLAG_INVULNERABLE) return;
    int32_t left = opb_buff_shield_hits(b, u, "talent:nian:shield");
    if (left < aux->ai[1]) {
        int32_t diff = aux->ai[1] - left;
        aux->ai[1] = left;
        nian_apply_shield_breaks(b, u, diff);
    }
    if (left > 0) {
        /* This hit will be absorbed by talent:nian:shield inside sh_deal_damage (SH_HOOK_DAMAGED won't fire). */
        aux->ai[1] = left - 1;
        nian_apply_shield_breaks(b, u, 1);
        if (aux->ab[0]) nian_s2_counter(b, u, hc->source_slot);
    }
}

static void nian_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->target_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || !aux->ab[0] || !u->alive) return;
    nian_s2_counter(b, u, hc->source_slot);
}

static void nian_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux && u->alive && aux->ai[1] > 0) {
        int32_t left = opb_buff_shield_hits(b, u, "talent:nian:shield");
        if (left < aux->ai[1]) {
            int32_t diff = aux->ai[1] - left;
            aux->ai[1] = left;
            nian_apply_shield_breaks(b, u, diff);
        }
    }
    /* PRO-X DEF while blocking */
    double bdef = sh_kit_trait_bb(u, "def", 0.0);
    if (bdef > 0.0) {
        ShKitBuffSpec db = {0};
        db.def_pct = bdef;
        sh_kit_hold_buff(b, slot, slot, "trait:nian:block", sh_kit_unit_up(u) && u->blocking_count > 0, &db);
    }
    /* PRO-Y stage 2+: per defender on field */
    double per_hp = sh_kit_trait_bb(u, "max_hp", 0.0);
    double heal_add = sh_kit_trait_bb(u, "heal_scale_addition", 0.0);
    int32_t cap = (int32_t)floor(sh_kit_trait_bb(u, "max_stack_cnt", 0.0));
    if ((per_hp > 0.0 || heal_add > 0.0) && cap > 0) {
        double heal_base = sh_kit_trait_bb(u, "heal_scale", 1.0);
        double heal_max = sh_kit_trait_bb(u, "heal_scale_max_value", INFINITY);
        int32_t cnt = 0;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t aslot = b->ally_slots[i];
            if (!opb_valid_slot(b, aslot)) continue;
            ShUnit *a = &b->units[aslot];
            if (a->kind == SH_KIND_OP && sh_kit_unit_up(a) && a->ground && sh_unit_stats_fast(b, a)->block_cnt >= 3) cnt++;
        }
        if (cnt > cap) cnt = cap;
        ShKitBuffSpec fb = {0};
        fb.hp_pct = per_hp * (double)cnt;
        double hm = heal_base + heal_add * (double)cnt;
        if (hm > heal_max) hm = heal_max;
        fb.healing_taken_mul = hm;
        sh_kit_hold_buff(b, slot, slot, "trait:nian:fortify", cnt > 0 && sh_kit_unit_up(u), &fb);
    }
}

static bool kit_char_2014_nian(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opb_sel_skill(ctx, "skchr_nian_1", "skchr_nian_2", "skchr_nian_3", 3);
    OpbUnitAux *aux = opb_aux_init(b, u);
    if (aux) aux->ai[0] = sel;

    /* T1 Armor: team defenders max HP +20%/25% */
    double hp = sh_kit_talent_bb(u, 0, "max_hp", 0.20);
    if (hp > 0.0) {
        ShKitBuffSpec hb = {0};
        hb.hp_pct = hp;
        hb.persist = true;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t aslot = b->ally_slots[i];
            if (!opb_valid_slot(b, aslot)) continue;
            ShUnit *a = &b->units[aslot];
            if (a->kind == SH_KIND_OP && a->player_idx == u->player_idx &&
                (aslot == u->slot || (a->ground && sh_unit_stats_fast(b, a)->block_cnt >= 3))) {
                sh_kit_add_buff(b, aslot, u->slot, "talent:nian:armor", &hb);
            }
        }
    }

    /* T2 3 hit-blocking shields if already deployed */
    int32_t times = (int32_t)floor(sh_kit_talent_bb(u, 1, "times", 3.0));
    if (times > 0 && sh_kit_unit_up(u)) {
        sh_kit_add_barrier(b, u->slot, u->slot, "talent:nian:shield", times, INFINITY, 0u);
        if (aux) aux->ai[1] = times;
    }

    opb_hook(ctx, SH_HOOK_DEPLOY, nian_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_BLOCK, nian_on_block, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_HIT, nian_on_hit, (void *)(intptr_t)u->slot, 900, false);
    opb_hook(ctx, SH_HOOK_DAMAGED, nian_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_TICK, nian_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.65);
        sb.def_pct = sh_kit_bb(u, "def", 0.85);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 25.0), opb_init_sp(u, 10.0), opb_dur(u, 30.0), &sb,
            nian_s1_start, nian_s1_end, NULL, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.def_pct = sh_kit_bb(u, "def", 1.30);
        sb.block_cnt = sh_kit_bb(u, "block_cnt", 1.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 50.0), opb_init_sp(u, 35.0), opb_dur(u, 35.0), &sb,
            nian_s2_start, nian_s2_end, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "nian_s_3[self].atk", 1.20);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 85.0), opb_init_sp(u, 70.0), opb_dur(u, 45.0), &sb,
            nian_s3_start, nian_s3_end, nian_s3_tick, NULL);
    }
    return true;
}

/* =========================================================================
 * Operator 26: char_4182_oblvns (丰川祥子 — Lord Guard + Fever)
 * ========================================================================= */

static OpbFeverState *oblvns_fever_get(const ShBattle *b, bool create) {
    if (!b) return NULL;
    int32_t free_idx = -1;
    for (int32_t i = 0; i < OPB_FEVER_CAP; i++) {
        if (g_opb_fever[i].active) {
            if (g_opb_fever[i].battle == b) {
                if (b->time + 1e-9 < g_opb_fever[i].last_time) {
                    memset(&g_opb_fever[i], 0, sizeof(OpbFeverState));
                    g_opb_fever[i].active = true;
                    g_opb_fever[i].battle = b;
                    g_opb_fever[i].until = -INFINITY;
                }
                g_opb_fever[i].last_time = b->time;
                return &g_opb_fever[i];
            }
        } else if (free_idx < 0) free_idx = i;
    }
    if (!create) return NULL;
    if (free_idx < 0) {
        opb_gc_pools(b);
        for (int32_t i = 0; i < OPB_FEVER_CAP; i++) {
            if (!g_opb_fever[i].active) { free_idx = i; break; }
        }
    }
    if (free_idx < 0) return NULL;
    OpbFeverState *f = &g_opb_fever[free_idx];
    memset(f, 0, sizeof(*f));
    f->active = true;
    f->battle = b;
    f->last_time = b->time;
    f->until = -INFINITY;
    return f;
}

static bool oblvns_fever_on(const ShBattle *b) {
    OpbFeverState *f = oblvns_fever_get(b, false);
    return f != NULL && f->until > b->time + 1e-9;
}

static void oblvns_spawn_note(ShBattle *b, ShUnit *u, int32_t target_slot, double angle,
                              double speed, ShDmgType dtype, double scale, bool free_note) {
    OpbProj *p = opb_proj_alloc(b, OPB_PROJ_OBLVNS_NOTE, u->slot);
    p->x = u->x;
    p->y = u->y;
    p->target_slot = target_slot;
    p->target_id = opb_valid_slot(b, target_slot) ? b->units[target_slot].id : -1;
    p->vx = sh_cos(angle);
    p->vy = sh_sin(angle);
    p->speed = speed;
    p->life = 6.0;
    p->atk = sh_unit_stats_fast(b, u)->atk;
    p->scale1 = scale;
    p->iparam1 = (int32_t)dtype;
    p->flag1 = free_note;
}

static void oblvns_s1_volley(ShBattle *b, ShUnit *u) {
    static const char *const k_sc[8] = {
        "atk_scale", "atk_scale_2", "atk_scale_3", "atk_scale_4",
        "atk_scale_5", "atk_scale_6", "atk_scale_7", "atk_scale_8"
    };
    int32_t tg[1];
    int32_t tslot = sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, tg) > 0 ? tg[0] : -1;
    int32_t dr = 0, dc = 1;
    sh_dir_vec((ShDir)u->dir, &dr, &dc);
    double base_ang = sh_atan2((double)dr, (double)dc);
    for (int32_t i = 0; i < 8; i++) {
        double sc = sh_kit_bb(u, k_sc[i], 0.65);
        double ang = base_ang + ((double)i - 3.5) * 3.75 * OPB_DEG;
        oblvns_spawn_note(b, u, tslot, ang, 2.2, SH_DMG_ARTS, sc, tslot < 0);
    }
}

static void oblvns_try_start_fever(ShBattle *b, ShUnit *u, ShSkillRuntime *sk) {
    OpbFeverState *f = oblvns_fever_get(b, true);
    if (!f) return;
    if (oblvns_fever_on(b)) {
        if (sk && sk->kind == SH_SK_DURATION && sk->active) {
            sk->time_left = fmax(0.01, f->until - b->time);
            f->undying = true;
        }
        return;
    }
    if (f->gauge < 450.0 - 1e-9) return;
    f->gauge = 0.0;
    f->until = b->time + 20.0;
    f->saved_count = 0;
    if (sk && sk->kind == SH_SK_DURATION && sk->active) {
        sk->time_left = 20.0;
        f->undying = true;
    }
}

static void oblvns_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    oblvns_try_start_fever(b, u, sk);
    oblvns_s1_volley(b, u);
}

static void oblvns_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    oblvns_try_start_fever(b, u, sk);
}

static void oblvns_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    opb_save_profile(b, u);
    opb_apply_range(b, u, OPB_GRID_3_17, 15);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) {
        p->multi_hit = 2;
        p->dmg_mul = sh_kit_bb(u, "attack@atk_scale", 1.25);
    }
    oblvns_try_start_fever(b, u, sk);
}

static void oblvns_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    opb_restore_range(b, u);
    opb_restore_profile(b, u);
}

static void oblvns_on_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!aux) return;
    bool sk_on = sh_kit_skill_active(rt, slot);

    if (sk_on && aux->ai[0] == 2 && opb_valid_slot(b, hc->target_slot)) {
        /* S2 piano pierce past target */
        ShUnit *tg = &b->units[hc->target_slot];
        double len = 3.0 * sh_kit_bb(u, "attack@passby_delay", 0.5);
        double dx = tg->x - u->x, dy = tg->y - u->y;
        double d = sh_hypot_fast(dx, dy);
        if (d < 1e-6) { dx = 1.0; dy = 0.0; } else { dx /= d; dy /= d; }
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 1.0);
        o.is_attack = true;
        o.is_skill = true;
        sh_kit_deal_splash(b, slot, tg->x + dx * len * 0.5, tg->y + dy * len * 0.5, 0.8, &o, true, false, 32, NULL);
        if (oblvns_fever_on(b) && tg->alive) sh_kit_deal_damage(b, slot, tg->slot, &o);
    } else if (sk_on && aux->ai[0] == 3) {
        /* S3: 2 organ arts notes at highest-DEF enemy */
        int32_t tg[1];
        if (sh_kit_pick_n_targets(b, slot, NULL, 0, SH_SORT_HIGHEST_DEF, 1, true, false, tg) > 0) {
            double sc = sh_kit_bb(u, "attack@atk_scale", 1.25);
            oblvns_spawn_note(b, u, tg[0], 0.0, 1.3, SH_DMG_ARTS, sc, false);
            oblvns_spawn_note(b, u, tg[0], 0.0, 1.3, SH_DMG_ARTS, sc, false);
        }
    }
}

static void oblvns_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opb_valid_slot(b, slot) || !opb_valid_slot(b, hc->target_slot)) return;
    if (b->units[hc->target_slot].side != SH_SIDE_ENEMY) return;
    /* T2 Fever gain on every hit */
    if (!oblvns_fever_on(b)) {
        OpbFeverState *f = oblvns_fever_get(b, true);
        double gain = sh_kit_talent_bb(&b->units[slot], 1, "cnt", 15.0);
        if (f && gain > 0.0) f->gauge = fmin(450.0, f->gauge + gain);
    }
}

static void oblvns_on_fatal(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || hc->prevented) return;
    OpbFeverState *f = oblvns_fever_get(b, false);
    if (!f || !f->undying || !oblvns_fever_on(b)) return;
    for (int32_t i = 0; i < f->saved_count; i++) if (f->saved_ids[i] == slot) return;
    hc->prevented = true;
    if (f->saved_count < 16) f->saved_ids[f->saved_count++] = slot;
}

static void oblvns_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    double dt = hc && hc->dt > 0.0 ? hc->dt : b->dt;

    /* Fever end cleanup */
    OpbFeverState *f = oblvns_fever_get(b, false);
    if (f && f->undying && b->time >= f->until - 1e-9) {
        f->undying = false;
        for (int32_t i = 0; i < f->saved_count; i++) {
            int32_t s = f->saved_ids[i];
            if (opb_valid_slot(b, s) && sh_kit_unit_up(&b->units[s])) {
                sh_kit_retreat_self(sh_kit_runtime_for_battle(b), b, s, 1.0);
            }
        }
        f->saved_count = 0;
    }

    /* Step flying notes & count active notes for T1 DEF/RES ignore */
    int32_t active_notes = 0;
    for (int32_t i = 0; i < OPB_PROJ_CAP; i++) {
        OpbProj *p = &g_opb_proj[i];
        if (!p->active || p->kind != OPB_PROJ_OBLVNS_NOTE || p->battle != b || p->owner_slot != slot) continue;
        p->life -= dt;
        if (p->life <= 0.0) { p->active = false; continue; }
        if (p->flag1) {
            int32_t foes[4];
            if (sh_kit_enemies_in_radius(b, slot, p->x, p->y, 1.0, true, false, false, foes, 4) > 0) {
                p->target_slot = foes[0];
                p->target_id = b->units[foes[0]].id;
                p->flag1 = false;
            }
        }
        if (opb_valid_slot(b, p->target_slot) && b->units[p->target_slot].alive && b->units[p->target_slot].id == p->target_id) {
            double dx = b->units[p->target_slot].x - p->x, dy = b->units[p->target_slot].y - p->y;
            double d = sh_hypot_fast(dx, dy);
            double step = p->speed * dt;
            if (d <= step + 0.15) {
                ShKitDmgOpts o;
                sh_kit_dmg_opts_default(&o, (ShDmgType)p->iparam1, 0.0);
                o.flat_amount = p->atk * p->scale1;
                o.is_skill = true;
                sh_kit_deal_damage(b, slot, p->target_slot, &o);
                p->active = false;
                continue;
            }
            p->x += (dx / d) * step;
            p->y += (dy / d) * step;
        } else {
            p->x += p->vx * p->speed * dt;
            p->y += p->vy * p->speed * dt;
        }
        active_notes++;
    }

    if (sh_kit_unit_up(u)) {
        int32_t cap = (int32_t)floor(sh_kit_talent_bb(u, 0, "max_cnt", 10.0));
        if (active_notes > cap) active_notes = cap;
        double dp = sh_kit_talent_bb(u, 0, "def_penetrate_ratio", 0.04);
        double rp = sh_kit_talent_bb(u, 0, "magic_resist_penetrate_ratio", 0.04);
        ShKitBuffSpec nb = {0};
        nb.def_ignore_pct = (double)active_notes * dp;
        nb.res_ignore_pct = (double)active_notes * rp;
        sh_kit_hold_buff(b, slot, slot, "oblvns:notes", active_notes > 0 && (dp > 0.0 || rp > 0.0), &nb);

        /* S1 in Fever: volley every attack interval free */
        if (aux->ai[0] == 1 && oblvns_fever_on(b) && opb_can_act(b, u) &&
            !(sh_unit_stats_fast(b, u)->flags & SH_FLAG_SILENCE) && b->time >= aux->af[0] - 1e-9) {
            aux->af[0] = b->time + fmax(0.1, sh_unit_stats_fast(b, u)->interval);
            oblvns_s1_volley(b, u);
        }
    }
}

static bool kit_char_4182_oblvns(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opb_sel_skill(ctx, "skchr_oblvns_1", "skchr_oblvns_2", "skchr_oblvns_3", 3);
    OpbUnitAux *aux = opb_aux_init(b, u);
    if (aux) aux->ai[0] = sel;

    /* T2 ASPD aura on operators in range */
    double aspd = sh_kit_talent_bb(u, 1, "attack_speed", 12.0);
    if (aspd > 0.0) {
        ShKitAuraCfg ac = {0};
        ac.key = "oblvns:aspd";
        ac.target_side = SH_SIDE_ALLY;
        ac.area = SH_AURA_AREA_RANGE;
        ac.include_self = true;
        ac.ops_only = true;
        ac.interval = 0.25;
        ac.buff_duration = 0.50;
        ac.spec.aspd = aspd;
        sh_kit_register_aura(ctx->rt, u->slot, &ac);
    }

    opb_hook(ctx, SH_HOOK_ATTACK, oblvns_on_attack, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_HIT, oblvns_on_hit, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_FATAL, oblvns_on_fatal, (void *)(intptr_t)u->slot, -300, false);
    opb_hook(ctx, SH_HOOK_TICK, oblvns_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        opb_setup_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            opb_sp_cost(u, 6.0), opb_init_sp(u, 0.0), opb_max_charges(u, 2),
            false, oblvns_s1_start, NULL, NULL, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "attack@atk", 0.70);
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 15.0), opb_init_sp(u, 0.0), 0.0, &sb, oblvns_s2_start, NULL, NULL, NULL);
    } else {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            opb_sp_cost(u, 35.0), opb_init_sp(u, 20.0), opb_dur(u, 25.0), NULL,
            oblvns_s3_start, oblvns_s3_end, NULL, NULL);
    }
    return true;
}

/* =========================================================================
 * Operator 27: char_1048_orchd2 (焰狐龙梓兰 — Heavyshooter Sniper)
 * ========================================================================= */

static bool orchd2_arm_power(ShUnit *u, OpbUnitAux *aux) {
    if (!aux || aux->ab[0]) return false;
    aux->ab[0] = true;
    aux->ai[1] = (int32_t)floor(sh_kit_talent_bb(u, 0, "power_attack_count", 10.0));
    aux->af[0] = sh_kit_talent_bb(u, 0, "power_attack_scale", 1.35);
    return true;
}

static double orchd2_use_power(OpbUnitAux *aux) {
    if (!aux || !aux->ab[0] || aux->ai[1] <= 0) return 1.0;
    aux->ai[1]--;
    return aux->af[0];
}

static void orchd2_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (!aux) return;
    opb_save_profile(b, u);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) p->no_attack = true;
    bool first = orchd2_arm_power(u, aux);
    bool two = sk->charges >= 1;
    if (two) sk->charges--;
    double begin = first ? 1.0 : 0.1;
    aux->af[1] = b->time; /* start */
    aux->af[2] = begin;
    aux->ab[1] = two;
    aux->ai[2] = 0; /* volley idx */
    aux->af[3] = orchd2_use_power(aux);
    sk->time_left = begin + (two ? 2.667 : 1.5);
}

static void orchd2_s1_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)dt; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || !opb_can_act(b, u)) return;
    static const double k_vol[2] = { 0.667, 1.833 };
    static const int32_t k_arr[2] = { 4, 5 };
    int32_t nvol = aux->ab[1] ? 2 : 1;
    if (aux->ai[2] >= nvol || (b->time - aux->af[1] + 1e-9) < aux->af[2] + k_vol[aux->ai[2]]) return;
    int32_t k = aux->ai[2]++;
    int32_t tg[1];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, tg) <= 0) {
        sh_skill_rt_end(sk, b, u, SH_SK_END_MANUAL);
        sh_skill_rt_add_charge(sk, b, u, 1);
        return;
    }
    double sc = sh_kit_bb(u, k == 0 ? "atk_scale_1" : "atk_scale_2", k == 0 ? 0.85 : 1.0) * aux->af[3];
    double sp = k == 1 ? sh_kit_bb(u, "stun_prob", 0.30) : 0.0;
    double stun = sh_kit_bb(u, "stun", 1.0);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
    o.is_attack = true;
    o.is_skill = true;
    for (int32_t i = 0; i < k_arr[k]; i++) {
        if (!b->units[tg[0]].alive) break;
        sh_kit_deal_damage(b, u->slot, tg[0], &o);
        if (b->units[tg[0]].alive && sp > 0.0 && stun > 0.0 && sh_rng_chance(&b->rng, sp)) {
            sh_kit_apply_status(b, tg[0], u->slot, SH_STATUS_STUN, stun, 0.0);
        }
    }
}

static void orchd2_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    opb_restore_profile(b, u);
}

static void orchd2_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (!aux) return;
    opb_save_profile(b, u);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) p->no_attack = true;
    opb_release_blocked(b, u);
    bool first = orchd2_arm_power(u, aux);
    double begin = first ? 1.5 : 0.667;
    aux->af[1] = b->time;
    aux->af[2] = begin;
    aux->ai[2] = 0; /* round/shot step 0..12 */
    aux->af[3] = 1.0;
    sk->time_left = begin + 3.0 * 0.833 + 1.0;
}

static void orchd2_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)dt; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    static const int32_t k_rounds[3] = { 3, 4, 5 };
    double elapsed = b->time - aux->af[1] + 1e-9;
    int32_t idx = 0;
    for (int32_t r = 0; r < 3; r++) {
        for (int32_t j = 0; j < k_rounds[r]; j++, idx++) {
            if (idx < aux->ai[2]) continue;
            double at = aux->af[2] + (double)r * 0.833 + 0.167 + (double)j * 0.1;
            if (elapsed < at) return;
            if (j == 0) aux->af[3] = sh_kit_bb(u, "attack@atk_scale_loop", 0.90) * orchd2_use_power(aux);
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, aux->af[3]);
            o.is_attack = true;
            o.is_skill = true;
            sh_kit_deal_in_range(b, u->slot, OPB_GRID_4_4, 9, &o, true, false, 64, NULL);
            aux->ai[2]++;
        }
    }
    /* Landing strike (idx == 12) */
    if (aux->ai[2] == 12 && elapsed >= aux->af[2] + 3.0 * 0.833 + 0.233) {
        aux->ai[2]++;
        double sc = sh_kit_bb(u, "attack@atk_scale_end", 2.5) * orchd2_use_power(aux);
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
        o.is_attack = true;
        o.is_skill = true;
        sh_kit_deal_in_range(b, u->slot, OPB_GRID_1_3, 4, &o, true, false, 64, NULL);
    }
}

static void orchd2_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    opb_restore_profile(b, u);
}

static void orchd2_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (!aux) return;
    opb_save_profile(b, u);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) p->no_attack = true;
    bool first = orchd2_arm_power(u, aux);
    double begin = first ? 2.167 : 1.5;
    double wait = sh_kit_bb(u, "wait_duration", 1.5);
    aux->af[1] = b->time + begin + wait + 0.1;
    aux->ab[2] = false; /* fired */
    sk->time_left = begin + wait + 1.233;
}

static void orchd2_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)dt; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || aux->ab[2] || b->time + 1e-9 < aux->af[1]) return;
    aux->ab[2] = true;
    int32_t dr = 0, dc = 1;
    sh_dir_vec((ShDir)u->dir, &dr, &dc);
    double pwr = orchd2_use_power(aux);
    OpbProj *da = opb_proj_alloc(b, OPB_PROJ_ORCHD_DRAGON, u->slot);
    da->x = u->x;
    da->y = u->y;
    da->vx = (double)dc;
    da->vy = (double)dr;
    da->speed = 10.0;
    da->radius = 0.5;
    da->life = 30.0;
    da->atk = sh_unit_stats_fast(b, u)->atk;
    da->scale1 = sh_kit_bb(u, "atk_scale", 1.6) * pwr;
    da->scale2 = sh_kit_bb(u, "atk_scale_magic", 0.6) * pwr;
    da->iparam1 = (int32_t)floor(sh_kit_bb(u, "force", 2.0));
    da->param1 = sh_kit_bb(u, "knockback_duration", 1.0);
}

static void orchd2_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    opb_restore_profile(b, u);
}

static void orchd2_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (!aux) return;
    aux->ab[0] = false; /* power reset */
    if (aux->ab[3]) {
        /* 2nd+ deployment: Wirebug ATK buff */
        double atk = sh_kit_talent_bb(u, 1, "atk", 0.16);
        double dur = sh_kit_talent_bb(u, 1, "atk_duration", 30.0);
        if (atk > 0.0) {
            ShKitBuffSpec wb = {0};
            wb.atk_pct = atk;
            sh_kit_add_timed_buff(b, slot, slot, "orchd2:wirebug", dur, &wb);
        }
    }
    aux->ab[3] = true;
    /* S2 auto-cast free on deploy */
    if (aux->ai[0] == 2) {
        ShSkillRuntime *sk = sh_kit_skill_rt(sh_kit_runtime_for_battle(b), slot);
        if (sk && !sk->active) {
            sk->sp = sk->sp_cost;
            sh_skill_rt_cast(sk, b, u);
        }
    }
}

static void orchd2_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!sh_kit_skill_active(sh_kit_runtime_for_battle(b), slot)) {
        /* Normal 3-hit attack scales by T1 power & hidden damage_scale (0.333) */
        double ds = sh_kit_talent_bb(u, 2, "attack@damage_scale", 0.333);
        hc->mul *= ds;
    }
}

static void orchd2_on_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opb_valid_slot(b, slot)) return;
    OpbUnitAux *aux = opb_aux_get(b, &b->units[slot], false);
    if (aux && !sh_kit_skill_active(sh_kit_runtime_for_battle(b), slot)) {
        double pwr = orchd2_use_power(aux);
        ShAttackProfile *p = opb_profile_mut(b, &b->units[slot]);
        if (p) p->dmg_mul = pwr;
    }
}

static void orchd2_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !opb_valid_slot(b, slot)) return;
    double dt = hc && hc->dt > 0.0 ? hc->dt : b->dt;
    const ShRect *R = &b->cfg.rect;

    /* Step Dragon Arrows */
    for (int32_t i = 0; i < OPB_PROJ_CAP; i++) {
        OpbProj *da = &g_opb_proj[i];
        if (!da->active || da->kind != OPB_PROJ_ORCHD_DRAGON || da->battle != b || da->owner_slot != slot) continue;
        da->age += dt;
        da->x += da->vx * da->speed * dt;
        da->y += da->vy * da->speed * dt;
        if (da->age >= da->life || da->x < (double)R->c0 - 1.0 || da->y < (double)R->r0 - 1.0 ||
            da->x > (double)R->c1 + 1.0 || da->y > (double)R->r1 + 1.0) {
            da->active = false;
            continue;
        }
        int32_t foes[32];
        int32_t fn = sh_kit_enemies_in_radius(b, slot, da->x, da->y, da->radius, true, false, false, foes, 32);
        for (int32_t j = 0; j < fn; j++) {
            ShUnit *e = &b->units[foes[j]];
            if (!e->alive) continue;
            ShKitDmgOpts po;
            sh_kit_dmg_opts_default(&po, SH_DMG_PHYS, 0.0);
            po.flat_amount = da->atk * da->scale1;
            po.is_attack = true;
            po.is_skill = true;
            sh_kit_deal_damage(b, slot, e->slot, &po);
            if (e->alive && da->scale2 > 0.0) {
                ShKitDmgOpts ao;
                sh_kit_dmg_opts_default(&ao, SH_DMG_ARTS, 0.0);
                ao.flat_amount = da->atk * da->scale2;
                ao.is_skill = true;
                sh_kit_deal_damage(b, slot, e->slot, &ao);
            }
            if (e->alive && !opb_proj_has_hit(da, e->id, b->time, da->param1)) {
                opb_proj_mark_hit(da, e->id, b->time);
                sh_kit_push_from(b, slot, e->slot, da->x - da->vx, da->y - da->vy, da->iparam1, true, true);
            }
        }
    }
}

static bool kit_char_1048_orchd2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opb_sel_skill(ctx, "skchr_orchd2_1", "skchr_orchd2_2", "skchr_orchd2_3", 3);
    OpbUnitAux *aux = opb_aux_init(b, u);
    if (aux) aux->ai[0] = sel;
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) { p->dmg_type = SH_DMG_PHYS; p->multi_hit = 3; p->can_hit_fly = true; }
    ShUnitBase *ub = opb_base_mut(b, u);
    if (ub) {
        double rmod = sh_kit_talent_bb(u, 3, "respawn_time", -15.0);
        ub->respawn_time = fmax(0.0, ub->respawn_time + rmod);
    }

    opb_hook(ctx, SH_HOOK_DEPLOY, orchd2_on_deploy, (void *)(intptr_t)u->slot, 10, false);
    opb_hook(ctx, SH_HOOK_HIT, orchd2_on_hit, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_ATTACK, orchd2_on_attack, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_TICK, orchd2_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 10.0), opb_init_sp(u, 5.0), 1.6, NULL,
            orchd2_s1_start, orchd2_s1_end, orchd2_s1_tick, NULL);
        if (sk) sk->max_charges = 2;
    } else if (sel == 2) {
        ShKitBuffSpec lf = {0};
        lf.flags = SH_FLAG_LIFTOFF;
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SKILL_RANGE, SH_SP_TIME,
            opb_sp_cost(u, 18.0), opb_init_sp(u, 0.0), 4.2, &lf,
            orchd2_s2_start, orchd2_s2_end, orchd2_s2_tick, NULL);
        if (sk) sk->max_charges = 2;
    } else {
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 25.0), opb_init_sp(u, 15.0), 4.2, NULL,
            orchd2_s3_start, orchd2_s3_end, orchd2_s3_tick, NULL);
        if (sk) sk->max_charges = 2;
    }
    return true;
}

/* =========================================================================
 * Operator 28: char_4247_oxi (塔露拉 — Primal Guard)
 * ========================================================================= */

static void oxi_footprint_lease(ShBattle *b, ShUnit *u, OpbUnitAux *aux, ShUnit *e) {
    if (!aux || !e || !e->alive) return;
    int32_t r = sh_js_round_i32_fast(e->y), c = sh_js_round_i32_fast(e->x);
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g || !sh_grid_in_rect(g, r, c) || !sh_grid_ground_passable(g, r, c, true) ||
        g->tiles[r * SH_COLS + c].height != SH_HEIGHT_LOW) return;
    int32_t k = r * SH_COLS + c;
    double dur = sh_kit_talent_bb(u, 1, "field_duration", 5.0);
    int32_t cap = (int32_t)floor(sh_kit_talent_bb(u, 1, "max_count", 25.0));
    if (cap > OPB_FOOTPRINT_CAP) cap = OPB_FOOTPRINT_CAP;
    for (int32_t i = 0; i < aux->fp_count; i++) {
        if (aux->fp[i].key == k) { aux->fp[i].until = b->time + dur; return; }
    }
    if (aux->fp_count < cap) {
        aux->fp[aux->fp_count].key = k;
        aux->fp[aux->fp_count].until = b->time + dur;
        aux->fp_count++;
    }
}

static void oxi_s2_set_stack(ShBattle *b, ShUnit *u, OpbUnitAux *aux, int32_t n) {
    double dur = sh_kit_bb(u, "stack_duration", 12.0);
    if (n <= 0 || dur <= 0.0) {
        aux->ai[2] = 0;
        sh_kit_remove_buff_tag(b, u->slot, "skill:oxi:stack");
        return;
    }
    aux->ai[2] = n;
    aux->af[4] = b->time + dur;
    ShKitBuffSpec sb = {0};
    sb.atk_pct = sh_kit_bb(u, "atk", 0.30) * (double)n;
    sb.def_pct = sh_kit_bb(u, "def", 0.30) * (double)n;
    sh_kit_add_timed_buff(b, u->slot, u->slot, "skill:oxi:stack", dur + 0.1, &sb);
}

typedef struct {
    const ShBattle *battle;
    int32_t owner_slot;
    int32_t vid;
    int32_t enemy_id;
} OpbOxiWaveHit;

static OpbOxiWaveHit g_oxi_wave_hits[2048];
static uint32_t g_oxi_wave_hit_n = 0;
static const ShBattle *g_oxi_wave_hit_battle = NULL;

static bool oxi_wave_has_hit(const ShBattle *b, int32_t owner_slot, int32_t vid, int32_t enemy_id) {
    if (g_oxi_wave_hit_battle != b) return false;
    uint32_t n = g_oxi_wave_hit_n < 2048u ? g_oxi_wave_hit_n : 2048u;
    for (uint32_t i = 0; i < n; i++) {
        if (g_oxi_wave_hits[i].battle == b && g_oxi_wave_hits[i].owner_slot == owner_slot &&
            g_oxi_wave_hits[i].vid == vid && g_oxi_wave_hits[i].enemy_id == enemy_id) {
            return true;
        }
    }
    return false;
}

static void oxi_wave_mark_hit(const ShBattle *b, int32_t owner_slot, int32_t vid, int32_t enemy_id) {
    if (g_oxi_wave_hit_battle != b) {
        g_oxi_wave_hit_battle = b;
        g_oxi_wave_hit_n = 0;
    }
    OpbOxiWaveHit *r = &g_oxi_wave_hits[g_oxi_wave_hit_n++ & 2047u];
    r->battle = b;
    r->owner_slot = owner_slot;
    r->vid = vid;
    r->enemy_id = enemy_id;
}

static void oxi_s2_retaliate(ShBattle *b, ShUnit *u, int32_t src_slot) {
    if (!sh_kit_unit_up(u)) return;
    int32_t centre = -1;
    if (opb_valid_slot(b, src_slot) && b->units[src_slot].side == SH_SIDE_ENEMY && b->units[src_slot].alive &&
        b->units[src_slot].deployed && !b->units[src_slot].hidden &&
        !(sh_unit_stats_fast(b, &b->units[src_slot])->flags & (SH_FLAG_UNTARGETABLE | SH_FLAG_SLEEP))) {
        centre = src_slot;
    } else {
        centre = opb_pick_attack_target(b, u, false, true);
    }
    if (centre < 0) return;
    double cx = b->units[centre].x, cy = b->units[centre].y;
    double sc = sh_kit_bb(u, "retaliate_atk_scale", 2.0);
    double hr = sh_kit_bb(u, "heal_ratio", 0.30);
    int32_t foes[64];
    int32_t fn = 0;
    foes[fn++] = centre;
    for (int32_t i = 0; i < b->enemy_count && fn < 64; i++) {
        int32_t es = b->enemy_slots[i];
        if (es == centre) continue;
        ShUnit *e = &b->units[es];
        if (!e->alive || !e->deployed || e->hidden) continue;
        if (sh_unit_stats_fast(b, e)->flags & (SH_FLAG_UNTARGETABLE | SH_FLAG_SLEEP)) continue;
        if (sh_hypot_fast(e->x - cx, e->y - cy) <= 0.9 + 1e-9) {
            foes[fn++] = es;
        }
    }
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
    o.is_skill = true;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux) aux->ab[3] = true;
    for (int32_t i = 0; i < fn; i++) {
        if (!b->units[foes[i]].alive) continue;
        double dealt = sh_kit_deal_damage(b, u->slot, foes[i], &o);
        if (dealt > 0.0 && hr > 0.0 && sh_kit_unit_up(u)) {
            sh_kit_heal(b, u->slot, u->slot, dealt * hr, false, 0.0, false);
        }
    }
    if (aux) aux->ab[3] = false;
}

static void oxi_s3_volley(ShBattle *b, ShUnit *u, OpbUnitAux *aux, int32_t half) {
    /* CheckOxiFireRainSlot: single S3 channeler per player at a time */
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    for (int32_t j = 0; j < b->unit_count; j++) {
        if (j == u->slot) continue;
        ShUnit *other = &b->units[j];
        if (!other->alive || other->side != u->side || other->player_idx != u->player_idx) continue;
        OpbUnitAux *oaux = opb_aux_get(b, other, false);
        if (oaux && oaux->ab[4] && oaux->ai[0] == 3 && sh_kit_skill_active(rt, j)) return;
    }
    aux->ab[4] = true;

    int32_t fr = 0, fc = 1;
    sh_dir_vec((ShDir)u->dir, &fr, &fc);
    const ShRect *R = &b->cfg.rect;
    bool across = (fr == 0);
    int32_t lo = across ? R->r0 : R->c0;
    int32_t hi = across ? R->r1 : R->c1;
    int32_t mine = across ? u->tile_r : u->tile_c;
    int32_t a = mine - half, b_end = mine + half;
    if (hi - lo < b_end - a) { a = lo; b_end = hi; }
    else if (a < lo) { b_end += lo - a; a = lo; }
    else if (b_end > hi) { a -= b_end - hi; b_end = hi; }

    int32_t sign = across ? fc : fr;
    int32_t at = across ? u->tile_c : u->tile_r;
    int32_t back = sign > 0 ? (across ? R->c0 : R->r0) : (across ? R->c1 : R->r1);
    int32_t edge = sign > 0 ? (across ? R->c1 : R->r1) : (across ? R->c0 : R->r0);
    int32_t from = sign > 0 ? (at - 11 > back ? at - 11 : back) : (at + 11 < back ? at + 11 : back);
    double exit_dist = sh_kit_bb(u, "wave_exit_distance", 2.0);
    double to = (double)edge + (double)sign * exit_dist;
    double atk = sh_unit_stats_fast(b, u)->atk;
    double speed = sh_kit_bb(u, "wave_speed", 4.0);
    double reach = sh_kit_bb(u, "projectile_range", 0.5);
    double rad = sh_kit_bb(u, "range_radius", 1.5);
    double sc = sh_kit_bb(u, "heatwave_atk_scale", 1.5);
    double rep = sh_kit_bb(u, "same_wave_repeat_damage_scale", 0.15);
    double rdelay = sh_kit_bb(u, "random_birth_delay", 0.0);
    int32_t vid = ++aux->ai[5];

    for (int32_t lane = a; lane <= b_end; lane++) {
        OpbProj *hw = opb_proj_alloc(b, OPB_PROJ_OXI_HEATWAVE, u->slot);
        hw->x = across ? (double)from : (double)lane;
        hw->y = across ? (double)lane : (double)from;
        hw->vx = across ? (double)sign : 0.0;
        hw->vy = across ? 0.0 : (double)sign;
        hw->left = fabs(to - (double)from);
        hw->speed = speed > 0.1 ? speed : 4.0;
        hw->radius = reach > 0.1 ? reach : 0.5;
        hw->blast_radius = rad > 0.1 ? rad : 1.5;
        hw->life = 25.0;
        hw->wait = rdelay > 0.0 ? sh_rng_range(&b->rng, 0.0, rdelay) : 0.0;
        hw->atk = atk;
        hw->scale1 = sc;
        hw->scale2 = rep;
        hw->iparam1 = vid;
    }
}

static void oxi_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo; (void)ud;
    int32_t tslot = opb_pick_attack_target(b, u, false, true);
    if (tslot < 0) return;
    int32_t tr = sh_js_round_i32_fast(b->units[tslot].y);
    int32_t tc = sh_js_round_i32_fast(b->units[tslot].x);
    double sc = sh_kit_bb(u, "atk_scale", 2.4);
    double fear_d = sh_kit_bb(u, "fear", 3.0);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
    o.is_attack = true;
    o.is_skill = true;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t eslot = b->enemy_slots[i];
        if (!opb_valid_slot(b, eslot)) continue;
        ShUnit *e = &b->units[eslot];
        if (!e->alive || !sh_kit_can_target_enemy(b, u, e, false, true, false)) continue;
        if (eslot == tslot || (sh_js_round_i32_fast(e->y) == tr && sh_js_round_i32_fast(e->x) == tc)) {
            sh_kit_deal_damage(b, u->slot, eslot, &o);
            if (e->alive && fear_d > 0.0) sh_kit_apply_fear(rt, b, u->slot, eslot, fear_d, false);
        }
    }
}

static void oxi_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (!aux) return;
    double dur = sh_kit_bb(u, "skill_duration", 2.0);
    ShKitBuffSpec wb = {0};
    sh_kit_add_timed_buff(b, u->slot, u->slot, "skill:oxi:guardWindow", dur, &wb);
    aux->af[5] = b->time; /* shelter starts after the triggering damage instance */
    aux->af[6] = dur;
    aux->af[7] = b->time + dur;
    int32_t cap = (int32_t)floor(sh_kit_bb(u, "max_stack_cnt", 3.0));
    int32_t next = aux->ai[2] + 1;
    if (next > cap) next = cap;
    oxi_s2_set_stack(b, u, aux, next);
    opb_sync_hit_all_blocked(b, u);
    if (aux->ab[6]) {
        /* Triggered inside incoming SH_HOOK_HIT: defer retaliation until after this hit resolves. */
        aux->ab[5] = true;
        aux->ai[4] = aux->ai[3];
    } else {
        oxi_s2_retaliate(b, u, aux->ai[3]);
    }
}

static void oxi_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opb_save_profile(b, u);
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) p->no_attack = true;
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (!aux) return;
    aux->ab[0] = false; /* overdrive fired */
    aux->af[3] = sh_kit_bb(u, "normal_interval", 2.6667);
    oxi_s3_volley(b, u, aux, (int32_t)floor(sh_kit_bb(u, "normal_half_width", 1.0)));
}

static void oxi_s3_overdrive(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    aux->ab[0] = true;
    aux->af[3] = sh_kit_bb(u, "overload_interval", 2.0);
    oxi_s3_volley(b, u, aux, (int32_t)floor(sh_kit_bb(u, "overload_half_width", 2.0)));
}

static void oxi_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    aux->af[3] -= dt;
    if (aux->af[3] <= 1e-9) {
        double iv = aux->ab[0] ? sh_kit_bb(u, "overload_interval", 2.0) : sh_kit_bb(u, "normal_interval", 2.6667);
        int32_t hw = (int32_t)floor(aux->ab[0] ? sh_kit_bb(u, "overload_half_width", 2.0) : sh_kit_bb(u, "normal_half_width", 1.0));
        aux->af[3] += (iv > 0.2 ? iv : 2.0);
        if (!sk || sk->time_left > dt * 0.5) {
            oxi_s3_volley(b, u, aux, hw);
        }
    }
}

static void oxi_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason r, void *ud) {
    (void)sk; (void)r; (void)ud;
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (aux) aux->ab[4] = false;
    opb_restore_profile(b, u);
}

static void oxi_on_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || sh_kit_skill_active(sh_kit_runtime_for_battle(b), slot)) return;
    if (aux->ai[1] > 0) aux->ai[1]--;
    aux->af[1] = b->time + sh_kit_talent_bb(u, 0, "arcane_idle_delay", 3.0);
}

static void oxi_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, true);
    if (!aux) return;
    aux->ai[1] = 0;
    aux->af[1] = b->time + sh_kit_talent_bb(u, 0, "arcane_idle_delay", 3.0);
    aux->af[2] = b->time + sh_kit_talent_bb(u, 0, "arcane_step_interval", 1.0);
    aux->fp_count = 0;
    aux->trail_count = 0;
    aux->burn_count = 0;
}

static void oxi_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;

    /* T1 Rage bonus on arts/elemental damage output + S2 buffed normal attack */
    if (hc->source_slot == slot && sh_kit_unit_up(u)) {
        if (hc->dmg_type == SH_DMG_ARTS || hc->dmg_type == SH_DMG_ELEMENTAL) {
            double step = sh_kit_talent_bb(u, 0, "arcane_step", 0.035);
            if (aux->ai[1] > 0 && step > 0.0) hc->mul *= (1.0 + step * (double)aux->ai[1]);
        }
        if (aux->ai[0] == 2 && aux->ai[2] > 0 && !aux->ab[3] &&
            !sh_kit_skill_active(sh_kit_runtime_for_battle(b), slot)) {
            hc->amount *= sh_kit_bb(u, "attack@buffed_attack_atk_scale", 1.0);
        }
    }

    /* S2 reactive guard manager on incoming attack damage (phys/arts/true/elemental, non-ally, non-terrain) */
    if (hc->target_slot == slot && !hc->cancel && !hc->prevented && aux->ai[0] == 2 && sh_kit_unit_up(u) &&
        (hc->dmg_type == SH_DMG_PHYS || hc->dmg_type == SH_DMG_ARTS ||
         hc->dmg_type == SH_DMG_TRUE || hc->dmg_type == SH_DMG_ELEMENTAL)) {
        bool is_terrain = b->terrains_enabled && hc->source_slot < 0 && hc->credit_slot < 0 &&
                          hc->unit_slot < 0 && hc->dmg_type == SH_DMG_TRUE;
        int32_t from_slot = opb_valid_slot(b, hc->source_slot) ? hc->source_slot : hc->credit_slot;
        bool from_ally = opb_valid_slot(b, from_slot) && b->units[from_slot].side == u->side;
        if (!is_terrain && !from_ally && b->time >= aux->af[7] - 1e-9 &&
            !sh_kit_has_buff(b, slot, "skill:oxi:guardWindow") &&
            opb_can_act(b, u) && !(sh_unit_stats_fast(b, u)->flags & SH_FLAG_SILENCE)) {
            ShSkillRuntime *sk = sh_kit_skill_rt(sh_kit_runtime_for_battle(b), slot);
            if (sk && sk->charges > 0) {
                aux->ai[3] = hc->source_slot;
                aux->ab[6] = true;
                bool cast_ok = sh_skill_rt_cast(sk, b, u);
                aux->ab[6] = false;
                if (cast_ok) {
                    if (hc->dmg_type == SH_DMG_PHYS || hc->dmg_type == SH_DMG_ARTS) {
                        hc->mul *= sh_kit_bb(u, "damage_remaining_scale", 0.20);
                    }
                }
            }
        }
    }
}

static void oxi_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (hc->target_slot == slot) {
        OpbUnitAux *aux = opb_aux_get(b, u, false);
        if (aux && aux->ab[5]) {
            aux->ab[5] = false;
            if (sh_kit_unit_up(u)) oxi_s2_retaliate(b, u, aux->ai[4]);
        }
    }
    if (hc->source_slot != slot || !opb_valid_slot(b, hc->target_slot)) return;
    ShUnit *t = &b->units[hc->target_slot];
    if (!sh_kit_unit_up(u) || hc->dmg_type != SH_DMG_ARTS || hc->amount <= 0.0 || t->side != SH_SIDE_ENEMY || !t->alive) return;
    double ep = sh_kit_talent_bb(u, 0, "ep_damage_ratio", 0.15);
    if (ep > 0.0) sh_kit_deal_elem(b, slot, t->slot, SH_ELEM_BURN, hc->amount * ep, 0.0, SH_DMG_ELEMENTAL, NULL);
}

static void oxi_on_elem_burst(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->elem_id != SH_ELEM_BURN || !opb_valid_slot(b, slot) || !opb_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux || !sh_kit_unit_up(u) || e->side != SH_SIDE_ENEMY) return;
    double iv = sh_kit_talent_bb(u, 1, "field_interval", 0.3);
    int32_t key = sh_js_round_i32_fast(e->y) * SH_COLS + sh_js_round_i32_fast(e->x);
    for (int32_t i = 0; i < aux->trail_count; i++) {
        if (aux->trails[i].enemy_slot == e->slot) {
            aux->trails[i].until = b->time + 5.0;
            aux->trails[i].last_key = key;
            aux->trails[i].next_lease = b->time + iv;
            oxi_footprint_lease(b, u, aux, e);
            return;
        }
    }
    if (aux->trail_count < OPB_TRAIL_CAP) {
        OpbTrail *tr = &aux->trails[aux->trail_count++];
        tr->enemy_slot = e->slot;
        tr->enemy_id = e->id;
        tr->last_key = key;
        tr->until = b->time + 5.0;
        tr->next_lease = b->time + iv;
        oxi_footprint_lease(b, u, aux, e);
    }
}

static void oxi_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !opb_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpbUnitAux *aux = opb_aux_get(b, u, false);
    if (!aux) return;
    double dt = hc && hc->dt > 0.0 ? hc->dt : b->dt;

    if (sh_kit_unit_up(u)) {
        if (aux->ab[5]) {
            aux->ab[5] = false;
            oxi_s2_retaliate(b, u, aux->ai[4]);
        }
        /* T1 Rage buildup */
        double step_iv = sh_kit_talent_bb(u, 0, "arcane_step_interval", 1.0);
        double step = sh_kit_talent_bb(u, 0, "arcane_step", 0.035);
        int32_t rmax = step > 0.0 ? (int32_t)lround(sh_kit_talent_bb(u, 0, "arcane_max", 0.21) / step) : 6;
        if (step_iv > 0.0 && b->time >= aux->af[2] - 1e-9) {
            aux->af[2] = b->time + step_iv;
            if (b->time >= aux->af[1] - 1e-9 && aux->ai[1] < rmax) aux->ai[1]++;
        }

        /* S2 stack step-down decay, linear shelter decay & hitAllBlocked profile */
        if (aux->ai[0] == 2) {
            if (aux->ai[2] > 0 && b->time >= aux->af[4] - 1e-9) {
                oxi_s2_set_stack(b, u, aux, aux->ai[2] - 1);
            }
            if (aux->ai[2] > 0) {
                opb_sync_hit_all_blocked(b, u);
            } else {
                ShAttackProfile *p = opb_profile_mut(b, u);
                if (p) p->max_targets = 1;
            }
            if (aux->af[6] > 0.0) {
                double elapsed = b->time - aux->af[5];
                double total_d = aux->af[6];
                double hold_d = sh_kit_bb(u, "shelter_hold_duration", 0.5);
                double v0 = sh_kit_bb(u, "damage_resistance", 0.50);
                if (elapsed >= total_d - 1e-9) {
                    aux->af[6] = 0.0;
                } else if (v0 > 0.0 && elapsed > 0.5 * dt) {
                    double val = elapsed <= hold_d + 1e-9
                        ? v0
                        : v0 * fmax(0.0, (total_d - elapsed) / fmax(1e-9, total_d - hold_d));
                    if (val > 1e-9) opb_hold_protect(b, u->slot, u->slot, val, 1.5 * dt);
                }
            }
        }

        /* T2 Footprints expiration, trails, and per-enemy periodic arts DoT */
        double fiv = sh_kit_talent_bb(u, 1, "field_interval", 0.3);
        double fsc = sh_kit_talent_bb(u, 1, "field_atk_scale", 0.18);
        double flife = fiv * 2.0;
        int32_t fp_keep = 0;
        for (int32_t i = 0; i < aux->fp_count; i++) {
            if (b->time < aux->fp[i].until - 1e-9) aux->fp[fp_keep++] = aux->fp[i];
        }
        aux->fp_count = fp_keep;

        int32_t tr_keep = 0;
        for (int32_t i = 0; i < aux->trail_count; i++) {
            OpbTrail *tr = &aux->trails[i];
            if (!opb_valid_slot(b, tr->enemy_slot) || !b->units[tr->enemy_slot].alive ||
                b->units[tr->enemy_slot].id != tr->enemy_id || b->time >= tr->until - 1e-9) continue;
            ShUnit *e = &b->units[tr->enemy_slot];
            if (!e->hidden) {
                int32_t k = sh_js_round_i32_fast(e->y) * SH_COLS + sh_js_round_i32_fast(e->x);
                if (k != tr->last_key) { tr->last_key = k; oxi_footprint_lease(b, u, aux, e); }
                int32_t lg = 0;
                while (b->time >= tr->next_lease - 1e-9 && lg++ < 8) { tr->next_lease += fiv; oxi_footprint_lease(b, u, aux, e); }
            }
            aux->trails[tr_keep++] = *tr;
        }
        aux->trail_count = tr_keep;

        int32_t b_keep = 0;
        for (int32_t i = 0; i < aux->burn_count; i++) {
            OpbBurnRec *br = &aux->burns[i];
            if (opb_valid_slot(b, br->enemy_slot) && b->units[br->enemy_slot].alive &&
                b->units[br->enemy_slot].id == br->enemy_id && b->time < br->until - 1e-9) {
                aux->burns[b_keep++] = *br;
            }
        }
        aux->burn_count = b_keep;

        if ((aux->fp_count > 0 || aux->burn_count > 0) && fiv > 0.0 && fsc > 0.0) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, fsc);
            o.is_talent = true;
            o.is_dot = true;
            aux->ab[3] = true;
            for (int32_t i = 0; i < b->enemy_count; i++) {
                int32_t eslot = b->enemy_slots[i];
                if (!opb_valid_slot(b, eslot)) continue;
                ShUnit *e = &b->units[eslot];
                if (!e->alive || !e->deployed || e->hidden || sh_unit_is_flying_fast(b, e)) continue;
                bool on = false;
                if (aux->fp_count > 0) {
                    int32_t ckeys[16];
                    int32_t ckn = sh_collider_keys(e, ckeys, 16);
                    for (int32_t ck = 0; ck < ckn && !on; ck++) {
                        for (int32_t j = 0; j < aux->fp_count; j++) {
                            if (aux->fp[j].key == ckeys[ck]) { on = true; break; }
                        }
                    }
                }
                int32_t bi = -1;
                for (int32_t j = 0; j < aux->burn_count; j++) {
                    if (aux->burns[j].enemy_slot == eslot && aux->burns[j].enemy_id == e->id) { bi = j; break; }
                }
                if (bi < 0) {
                    if (on && aux->burn_count < OPB_BURN_CAP) {
                        OpbBurnRec *br = &aux->burns[aux->burn_count++];
                        br->enemy_slot = eslot;
                        br->enemy_id = e->id;
                        br->next_tick = b->time + fiv;
                        br->until = b->time + flife;
                    }
                    continue;
                }
                OpbBurnRec *br = &aux->burns[bi];
                if (b->time < br->next_tick - 1e-9) continue;
                br->next_tick += fiv;
                if (!on) continue;
                br->until = b->time + flife;
                uint32_t efl = sh_unit_stats_fast(b, e)->flags;
                if (efl & (SH_FLAG_UNTARGETABLE | SH_FLAG_INVULNERABLE)) continue;
                if ((efl & SH_FLAG_STEALTH) && e->blocked_by < 0) continue;
                sh_kit_deal_damage(b, slot, eslot, &o);
            }
            aux->ab[3] = false;
        }
    } else {
        /* Clear footprints/trails/burns when Oxi leaves the field */
        aux->fp_count = 0;
        aux->trail_count = 0;
        aux->burn_count = 0;
    }

    /* S3 heatwaves fly even after skill/unit ends */
    for (int32_t i = 0; i < OPB_PROJ_CAP; i++) {
        OpbProj *hw = &g_opb_proj[i];
        if (!hw->active || hw->kind != OPB_PROJ_OXI_HEATWAVE || hw->battle != b || hw->owner_slot != slot) continue;
        if (hw->wait > 0.0) { hw->wait -= dt; continue; }
        double step = fmin(hw->speed * dt, hw->left);
        hw->x += hw->vx * step;
        hw->y += hw->vy * step;
        hw->left -= step;
        hw->age += dt;
        int32_t probe[32];
        int32_t pn = sh_kit_enemies_in_radius(b, slot, hw->x, hw->y, hw->radius, true, false, false, probe, 32);
        if (pn > 0) {
            int32_t best_slot = probe[0];
            double best_d = 1e30;
            int32_t best_seq = 0x7fffffff;
            for (int32_t k = 0; k < pn; k++) {
                ShUnit *cand = &b->units[probe[k]];
                double d = sh_body_dist(cand, hw->x, hw->y);
                if (d < 0.0) d = 0.0;
                if (d < best_d - 1e-9 || (fabs(d - best_d) <= 1e-9 && cand->spawn_seq < best_seq)) {
                    best_d = d; best_seq = cand->spawn_seq; best_slot = probe[k];
                }
            }
            ShUnit *tg = &b->units[best_slot];
            int32_t foes[64];
            int32_t fn = 0;
            foes[fn++] = best_slot;
            for (int32_t ei = 0; ei < b->enemy_count && fn < 64; ei++) {
                int32_t es = b->enemy_slots[ei];
                if (es == best_slot) continue;
                const ShUnit *cand = &b->units[es];
                if (!sh_kit_can_target_enemy(b, u, cand, true, false, false)) continue;
                if (sh_hypot_fast(cand->x - tg->x, cand->y - tg->y) <= hw->blast_radius + 1e-9) {
                    foes[fn++] = es;
                }
            }
            aux->ab[3] = true;
            for (int32_t j = 0; j < fn; j++) {
                ShUnit *e = &b->units[foes[j]];
                if (!e->alive) continue;
                bool burst = opb_unit_in_burst(b, e, SH_STATUS_BURN_BURST);
                bool repeat = oxi_wave_has_hit(b, slot, hw->iparam1, e->id);
                ShKitDmgOpts o;
                sh_kit_dmg_opts_default(&o, burst ? SH_DMG_ELEMENTAL : SH_DMG_ARTS, 0.0);
                o.flat_amount = hw->atk * hw->scale1 * (repeat ? hw->scale2 : 1.0);
                o.is_skill = true;
                sh_kit_deal_damage(b, slot, e->slot, &o);
                oxi_wave_mark_hit(b, slot, hw->iparam1, e->id);
            }
            aux->ab[3] = false;
            hw->active = false;
        } else if (hw->left <= 1e-9 || hw->age >= hw->life - 1e-9) {
            hw->active = false;
        }
    }
}

static bool kit_char_4247_oxi(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opb_sel_skill(ctx, "skchr_oxi_1", "skchr_oxi_2", "skchr_oxi_3", 3);
    OpbUnitAux *aux = opb_aux_init(b, u);
    if (aux) {
        aux->ai[0] = sel;
        aux->af[1] = b->time + sh_kit_talent_bb(u, 0, "arcane_idle_delay", 3.0);
        aux->af[2] = b->time + sh_kit_talent_bb(u, 0, "arcane_step_interval", 1.0);
    }
    ShAttackProfile *p = opb_profile_mut(b, u);
    if (p) p->dmg_type = SH_DMG_ARTS;

    opb_hook(ctx, SH_HOOK_DEPLOY, oxi_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_ATTACK, oxi_on_attack, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_HIT, oxi_on_hit, (void *)(intptr_t)u->slot, 100, false);
    opb_hook(ctx, SH_HOOK_DAMAGED, oxi_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_ELEMENT_BURST, oxi_on_elem_burst, (void *)(intptr_t)u->slot, 0, false);
    opb_hook(ctx, SH_HOOK_TICK, oxi_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opb_sp_cost(u, 7.0), opb_init_sp(u, 0.0), true, NULL, oxi_s1_atk, NULL);
    } else if (sel == 2) {
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_NEVER, SH_SP_TIME,
            opb_sp_cost(u, 10.0), opb_init_sp(u, 10.0), opb_max_charges(u, 5),
            false, oxi_s2_start, NULL, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.40);
        sh_kit_setup_skill_overdrive(ctx->rt, u->slot, SH_TRIG_GDGLOW_SKILL_2, SH_SP_TIME,
            opb_sp_cost(u, 45.0), opb_init_sp(u, 25.0), opb_dur(u, 36.0), &sb,
            oxi_s3_start, oxi_s3_overdrive, oxi_s3_end, oxi_s3_tick, NULL);
    }
    return true;
}

/* =========================================================================
 * Registration Entry Point (28/28 6-Star DIY Operator Kits, Batch 2)
 * ========================================================================= */

static const ShOpKitEntry k_op_b_entries[28] = {
    { "char_1044_hsgma2", NULL, 0, kit_char_1044_hsgma2, "skchr_hsgma2_3" },
    { "char_017_huang",   NULL, 0, kit_char_017_huang,   "skchr_huang_2"  },
    { "char_134_ifrit",   NULL, 0, kit_char_134_ifrit,   "skchr_ifrit_2"  },
    { "char_4009_irene",  NULL, 0, kit_char_4009_irene,  "skchr_irene_3"  },
    { "char_4072_ironmn", NULL, 0, kit_char_4072_ironmn, "skchr_ironmn_3" },
    { "char_1034_jesca2", NULL, 0, kit_char_1034_jesca2, "skchr_jesca2_3" },
    { "char_4065_judge",  NULL, 0, kit_char_4065_judge,  "skchr_judge_3"  },
    { "char_003_kalts",   NULL, 0, kit_char_003_kalts,   "skchr_kalts_3"  },
    { "char_1052_kalts2", NULL, 0, kit_char_1052_kalts2, "skchr_kalts2_2" },
    { "char_1043_leizi2", NULL, 0, kit_char_1043_leizi2, "skchr_leizi2_3" },
    { "char_4011_lessng", NULL, 0, kit_char_4011_lessng, "skchr_lessng_3" },
    { "char_4080_lin",    NULL, 0, kit_char_4080_lin,    "skchr_lin_3"    },
    { "char_2023_ling",   NULL, 0, kit_char_2023_ling,   "skchr_ling_3"   },
    { "char_322_lmlee",   NULL, 0, kit_char_322_lmlee,   "skchr_lmlee_3"  },
    { "char_4133_logos",  NULL, 0, kit_char_4133_logos,  "skchr_logos_3"  },
    { "char_4217_makoto", NULL, 0, kit_char_4217_makoto, "skchr_makoto_3" },
    { "char_4204_mantra", NULL, 0, kit_char_4204_mantra, "skchr_mantra_3" },
    { "char_4141_marcil", NULL, 0, kit_char_4141_marcil, "skchr_marcil_2" },
    { "char_4230_mcnist", NULL, 0, kit_char_4230_mcnist, "skchr_mcnist_3" },
    { "char_248_mgllan",  NULL, 0, kit_char_248_mgllan,  "skchr_mgllan_3" },
    { "char_4179_monstr", NULL, 0, kit_char_4179_monstr, "skchr_monstr_3" },
    { "char_4138_narant", NULL, 0, kit_char_4138_narant, "skchr_narant_3" },
    { "char_4212_nasti",  NULL, 0, kit_char_4212_nasti,  "skchr_nasti_2"  },
    { "char_450_necras",  NULL, 0, kit_char_450_necras,  "skchr_necras_3" },
    { "char_2014_nian",   NULL, 0, kit_char_2014_nian,   "skchr_nian_3"   },
    { "char_4182_oblvns", NULL, 0, kit_char_4182_oblvns, "skchr_oblvns_3" },
    { "char_1048_orchd2", NULL, 0, kit_char_1048_orchd2, "skchr_orchd2_3" },
    { "char_4247_oxi",    NULL, 0, kit_char_4247_oxi,    "skchr_oxi_3"    }
};

static void opb_reset_battle(const ShBattle *b, const ShKitRuntime *rt) {
    (void)rt;
    if (!b) return;
    for (int32_t i = 0; i < OPB_AUX_CAP; i++)       if (g_opb_aux[i].in_use && g_opb_aux[i].battle == b) g_opb_aux[i].in_use = false;
    for (int32_t i = 0; i < OPB_PROJ_CAP; i++)      if (g_opb_proj[i].active && g_opb_proj[i].battle == b) g_opb_proj[i].active = false;
    for (int32_t i = 0; i < OPB_STEAL_CAP; i++)     if (g_opb_steal[i].active && g_opb_steal[i].battle == b) g_opb_steal[i].active = false;
    for (int32_t i = 0; i < OPB_FEVER_CAP; i++)     if (g_opb_fever[i].active && g_opb_fever[i].battle == b) g_opb_fever[i].active = false;
    for (int32_t i = 0; i < OPB_LIN_GLASS_CAP; i++) if (g_opb_glass[i].active && g_opb_glass[i].battle == b) g_opb_glass[i].active = false;
    for (int32_t i = 0; i < OPB_NBOOM_CAP; i++)     if (g_opb_nboom[i].active && g_opb_nboom[i].battle == b) g_opb_nboom[i].active = false;
    g_oxi_wave_hit_n = 0u;
}

SH_API void sh_opkits_register_op_b(ShOpKitRegistry *reg) {
    sh_kit_register_reset_cb(opb_reset_battle);
    if (!reg) return;
    sh_opkit_register_batch(reg, k_op_b_entries, 28);
}
