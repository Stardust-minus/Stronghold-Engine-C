/* src/core/kits/kits_op_a.c — Pure-C23 1:1 Port of Batch 1 of 6-Star DIY Operator Kits
 * (28 operators alphabetically: op-aglna2 through op-hodrer).
 *
 * Zero-per-tick-malloc, deterministic IEEE-754 implementation built on sh_kits_shared.h.
 * Registers all 28 operator kits via sh_opkits_register_op_a().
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

#define OPA_AUX_CAP        128
#define OPA_MISS_SRC_CAP   32
#define OPA_SLIME_TILE_CAP 64
#define OPA_SLIME_SRC_CAP  8
#define OPA_WIND_CAP       32
#define OPA_SHELL_CAP      16
#define OPA_DREAD_CAP      1024
#define OPA_MEANS_CAP      512
#define OPA_BUBBLE_CAP     128
#define OPA_FLOAT_CAP      128
#define OPA_DOM_CAP        16
#define OPA_BOMB_CAP       128
#define OPA_HOD_MARK_CAP   256
#define OPA_CARRY_CAP      16
#define OPA_SPARE_CAP      32
#define OPA_WATER_CAP      16
#define OPA_INFL_CAP       64
#define OPA_HL_ROUND_CAP   256
#define OPA_HL_STRIKE_CAP  1024

typedef struct OpAUnitAux {
    bool in_use;
    const ShBattle *battle;
    int32_t unit_slot;
    int32_t unit_id;

    bool has_saved_prof;
    ShAttackProfile saved_prof;

    bool has_saved_range;
    int8_t saved_rel_rc[SH_MAX_RANGE_CELLS * 2];
    int16_t saved_rel_count;

    /* Per-unit scratch slots */
    double af[16];
    int32_t ai[16];
    uint32_t au[8];
    int32_t ids[32];
    double times[32];
    int32_t id_count;

    /* Extra anchored/composite range tile keys */
    int32_t extra_keys[SH_MAX_RANGE_CELLS];
    int32_t extra_count;
} OpAUnitAux;

/* Shared hit-rate miss source (Ascalon S3, Crownslayer T1, Ela S1 influence) */
typedef enum OpAMissKind {
    OPA_MISS_ASCLN = 1,
    OPA_MISS_CROSLY = 2,
    OPA_MISS_ELA = 3
} OpAMissKind;

typedef struct OpAMissSrc {
    bool active;
    const ShBattle *battle;
    OpAMissKind kind;
    int32_t unit_slot;
    int32_t unit_id;
    double phys_cut;
    double arts_cut;
    double extra_val; /* Ascalon S3 heal_ratio or Crownslayer S2 scale */
} OpAMissSrc;

/* Ela influence record per (battle, owner, enemy) */
typedef struct OpAInfluence {
    bool active;
    const ShBattle *battle;
    int32_t src_slot;
    int32_t src_id;
    int32_t enemy_slot;
    int32_t enemy_id;
    double until;
    double phys_cut;
    double arts_cut;
} OpAInfluence;

/* Ascalon Dread DoT record per (battle, owner, enemy) */
typedef struct OpADreadRec {
    bool active;
    const ShBattle *battle;
    int32_t src_slot;
    int32_t src_id;
    int32_t enemy_slot;
    int32_t enemy_id;
    int32_t stacks;
    int32_t max_stacks;
    double move_speed;
    double atk_ratio;
    double interval;
    double acc;
    double until;
} OpADreadRec;

/* Chen2 spare ammo & water terrain & slime tiles */
typedef struct OpASpareSrc {
    bool active;
    const ShBattle *battle;
    int32_t unit_slot;
    int32_t unit_id;
    double prob_self;
    double prob_sniper;
    double prob_other;
} OpASpareSrc;

typedef struct OpAWaterFlag {
    bool active;
    const ShBattle *battle;
    bool on;
} OpAWaterFlag;

typedef struct OpASlimeTile {
    int32_t key;
    double until;
    double ms;
    double def_flat;
} OpASlimeTile;

typedef struct OpASlimeSrc {
    bool active;
    const ShBattle *battle;
    int32_t src_slot;
    int32_t src_id;
    double tick_acc;
    OpASlimeTile tiles[OPA_SLIME_TILE_CAP];
    int32_t tile_count;
} OpASlimeSrc;

/* Demetri Means stacks */
typedef struct OpAMeansRec {
    bool active;
    const ShBattle *battle;
    int32_t src_slot;
    int32_t src_id;
    int32_t enemy_slot;
    int32_t enemy_id;
    int32_t stacks;
    int32_t cap5;
    int32_t cap8;
    double pct;
    double until;
} OpAMeansRec;

/* Dominion shared field registry */
typedef struct OpADomEntry {
    bool active;
    const ShBattle *battle;
    int32_t unit_slot;
    int32_t unit_id;
    double aspd_cut;
    int32_t cached_seq;
    double cached_atk;
    uint64_t cached_bits[(SH_TILES + 63) / 64];
} OpADomEntry;

/* Haruka Bubble & S3 Float DoT */
typedef struct OpABubble {
    bool active;
    const ShBattle *battle;
    int32_t src_slot;
    int32_t src_id;
    int32_t ally_slot;
    int32_t ally_id;
    double shelter;
    double cached_atk;
    double heal_scale;
    double sp_prob;
    double sp_amt;
    bool breaking;
    double break_at;
} OpABubble;

typedef struct OpAFloatDot {
    bool active;
    const ShBattle *battle;
    int32_t src_slot;
    int32_t src_id;
    int32_t enemy_slot;
    int32_t enemy_id;
    double last_atk;
    double scale;
    double iv;
    double next_at;
    double until;
} OpAFloatDot;

/* Ho'olheyak S3 Whirlwind */
typedef struct OpAWind {
    bool active;
    const ShBattle *battle;
    int32_t src_slot;
    int32_t src_id;
    int32_t deploy_seq;
    double x;
    double y;
    double dx;
    double dy;
    double left;
    double age;
    double delay;
    double lo_scale;
    double hi_scale;
    double lev_dur;
    double pen_val;
    double cached_atk;
} OpAWind;

/* Ash S3 Breach Shell */
typedef struct OpAShell {
    bool active;
    const ShBattle *battle;
    int32_t src_slot;
    int32_t src_id;
    double x;
    double y;
    double dr;
    double dc;
    double left;
    int32_t cur_r;
    int32_t cur_c;
    bool cur_low;
    double atk;
    double path_scale;
    double wall_scale;
    double blast_scale;
    int32_t force;
    double fly_scale;
    int32_t hit_ids[16];
    int32_t hit_count;
} OpAShell;

/* W S3 Delayed Bomb */
typedef struct OpAWBomb {
    bool active;
    const ShBattle *battle;
    int32_t src_slot;
    int32_t src_id;
    int32_t target_slot;
    int32_t target_id;
    double x;
    double y;
    double detonate_at;
    double cached_atk;
    double scale;
    double stun_dur;
    double blocked_mul;
} OpAWBomb;

/* Hoederer S3 Burn Mark */
typedef struct OpAHodMark {
    bool active;
    const ShBattle *battle;
    int32_t src_slot;
    int32_t src_id;
    int32_t enemy_slot;
    int32_t enemy_id;
    double dmg;
    double acc;
} OpAHodMark;

/* Clemensha S2 Carriage */
typedef struct OpACarriage {
    bool active;
    const ShBattle *battle;
    int32_t src_slot;
    int32_t src_id;
    double x;
    double y;
    double ox;
    double oy;
    double dr;
    double dc;
    double distance;
    double moved;
    double mass_left;
    int32_t max_pass;
    int32_t pass_slots[OPA_CARRY_CAP];
    int32_t pass_ids[OPA_CARRY_CAP];
    int32_t pass_count;
    bool stopped;
    double vortex_acc;
    double move_speed_debuff;
    double water_elem;
    double phys_scale;
} OpACarriage;

/* Zima Alter (headb2) delayed/spreading highland round & strike pools */
typedef struct OpAHighlandRound {
    bool active;
    const ShBattle *battle;
    int32_t src_slot;
    int32_t src_id;
    int32_t deploy_seq;
    int32_t depth;
    int32_t pending_count;
    bool s3;
    double atk;
    double sp;
    uint64_t seen[(SH_TILES + 63) / 64];
} OpAHighlandRound;

typedef struct OpAHighlandStrike {
    bool active;
    const ShBattle *battle;
    int32_t round_idx;
    int32_t tile_k;
    int32_t step;
} OpAHighlandStrike;

typedef struct OpADorothTrap {
    bool active;
    const ShBattle *battle;
    int32_t owner_slot;
    int32_t owner_id;
    int32_t tok_slot;
    int32_t tok_id;
    int32_t r;
    int32_t c;
    double mul;
    double chain_at; /* > 0 when S3 delayed chain trigger is scheduled */
} OpADorothTrap;

typedef struct OpADminonBurst {
    bool active;
    const ShBattle *battle;
    int32_t src_slot;
    int32_t src_id;
    double cached_atk;
    double scale;
    double stun;
    uint64_t field_bits[(SH_TILES + 63) / 64];
} OpADminonBurst;

#define OPA_DOROTH_TRAP_CAP 256
#define OPA_DMINON_BURST_CAP 64

static OpAUnitAux        g_opa_aux[OPA_AUX_CAP];
static OpAMissSrc        g_opa_miss[OPA_MISS_SRC_CAP];
static OpAInfluence      g_opa_infl[OPA_INFL_CAP];
static OpADreadRec       g_opa_dread[OPA_DREAD_CAP];
static OpASpareSrc       g_opa_spare[OPA_SPARE_CAP];
static OpAWaterFlag      g_opa_water[OPA_WATER_CAP];
static OpASlimeSrc       g_opa_slime[OPA_SLIME_SRC_CAP];
static OpAMeansRec       g_opa_means[OPA_MEANS_CAP];
static OpADomEntry       g_opa_doms[OPA_DOM_CAP];
static OpABubble         g_opa_bubbles[OPA_BUBBLE_CAP];
static OpAFloatDot       g_opa_floats[OPA_FLOAT_CAP];
static OpAWind           g_opa_winds[OPA_WIND_CAP];
static OpAShell          g_opa_shells[OPA_SHELL_CAP];
static OpAWBomb          g_opa_wbombs[OPA_BOMB_CAP];
static OpAHodMark        g_opa_hmarks[OPA_HOD_MARK_CAP];
static OpACarriage       g_opa_carriages[64];
static OpADorothTrap     g_opa_dtraps[OPA_DOROTH_TRAP_CAP];
static OpAHighlandRound  g_opa_hl_rounds[OPA_HL_ROUND_CAP];
static OpAHighlandStrike g_opa_hl_strikes[OPA_HL_STRIKE_CAP];
static OpADminonBurst    g_opa_dm_bursts[OPA_DMINON_BURST_CAP];

/* Common range grids */
static const int32_t OPA_GRID_X1[26] = {
     2, 0,  1,-1,  1, 0,  1, 1,
     0,-2,  0,-1,  0, 0,  0, 1,  0, 2,
    -1,-1, -1, 0, -1, 1, -2, 0
};
static const int32_t OPA_GRID_X2[42] = {
     2,-1,  2, 0,  2, 1,
     1,-2,  1,-1,  1, 0,  1, 1,  1, 2,
     0,-2,  0,-1,  0, 0,  0, 1,  0, 2,
    -1,-2, -1,-1, -1, 0, -1, 1, -1, 2,
    -2,-1, -2, 0, -2, 1
};
static const int32_t OPA_GRID_X3[50] = {
     3, 0,  2,-1,  2, 0,  2, 1,
     1,-2,  1,-1,  1, 0,  1, 1,  1, 2,
     0,-3,  0,-2,  0,-1,  0, 0,  0, 1,  0, 2,  0, 3,
    -1,-2, -1,-1, -1, 0, -1, 1, -1, 2,
    -2,-1, -2, 0, -2, 1, -3, 0
};
static const int32_t OPA_GRID_X4[18] = {
     1,-1,  1, 0,  1, 1,
     0,-1,  0, 0,  0, 1,
    -1,-1, -1, 0, -1, 1
};
static const int32_t OPA_GRID_X6[18] = {
     2, 0,  1, 0,  0,-2,  0,-1,  0, 0,  0, 1,  0, 2, -1, 0, -2, 0
};
static const int32_t OPA_GRID_R3_1[20] = {
     1, 0,  1, 1,  1, 2,
     0, 0,  0, 1,  0, 2,  0, 3,
    -1, 0, -1, 1, -1, 2
};
static const int32_t OPA_GRID_R3_3[24] = {
     1, 0,  1, 1,  1, 2,  1, 3,
     0, 0,  0, 1,  0, 2,  0, 3,
    -1, 0, -1, 1, -1, 2, -1, 3
};
static const int32_t OPA_GRID_R3_6[18] = {
     1, 0,  1, 1,  1, 2,
     0, 0,  0, 1,  0, 2,
    -1, 0, -1, 1, -1, 2
};
static const int32_t OPA_GRID_R3_9[22] = {
     1, 0,  1, 1,  1, 2,  1, 3,
     0, 0,  0, 1,  0, 2,  0, 3,
    -1, 0, -1, 1, -1, 2
};
static const int32_t OPA_GRID_R3_10[30] = {
     1, 0,  1, 1,  1, 2,  1, 3,  1, 4,
     0, 0,  0, 1,  0, 2,  0, 3,  0, 4,
    -1, 0, -1, 1, -1, 2, -1, 3, -1, 4
};
static const int32_t OPA_GRID_R3_12[16] = {
     1, 0,  1, 1,  0, 0,  0, 1,  0, 2,  0, 3, -1, 0, -1, 1
};
static const int32_t OPA_GRID_R2_5[14] = {
     1, 1,  1, 2,  0, 0,  0, 1,  0, 2, -1, 1, -1, 2
};
static const int32_t OPA_GRID_R4_1[26] = {
     1, 0,  1, 1,  1, 2,  1, 3,
     0, 0,  0, 1,  0, 2,  0, 3,  0, 4,
    -1, 0, -1, 1, -1, 2, -1, 3
};
static const int32_t OPA_GRID_Y3[26] = {
     1,-1,  1, 0,  1, 1,  1, 2,
     0,-1,  0, 0,  0, 1,  0, 2,  0, 3,
    -1,-1, -1, 0, -1, 1, -1, 2
};
static const int32_t OPA_GRID_Y4[38] = {
     2,-1,  2, 0,  2, 1,  2, 2,
     1,-1,  1, 0,  1, 1,  1, 2,  1, 3,
     0,-1,  0, 0,  0, 1,  0, 2,  0, 3,
    -1,-1, -1, 0, -1, 1, -1, 2, -2, 0
};
static const int32_t OPA_GRID_Y10[36] = {
     2,-1,  2, 0,  2, 1,
     1,-1,  1, 0,  1, 1,  1, 2,
     0,-1,  0, 0,  0, 1,  0, 2,
    -1,-1, -1, 0, -1, 1, -1, 2,
    -2,-1, -2, 0, -2, 1
};
static const int32_t OPA_GRID_GDGLOW_S2[28] = {
     2, 0,  2, 1,
     1, 0,  1, 1,  1, 2,
     0, 0,  0, 1,  0, 2,  0, 3,
    -1, 0, -1, 1, -1, 2,
    -2, 0, -2, 1
};
static const int32_t OPA_GRID_HEADB2_S3[10] = {
     1, 1,  0, 0,  0, 1,  0, 2, -1, 1
};
static const int32_t OPA_GRID_HELAGE_S3[6] = {
     0, 0,  0, 1,  0, 2
};
static const int32_t OPA_GRID_BEHIND[4] = { 0, -1, 0, 0 };
static const int32_t OPA_GRID_CHEN2_S3[18] = {
     2, 2,  1, 1,  1, 2,
     0, 0,  0, 1,  0, 2,
    -1, 1, -1, 2, -2, 2
};
static const int32_t OPA_GRID_CLEMNT_S2[10] = { 0, 0,  0, 1,  0, 2,  0, 3,  0, 4 };
static const int32_t OPA_GRID_CLEMNT_S3[8]  = { 0, 0,  0, 1,  0, 2,  0, 3 };
static const int32_t OPA_GRID_DEMETR_S2[16] = {
     1, 1,  1, 2,  0, 0,  0, 1,  0, 2,  0, 3, -1, 1, -1, 2
};
static const int32_t OPA_GRID_ASCLN_S3[36] = {
     2,-1,  2, 0,  2, 1,
     1,-1,  1, 0,  1, 1,  1, 2,
     0,-1,  0, 0,  0, 1,  0, 2,
    -1,-1, -1, 0, -1, 1, -1, 2,
    -2,-1, -2, 0, -2, 1
};
static const int32_t OPA_GRID_HARUKA_S3[46] = {
     2,-1,  2, 0,  2, 1,  2, 2,
     1,-1,  1, 0,  1, 1,  1, 2,  1, 3,
     0,-1,  0, 0,  0, 1,  0, 2,  0, 3,
    -1,-1, -1, 0, -1, 1, -1, 2, -1, 3,
    -2,-1, -2, 0, -2, 1, -2, 2
};
static const int32_t OPA_GRID_AGLNA2_S3[38] = {
     2, 0,  2, 1,  2, 2,
     1, 0,  1, 1,  1, 2,  1, 3,
     0, 0,  0, 1,  0, 2,  0, 3,  0, 4,
    -1, 0, -1, 1, -1, 2, -1, 3,
    -2, 0, -2, 1, -2, 2
};

static inline bool opa_valid_slot(const ShBattle *b, int32_t slot) {
    return b != NULL && slot >= 0 && slot < b->unit_count;
}

static inline bool opa_is_mod(const ShOpKitCtx *ctx, const char *substr) {
    if (!ctx || !ctx->module_id || !ctx->module_id[0] || !substr) return false;
    if (strstr(ctx->module_id, substr) != NULL) return true;
    if (strcmp(substr, "equip_1") == 0) return strstr(ctx->module_id, "uniequip_002_") != NULL;
    if (strcmp(substr, "equip_2") == 0) return strstr(ctx->module_id, "uniequip_003_") != NULL;
    if (strcmp(substr, "equip_3") == 0) return strstr(ctx->module_id, "uniequip_004_") != NULL;
    return false;
}

static inline bool opa_is_synthetic_arena(ShKitRuntime *rt, int32_t slot) {
    const ShOpKitState *st = sh_kit_state(rt, slot);
    return !st || st->chess_id[0] == '\0';
}

/* Read a hidden module-talent blackboard key (stored in talents[2]/talents[3] in board play;
 * only fall back to sh_kit_module_bb in synthetic arenas where mod_bb isn't a traitBb copy). */
static inline double opa_hidden_bb(ShKitRuntime *rt, const ShUnit *u, const char *key, double fallback) {
    if (!u || !key) return fallback;
    double v = sh_kit_talent_bb(u, 2, key, NAN);
    if (!isnan(v)) return v;
    v = sh_kit_talent_bb(u, 3, key, NAN);
    if (!isnan(v)) return v;
    if (opa_is_synthetic_arena(rt, u->slot)) {
        return sh_kit_module_bb(u, key, fallback);
    }
    return fallback;
}

static inline ShSkillRuntime *opa_setup_charges(ShKitRuntime *rt, int32_t slot,
                                                ShSkillTrigger trig, ShSkillSpType sp_type,
                                                double sp_cost, double init_sp, int32_t def_ch,
                                                bool has_atk_override,
                                                ShSkillStartFn on_start, ShSkillEndFn on_end,
                                                ShSkillAttackFn on_atk, void *ud) {
    ShSkillRuntime *sk = sh_kit_setup_skill_charges(rt, slot, trig, sp_type, sp_cost, init_sp,
                                                    def_ch, has_atk_override, on_start, on_end, on_atk, ud);
    if (sk && !opa_is_synthetic_arena(rt, slot)) {
        /* Let sh_opkit_attach_unit set exact rank-4/7 max_charges from skill metadata. */
        sk->max_charges = 1;
    }
    return sk;
}

static void opa_set_trigger_grid(ShSkillRuntime *sk, const int32_t *rel_rc, int32_t count) {
    if (!sk || !rel_rc || count <= 0) return;
    int32_t cnt = count > SH_MAX_RANGE_CELLS ? SH_MAX_RANGE_CELLS : count;
    sk->has_range_override = true;
    sk->range_override_count = cnt;
    for (int32_t i = 0; i < cnt * 2; i++) {
        sk->range_override_rc[i] = (int8_t)rel_rc[i];
    }
}

static inline bool opa_is_mod_stage(const ShOpKitCtx *ctx, const char *substr, int32_t min_stage) {
    return opa_is_mod(ctx, substr) && ctx->module_stage >= min_stage;
}

static OpAUnitAux *opa_aux_get(const ShBattle *b, const ShUnit *u, bool create) {
    if (!b || !u) return NULL;
    int32_t free_idx = -1;
    for (int32_t i = 0; i < OPA_AUX_CAP; i++) {
        if (g_opa_aux[i].in_use) {
            if (g_opa_aux[i].battle == b && g_opa_aux[i].unit_slot == u->slot) {
                if (g_opa_aux[i].unit_id != u->id) {
                    memset(&g_opa_aux[i], 0, sizeof(OpAUnitAux));
                    g_opa_aux[i].in_use = true;
                    g_opa_aux[i].battle = b;
                    g_opa_aux[i].unit_slot = u->slot;
                    g_opa_aux[i].unit_id = u->id;
                }
                return &g_opa_aux[i];
            }
        } else if (free_idx < 0) {
            free_idx = i;
        }
    }
    if (!create) return NULL;
    if (free_idx < 0) free_idx = (u->slot >= 0 ? u->slot : 0) % OPA_AUX_CAP;
    memset(&g_opa_aux[free_idx], 0, sizeof(OpAUnitAux));
    g_opa_aux[free_idx].in_use = true;
    g_opa_aux[free_idx].battle = b;
    g_opa_aux[free_idx].unit_slot = u->slot;
    g_opa_aux[free_idx].unit_id = u->id;
    return &g_opa_aux[free_idx];
}

static uint32_t opa_hook(ShOpKitCtx *ctx, ShHookEvent ev, ShHookFn fn,
                         void *ud, int32_t prio, bool once) {
    if (!ctx || !ctx->bus || !ctx->u) return 0u;
    uint32_t h = sh_hooks_on(ctx->bus, ev, fn, ud, prio, ctx->u->slot, once);
    ShAllyKitData *ad = sh_kit_ally_data(ctx->rt, ctx->u->slot);
    if (ad && h != 0u && ad->hook_count < SH_OPKIT_MAX_HOOKS) {
        ad->hook_handles[ad->hook_count++] = h;
    }
    return h;
}

static int32_t opa_sel_skill(const ShOpKitCtx *ctx, const char *s1,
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

static inline double opa_sp_cost(const ShUnit *u, double def_sp) {
    double v = sh_kit_bb(u, "sp_cost", def_sp);
    return v > 0.0 ? v : def_sp;
}

static inline double opa_init_sp(const ShUnit *u, double def_init) {
    return sh_kit_bb(u, "init_sp", def_init);
}

static inline double opa_dur(const ShUnit *u, double def_dur) {
    double v = sh_kit_bb(u, "duration", def_dur);
    return v > 0.0 ? v : def_dur;
}

static inline int32_t opa_max_charges(const ShUnit *u, int32_t def_ch) {
    int32_t c = (int32_t)floor(sh_kit_bb(u, "max_charge_time", (double)def_ch));
    return c > 1 ? c : def_ch;
}

static inline ShAttackProfile *opa_profile_mut(ShBattle *b, ShUnit *u) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges) return NULL;
    return &b->ally_ranges[u->ally_idx].profile;
}

static inline double opa_base_bat(const ShBattle *b, const ShUnit *u, double fallback) {
    const ShUnitBase *base = sh_unit_base_ro(b, u);
    return (base && base->bat > 0.0) ? base->bat : fallback;
}

static void opa_sort_default(const ShBattle *b, int32_t src_slot, int32_t *slots, int32_t count) {
    if (!b || !slots || count <= 1) return;
    sh_kit_sort_targets(b, src_slot, slots, count, SH_SORT_NEAREST_GOAL);
    int32_t tmp[SH_MAX_ENEMIES];
    int32_t n = count < SH_MAX_ENEMIES ? count : SH_MAX_ENEMIES;
    int32_t w = 0;
    for (int32_t i = 0; i < n; i++) {
        if (b->units[slots[i]].blocked_by == src_slot) tmp[w++] = slots[i];
    }
    for (int32_t i = 0; i < n; i++) {
        if (b->units[slots[i]].blocked_by != src_slot) tmp[w++] = slots[i];
    }
    for (int32_t i = 0; i < n; i++) slots[i] = tmp[i];
}

static int32_t opa_pick_default_targets(const ShBattle *b, int32_t src_slot,
                                        const int32_t *rel_rc, int32_t rel_count,
                                        int32_t n, bool can_hit_fly, bool ground_only,
                                        int32_t *out_slots) {
    if (!b || !out_slots || n <= 0) return 0;
    int32_t pool[SH_MAX_ENEMIES];
    int32_t total = sh_kit_enemies_in_range(b, src_slot, rel_rc, rel_count,
                                            can_hit_fly, ground_only, false,
                                            pool, SH_MAX_ENEMIES);
    /* Include enemies blocked by src when using own attack range (matches acquire_targets) */
    if (!rel_rc && opa_valid_slot(b, src_slot)) {
        const ShUnit *src = &b->units[src_slot];
        if (src->blocking_count > 0 && src->ally_idx >= 0 && b->ally_ranges) {
            const ShAllyRange *ar = &b->ally_ranges[src->ally_idx];
            for (int32_t i = 0; i < src->blocking_count && total < SH_MAX_ENEMIES; i++) {
                int32_t eslot = ar->blocking[i];
                if (!opa_valid_slot(b, eslot)) continue;
                const ShUnit *e = &b->units[eslot];
                if (e->blocked_by != src_slot) continue;
                if (!sh_kit_can_target_enemy(b, src, e, can_hit_fly, ground_only, false)) continue;
                bool dup = false;
                for (int32_t j = 0; j < total; j++) if (pool[j] == eslot) { dup = true; break; }
                if (!dup) pool[total++] = eslot;
            }
        }
    }
    if (total <= 0) return 0;
    opa_sort_default(b, src_slot, pool, total);
    int32_t take = total < n ? total : n;
    for (int32_t i = 0; i < take; i++) out_slots[i] = pool[i];
    return take;
}

static void opa_sort_nearest_src(const ShBattle *b, int32_t src_slot, int32_t *slots, int32_t count) {
    if (!b || !slots || count <= 1 || !opa_valid_slot(b, src_slot)) return;
    opa_sort_default(b, src_slot, slots, count);
    const ShUnit *src = &b->units[src_slot];
    /* Stable insertion sort by (self_blocked, body_dist) preserving default tie-breakers */
    for (int32_t i = 1; i < count; i++) {
        int32_t s = slots[i];
        const ShUnit *u = &b->units[s];
        int32_t ub = (u->blocked_by == src_slot) ? 0 : 1;
        double ud = sh_body_dist(u, src->x, src->y);
        int32_t j = i - 1;
        while (j >= 0) {
            const ShUnit *v = &b->units[slots[j]];
            int32_t vb = (v->blocked_by == src_slot) ? 0 : 1;
            double vd = sh_body_dist(v, src->x, src->y);
            if (vb < ub || (vb == ub && vd <= ud + 1e-12)) break;
            slots[j + 1] = slots[j];
            j--;
        }
        slots[j + 1] = s;
    }
}

static void opa_save_profile(ShBattle *b, ShUnit *u) {
    ShAttackProfile *p = opa_profile_mut(b, u);
    OpAUnitAux *aux = opa_aux_get(b, u, true);
    if (!p || !aux) return;
    if (!aux->has_saved_prof) {
        aux->saved_prof = *p;
        aux->has_saved_prof = true;
    }
}

static void opa_restore_profile(ShBattle *b, ShUnit *u) {
    ShAttackProfile *p = opa_profile_mut(b, u);
    OpAUnitAux *aux = opa_aux_get(b, u, false);
    if (!p || !aux || !aux->has_saved_prof) return;
    *p = aux->saved_prof;
    aux->has_saved_prof = false;
}

static void opa_apply_range(ShBattle *b, ShUnit *u, const int32_t *rel_rc, int32_t count) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges || !rel_rc || count <= 0) return;
    ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    OpAUnitAux *aux = opa_aux_get(b, u, true);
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

static void opa_restore_range(ShBattle *b, ShUnit *u) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges) return;
    OpAUnitAux *aux = opa_aux_get(b, u, false);
    if (!aux || !aux->has_saved_range) return;
    ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    ar->rel_range_count = aux->saved_rel_count;
    int32_t n = aux->saved_rel_count > SH_MAX_RANGE_CELLS ? SH_MAX_RANGE_CELLS : aux->saved_rel_count;
    if (n > 0) memcpy(ar->rel_range_rc, aux->saved_rel_rc, (size_t)(n * 2));
    aux->has_saved_range = false;
    sh_unit_refresh_range(b, u);
}

static void opa_release_blocked(ShBattle *b, ShUnit *u) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges) return;
    ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    for (int32_t i = 0; i < u->blocking_count; i++) {
        int32_t eslot = ar->blocking[i];
        if (opa_valid_slot(b, eslot) && b->units[eslot].blocked_by == u->slot) {
            b->units[eslot].blocked_by = -1;
        }
    }
    u->blocking_count = 0;
    u->block_used = 0;
    b->block_zone_dirty = true;
    b->block_gen++;
}

static bool opa_move_redeploy(ShBattle *b, ShUnit *u, int32_t r, int32_t c, bool clear_sp) {
    if (!b || !u || !sh_kit_unit_up(u)) return false;
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g || !sh_grid_in_rect(g, r, c)) return false;
    int32_t old_k = u->tile_r * SH_COLS + u->tile_c;
    int32_t new_k = r * SH_COLS + c;
    if (new_k != old_k && b->occ[new_k] >= 0 && b->occ[new_k] != u->slot) {
        ShUnit *occ = &b->units[b->occ[new_k]];
        if (occ->alive && occ->deployed) return false;
    }
    opa_release_blocked(b, u);
    if (old_k >= 0 && old_k < SH_TILES && b->occ[old_k] == u->slot) {
        b->occ[old_k] = -1;
    }
    u->tile_r = (int16_t)r;
    u->tile_c = (int16_t)c;
    u->x = (double)c;
    u->y = (double)r;
    u->ground = (g->tiles[new_k].height == SH_HEIGHT_LOW);
    b->occ[new_k] = (int16_t)u->slot;
    u->deploy_seq = ++b->deploy_seq;
    u->aggro_seq = u->deploy_seq;
    u->deployed_at = b->time;
    memset(u->elem, 0, sizeof(u->elem));
    u->burst_pending_mask = 0u;
    b->block_zone_dirty = true;
    b->block_gen++;
    sh_unit_refresh_range(b, u);
    sh_unit_mark_dirty(u);
    if (clear_sp) {
        ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
        ShSkillRuntime *sk = rt ? sh_kit_skill_rt(rt, u->slot) : NULL;
        if (sk) { sk->sp = 0.0; sk->charges = 0; }
    }
    if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_DEPLOY)) {
        ShHookCtx dc;
        sh_hook_ctx_init(&dc);
        dc.unit_slot = u->slot;
        dc.source_slot = u->slot;
        dc.value = 1.0; /* move redeploy flag */
        sh_hooks_emit(b->hooks, b, SH_HOOK_DEPLOY, &dc);
    }
    return true;
}

static inline double opa_hp_ratio(const ShBattle *b, ShUnit *u) {
    if (!b || !u) return 1.0;
    const ShUnitStats *s = sh_unit_stats_fast(b, u);
    return s->max_hp > 0.0 ? (u->hp / s->max_hp) : 1.0;
}

static inline bool opa_unit_can_act(const ShBattle *b, ShUnit *u) {
    if (!b || !u || !sh_kit_unit_up(u)) return false;
    uint64_t fl = sh_unit_stats_fast(b, u)->flags;
    return (fl & (SH_FLAG_STUN | SH_FLAG_FREEZE | SH_FLAG_SLEEP | SH_FLAG_DISARM)) == 0u;
}

static bool opa_has_status(const ShBattle *b, const ShUnit *u, ShStatusId st) {
    if (!b || !u || !b->buff_pool) return false;
    for (int32_t i = 0; i < u->buff_count; i++) {
        if (b->buff_pool[u->buff_ids[i]].status == (uint8_t)st) return true;
    }
    return false;
}

static bool opa_enemy_in_unit_range(const ShBattle *b, const ShUnit *u, const ShUnit *e) {
    if (!b || !u || !e || u->ally_idx < 0 || !b->ally_ranges) return false;
    const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    if (e->hit_area.active) {
        int32_t keys[32];
        int32_t n = sh_body_keys(e, keys, 32);
        for (int32_t i = 0; i < n; i++) {
            int32_t k = keys[i];
            if (k >= 0 && k < SH_TILES && (ar->range_key_bits[k >> 6] & (UINT64_C(1) << (k & 63)))) return true;
        }
        return false;
    }
    int32_t er = (int32_t)llround(e->y), ec = (int32_t)llround(e->x);
    if (!sh_grid_in_bounds(er, ec)) return false;
    int32_t k = er * SH_COLS + ec;
    return (ar->range_key_bits[k >> 6] & (UINT64_C(1) << (k & 63))) != 0u;
}

static int32_t opa_enemies_in_body_radius(const ShBattle *b, int32_t src_slot,
                                          double cx, double cy, double radius,
                                          bool can_hit_fly, bool ground_only,
                                          int32_t *out_slots, int32_t max_out) {
    if (!b || !out_slots || max_out <= 0 || !opa_valid_slot(b, src_slot)) return 0;
    const ShUnit *src = &b->units[src_slot];
    int32_t n = 0;
    for (int32_t i = 0; i < b->enemy_count && n < max_out; i++) {
        int32_t eslot = b->enemy_slots[i];
        ShUnit *e = &b->units[eslot];
        if (!sh_kit_can_target_enemy(b, src, e, can_hit_fly, ground_only, false)) continue;
        if (sh_body_dist(e, cx, cy) <= radius + 1e-9) out_slots[n++] = eslot;
    }
    return n;
}

static bool opa_unit_on_range_bits(const ShUnit *u, const uint64_t *bits) {
    if (!u || !u->alive || u->hidden) return false;
    if (u->side == SH_SIDE_ALLY) {
        if (!sh_grid_in_bounds(u->tile_r, u->tile_c)) return false;
        int32_t k = u->tile_r * SH_COLS + u->tile_c;
        return (bits[k >> 6] & (UINT64_C(1) << (k & 63))) != 0u;
    }
    if (u->hit_area.active) {
        int32_t keys[32];
        int32_t n = sh_body_keys(u, keys, 32);
        for (int32_t i = 0; i < n; i++) {
            int32_t k = keys[i];
            if (k >= 0 && k < SH_TILES && (bits[k >> 6] & (UINT64_C(1) << (k & 63)))) return true;
        }
        return false;
    }
    int32_t r = (int32_t)llround(u->y), c = (int32_t)llround(u->x);
    if (!sh_grid_in_bounds(r, c)) return false;
    int32_t k = r * SH_COLS + c;
    return (bits[k >> 6] & (UINT64_C(1) << (k & 63))) != 0u;
}

static void opa_hold_protect(ShBattle *b, int32_t dst_slot, int32_t src_slot, double dr, double dur) {
    if (!b || !opa_valid_slot(b, dst_slot) || !(dr > 0.0)) return;
    ShUnit *dst = &b->units[dst_slot];
    if (!sh_kit_unit_up(dst)) return;
    double mul = 1.0 - dr;
    if (mul < 0.0) mul = 0.0;
    ShKitBuffSpec sp = {0};
    sp.phys_taken_mul = mul;
    sp.arts_taken_mul = mul;
    sp.value = dr;
    sp.refresh = SH_REFRESH_REPLACE;
    ShBuff bf;
    sh_kit_buff_spec_to_buff(&sp, "status:protect", dur, src_slot, &bf);
    bf.value = dr;
    sh_unit_apply_strongest(b, dst, &bf);
}

static bool opa_ground_enemy_on(const ShBattle *b, int32_t r, int32_t c) {
    if (!b) return false;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        ShUnit *e = &b->units[b->enemy_slots[i]];
        if (!e->alive || e->hidden || sh_unit_is_flying_fast(b, e)) continue;
        if (e->hit_area.active) {
            if (sh_body_on_tile(e, r, c)) return true;
        } else {
            if (fabs(e->x - (double)c) <= 0.5 && fabs(e->y - (double)r) <= 0.5) return true;
        }
    }
    return false;
}

static bool opa_is_resistible_status(ShStatusId st) {
    return st == SH_STATUS_STUN || st == SH_STATUS_FREEZE || st == SH_STATUS_COLD ||
           st == SH_STATUS_SLEEP || st == SH_STATUS_BIND || st == SH_STATUS_SLUGGISH ||
           st == SH_STATUS_SLOW || st == SH_STATUS_SILENCE || st == SH_STATUS_FEAR ||
           st == SH_STATUS_TREMBLE || st == SH_STATUS_LEVITATE || st == SH_STATUS_GROUNDBIND ||
           st == SH_STATUS_ATTRACT;
}

static void opa_weakness_retype(const ShBattle *b, ShUnit *src, ShUnit *tgt, ShHookCtx *hc) {
    if (!b || !src || !tgt || !hc) return;
    if (hc->dmg_type != SH_DMG_PHYS && hc->dmg_type != SH_DMG_ARTS) return;
    const ShUnitStats *ss = sh_unit_stats_fast(b, src);
    const ShUnitStats *ts = sh_unit_stats_fast(b, tgt);
    double amt = hc->amount > 0.0 ? hc->amount : ss->atk;
    double dp = sh_mitigate(amt, SH_DMG_PHYS, ts->def, ts->res,
                            hc->def_ign_flat + ss->def_ignore_flat,
                            hc->def_ign_pct + ss->def_ignore_pct,
                            hc->res_ign_flat + ss->res_ignore_flat,
                            hc->res_ign_pct + ss->res_ignore_pct, 0.0);
    double da = sh_mitigate(amt, SH_DMG_ARTS, ts->def, ts->res,
                            hc->def_ign_flat + ss->def_ignore_flat,
                            hc->def_ign_pct + ss->def_ignore_pct,
                            hc->res_ign_flat + ss->res_ignore_flat,
                            hc->res_ign_pct + ss->res_ignore_pct, 0.0);
    hc->dmg_type = (da > dp + 1e-9) ? SH_DMG_ARTS : SH_DMG_PHYS;
}

static bool opa_is_caster_op(const ShBattle *b, const ShUnit *u) {
    if (!b || !u || u->kind != SH_KIND_OP) return false;
    const ShOpKitState *st = sh_kit_state_unit(u);
    if (st) {
        if (st->subprof == SH_SUBPROF_CHAIN || st->subprof == SH_SUBPROF_DRONE ||
            st->subprof == SH_SUBPROF_MYSTIC) return true;
        if (strstr(st->char_id, "amgoat") || strstr(st->char_id, "cerber") ||
            strstr(st->char_id, "aphris") || strstr(st->char_id, "ebnhlz") ||
            strstr(st->char_id, "gdglow") || strstr(st->char_id, "heyak") ||
            strstr(st->char_id, "ifrit") || strstr(st->char_id, "mostma") ||
            strstr(st->char_id, "dusk") || strstr(st->char_id, "pasngr") ||
            strstr(st->char_id, "lin") || strstr(st->char_id, "logos") ||
            strstr(st->char_id, "nymph") || strstr(st->char_id, "whitw2") ||
            strstr(st->char_id, "blaze2") || strstr(st->char_id, "ccast")) return true;
    }
    const ShAttackProfile *p = sh_unit_profile_ro(b, u);
    return p && p->ranged && p->dmg_type == SH_DMG_ARTS && !p->is_heal;
}

static bool opa_is_sniper_op(const ShBattle *b, const ShUnit *u) {
    if (!b || !u || u->kind != SH_KIND_OP) return false;
    const ShOpKitState *st = sh_kit_state_unit(u);
    if (st) {
        if (st->subprof == SH_SUBPROF_BOOMERANG) return true;
        if (strstr(st->char_id, "angel") || strstr(st->char_id, "ash") ||
            strstr(st->char_id, "bgsnow") || strstr(st->char_id, "chen2") ||
            strstr(st->char_id, "cqbw") || strstr(st->char_id, "wisdel") ||
            strstr(st->char_id, "typhon") || strstr(st->char_id, "ray") ||
            strstr(st->char_id, "narant") || strstr(st->char_id, "lemuen") ||
            strstr(st->char_id, "poca") || strstr(st->char_id, "shwaz") ||
            strstr(st->char_id, "excu") || strstr(st->char_id, "archet") ||
            strstr(st->char_id, "rosmon") || strstr(st->char_id, "fartth") ||
            strstr(st->char_id, "csnipe")) return true;
    }
    const ShAttackProfile *p = sh_unit_profile_ro(b, u);
    return p && p->ranged && p->dmg_type == SH_DMG_PHYS && !p->is_heal;
}

static bool opa_is_student_op(const ShUnit *u) {
    const ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return false;
    return strcmp(st->char_id, "char_196_sunbr") == 0 ||
           strcmp(st->char_id, "char_115_headbr") == 0 ||
           strcmp(st->char_id, "char_194_leto") == 0 ||
           strcmp(st->char_id, "char_405_absin") == 0 ||
           strcmp(st->char_id, "char_195_glassb") == 0 ||
           strcmp(st->char_id, "char_197_poca") == 0 ||
           strcmp(st->char_id, "char_1051_headb2") == 0;
}

static bool opa_is_rhodes_op(const ShUnit *u) {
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

static bool opa_no_operator_beside(const ShBattle *b, const ShUnit *u) {
    if (!b || !u) return true;
    static const int32_t d4[4][2] = {{1,0},{-1,0},{0,1},{0,-1}};
    for (int32_t i = 0; i < 4; i++) {
        int32_t r = u->tile_r + d4[i][0], c = u->tile_c + d4[i][1];
        if (!sh_grid_in_bounds(r, c)) continue;
        int32_t slot = b->occ[r * SH_COLS + c];
        if (slot >= 0 && slot < b->unit_count) {
            const ShUnit *o = &b->units[slot];
            if (o != u && o->alive && o->deployed && o->side == SH_SIDE_ALLY && o->kind == SH_KIND_OP) {
                return false;
            }
        }
    }
    return true;
}

static int32_t opa_pick_front_ally(const ShBattle *b, const ShUnit *u, bool heal_only) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges) return -1;
    const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    int32_t best = -1;
    int32_t best_front = 2;
    double best_dist = 1e9;
    double best_taunt = -1e9;
    int32_t best_aggro = -1;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t aslot = b->ally_slots[i];
        const ShUnit *a = &b->units[aslot];
        if (a == u || !sh_kit_unit_up(a) || a->kind == SH_KIND_DEVICE) continue;
        int32_t k = a->tile_r * SH_COLS + a->tile_c;
        if (k < 0 || k >= SH_TILES || !(ar->range_key_bits[k >> 6] & (UINT64_C(1) << (k & 63)))) continue;
        const ShUnitStats *as = sh_unit_stats_fast(b, (ShUnit *)a);
        if (as->flags & SH_FLAG_ISOLATED) continue;
        if (heal_only && (as->flags & (SH_FLAG_NO_HEAL | SH_FLAG_HEAL_FREE))) continue;
        int32_t dr = a->tile_r - u->tile_r, dc = a->tile_c - u->tile_c;
        int32_t lr = 0, lc = 0;
        sh_to_local(dr, dc, (ShDir)u->dir, &lr, &lc);
        int32_t front = (lr == 0 && lc > 0) ? 0 : 1;
        double dist = sh_hypot((double)dr, (double)dc);
        double taunt = as->taunt;
        int32_t aggro = a->aggro_seq > 0 ? a->aggro_seq : a->deploy_seq;
        bool better = (best < 0) ||
                      (front < best_front) ||
                      (front == best_front && dist < best_dist - 1e-9) ||
                      (front == best_front && fabs(dist - best_dist) <= 1e-9 && taunt > best_taunt + 1e-9) ||
                      (front == best_front && fabs(dist - best_dist) <= 1e-9 && fabs(taunt - best_taunt) <= 1e-9 && aggro > best_aggro);
        if (better) {
            best = aslot;
            best_front = front;
            best_dist = dist;
            best_taunt = taunt;
            best_aggro = aggro;
        }
    }
    return best;
}

/* =========================================================================
 * 1. char_1015_aglna2 — Angelina Alter (op-aglna2.js)
 *    Skywalker Specialist: liftoff/ground toggle, T1 weight-based arts +
 *    airborne weightless aura, T2 airborne ops ATK/block regen aura,
 *    S1 deploy liftoff, S2 chant + glide levitate/groundbind sweep,
 *    S3 ammo air-shelter + air slow + flyer flight teleport w/ marker.
 * ========================================================================= */

static bool aglna2_t2_filter(const ShBattle *b, const ShUnit *src, const ShUnit *tgt, void *uctx) {
    (void)src; (void)uctx;
    if (!b || !tgt || tgt->kind != SH_KIND_OP) return false;
    return (sh_unit_stats_fast(b, (ShUnit *)tgt)->flags & SH_FLAG_LIFTOFF) != 0u;
}

static bool aglna2_t2_mods(const ShBattle *b, const ShUnit *src, const ShUnit *tgt,
                           ShKitBuffSpec *out, void *uctx) {
    (void)b; (void)uctx;
    double atk = sh_kit_talent_bb(src, 1, "atk", 0.18);
    double regen = sh_kit_talent_bb(src, 1, "hp_recovery_per_sec_by_max_hp_ratio", 0.10);
    out->atk_pct = atk;
    out->value = atk;
    if (regen > 0.0 && tgt->blocking_count > 0) out->hp_regen_ratio = regen;
    return atk > 0.0 || out->hp_regen_ratio > 0.0;
}

static void aglna2_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_release_blocked(b, u);
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) p->max_targets = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "attack@max_target", 2.0)));
    opa_apply_range(b, u, OPA_GRID_R3_6, 9);
}

static void aglna2_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    opa_restore_profile(b, u);
    opa_restore_range(b, u);
    opa_release_blocked(b, u);
}

static void aglna2_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_release_blocked(b, u);
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) {
        p->dmg_type = SH_DMG_ARTS;
        p->max_targets = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "attack@max_target", 3.0)));
    }
    opa_apply_range(b, u, OPA_GRID_R3_10, 15);
    double chant = sh_kit_bb(u, "chant_duration", 2.5);
    if (chant > 0.0) {
        ShKitBuffSpec ch = {0};
        ch.flags = SH_FLAG_DISARM | SH_FLAG_INVULNERABLE;
        sh_kit_add_timed_buff(b, u->slot, u->slot, "aglna2:chant", chant, &ch);
    }
    /* Directional sweep along fwd: length 4.0, half-width 1.5, half-thick 0.65 */
    int32_t fr = 0, fc = 0;
    sh_dir_vec((ShDir)u->dir, &fr, &fc);
    double lev = sh_kit_bb(u, "buff_duration_levitate", 4.0);
    double gb  = sh_kit_bb(u, "buff_duration_ground_bound", 6.0);
    for (int32_t i = 0; i < b->enemy_count; i++) {
        ShUnit *e = &b->units[b->enemy_slots[i]];
        if (!sh_kit_can_target_enemy(b, u, e, true, false, false)) continue;
        double dx = e->x - u->x, dy = e->y - u->y;
        double along = dx * (double)fc + dy * (double)fr;
        double side = fabs(dx * (double)fr - dy * (double)fc);
        if (side > 1.5 + 1e-9 || along < -0.65 - 1e-9 || along > 4.65 + 1e-9) continue;
        if (sh_unit_is_flying_fast(b, e)) {
            if (gb > 0.0) sh_kit_apply_status(b, e->slot, u->slot, SH_STATUS_GROUNDBIND, gb, 0.0);
        } else {
            if (lev > 0.0) sh_kit_apply_status(b, e->slot, u->slot, SH_STATUS_LEVITATE, lev, 0.0);
        }
    }
}

static void aglna2_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sh_kit_remove_buff_tag(b, u->slot, "aglna2:chant");
    opa_restore_profile(b, u);
    opa_restore_range(b, u);
    opa_release_blocked(b, u);
}

static void aglna2_drop_marker(ShKitRuntime *rt, ShBattle *b, OpAUnitAux *aux) {
    if (!rt || !b || !aux) return;
    int32_t mslot = aux->ai[4];
    if (opa_valid_slot(b, mslot) && b->units[mslot].alive) {
        sh_token_retreat(&rt->tokens, b, mslot, true);
    }
    aux->ai[4] = -1;
}

static void aglna2_s3_sync_targets(ShBattle *b, ShUnit *u) {
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (!p) return;
    int32_t max_t = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "attack@max_target", 4.0)));
    int32_t max_w = (int32_t)fmax(0.0, floor(sh_kit_bb(u, "attack@max_walk_target", (double)max_t)));
    if (max_w >= max_t) {
        p->max_targets = max_t;
        return;
    }
    int32_t fly_cnt = 0;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        ShUnit *e = &b->units[b->enemy_slots[i]];
        if (!sh_kit_can_target_enemy(b, u, e, true, false, false)) continue;
        if (!sh_unit_is_flying_fast(b, e)) continue;
        if (e->blocked_by == u->slot || opa_enemy_in_unit_range(b, u, e)) {
            fly_cnt++;
            if (max_w + fly_cnt >= max_t) break;
        }
    }
    int32_t eff = max_w + fly_cnt;
    if (eff > max_t) eff = max_t;
    if (eff < 1) eff = 1;
    p->max_targets = eff;
}

static void aglna2_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_release_blocked(b, u);
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) {
        p->max_targets = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "attack@max_target", 4.0)));
        p->dmg_mul = sh_kit_bb(u, "attack@atk_scale", 1.3);
    }
    /* Combine 3-9 + x-4 */
    int32_t comb[64];
    int32_t cn = 0;
    for (int32_t i = 0; i < 11; i++) { comb[cn*2] = OPA_GRID_R3_9[i*2]; comb[cn*2+1] = OPA_GRID_R3_9[i*2+1]; cn++; }
    for (int32_t i = 0; i < 9; i++) {
        int32_t r = OPA_GRID_X4[i*2], c = OPA_GRID_X4[i*2+1];
        bool dup = false;
        for (int32_t j = 0; j < cn; j++) if (comb[j*2] == r && comb[j*2+1] == c) { dup = true; break; }
        if (!dup && cn < 32) { comb[cn*2] = r; comb[cn*2+1] = c; cn++; }
    }
    opa_apply_range(b, u, comb, cn);
    aglna2_s3_sync_targets(b, u);
    OpAUnitAux *aux = opa_aux_get(b, u, true);
    if (aux) {
        aux->ai[1] = u->tile_r; /* home r */
        aux->ai[2] = u->tile_c; /* home c */
        aux->ai[3] = u->dir;    /* home dir */
        aux->ai[4] = -1;        /* marker slot */
        aux->ai[5] = 0;         /* in-flight flag */
        aux->af[0] = 0.0;       /* move check acc */
        aux->af[1] = 0.0;       /* flight arrive time */
    }
}

static bool aglna2_s3_pick_move(ShBattle *b, ShUnit *u, OpAUnitAux *aux, int32_t *out_r, int32_t *out_c) {
    int32_t ext = sh_unit_stats_fast(b, u)->base_range_extend;
    int32_t keys[64];
    int32_t kn = sh_absolute_range_keys(OPA_GRID_R3_9, 11, aux->ai[1], aux->ai[2], (ShDir)aux->ai[3], ext, keys, 64);
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g) return false;
    int32_t block_cap = sh_unit_stats_fast(b, u)->block_cnt;
    int32_t cands[128];
    int32_t cn = 0;
    for (int32_t i = 0; i < b->enemy_count && cn < 128; i++) {
        ShUnit *e = &b->units[b->enemy_slots[i]];
        if (!sh_kit_can_target_enemy(b, u, e, true, false, false)) continue;
        if (!sh_unit_is_flying_fast(b, e) || e->blocked_by >= 0) continue;
        uint64_t ef = sh_unit_stats_fast(b, e)->flags;
        if (ef & (SH_FLAG_UNBLOCKABLE | SH_FLAG_LEVITATE | SH_FLAG_FEAR | SH_FLAG_ATTRACT)) continue;
        if (e->block_weight > block_cap) continue;
        bool in_orig = false;
        for (int32_t k = 0; k < kn; k++) {
            int32_t kr = keys[k] / SH_COLS, kc = keys[k] % SH_COLS;
            if (sh_body_on_tile(e, kr, kc)) { in_orig = true; break; }
        }
        if (in_orig) cands[cn++] = e->slot;
    }
    if (cn <= 0) return false;
    opa_sort_default(b, u->slot, cands, cn);
    for (int32_t ci = 0; ci < cn; ci++) {
        ShUnit *e = &b->units[cands[ci]];
        int32_t er = sh_js_round_i32_fast(e->y), ec = sh_js_round_i32_fast(e->x);
        if (!sh_grid_in_rect(g, er, ec) || (er == u->tile_r && ec == u->tile_c)) continue;
        int32_t ek = er * SH_COLS + ec;
        const ShTile *tl = &g->tiles[ek];
        if (tl->pass == SH_PASS_NONE || tl->special != SH_SPECIAL_NONE) continue;
        bool has_down = false;
        for (int32_t ai = 0; ai < b->ally_count; ai++) {
            const ShUnit *al = &b->units[b->ally_slots[ai]];
            if (!al->alive && al->down_at_home && al->home_r == er && al->home_c == ec) { has_down = true; break; }
        }
        if (has_down) continue;
        int32_t occ = b->occ[ek];
        if (occ >= 0 && occ != aux->ai[4] && b->units[occ].alive) continue;
        *out_r = er;
        *out_c = ec;
        return true;
    }
    return false;
}

static void aglna2_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    OpAUnitAux *aux = opa_aux_get(b, u, false);
    if (!rt || !aux || !sh_kit_unit_up(u)) return;
    aglna2_s3_sync_targets(b, u);

    double aspd_b = sh_kit_bb(u, "aglna2_s_3[blocked].attack_speed", 25.0);
    double aspd_u = sh_kit_bb(u, "aglna2_s_3[unblocked].attack_speed", 0.0);
    if (aspd_b != 0.0) {
        ShKitBuffSpec sb = {0}; sb.aspd = aspd_b;
        sh_kit_hold_buff(b, u->slot, u->slot, "skill:aglna2:blocked", u->blocking_count > 0, &sb);
    }
    if (aspd_u != 0.0) {
        ShKitBuffSpec su = {0}; su.aspd = aspd_u;
        sh_kit_hold_buff(b, u->slot, u->slot, "skill:aglna2:unblocked", u->blocking_count == 0, &su);
    }

    double slow = -sh_kit_bb(u, "move_speed", -0.35);
    if (slow > 0.0) {
        for (int32_t i = 0; i < b->enemy_count; i++) {
            ShUnit *e = &b->units[b->enemy_slots[i]];
            if (!e->alive || e->hidden || !sh_unit_is_flying_fast(b, e)) continue;
            if (!opa_enemy_in_unit_range(b, u, e)) continue;
            ShKitBuffSpec ms = {0};
            ms.move_mul = fmax(0.0, 1.0 - slow);
            ms.value = slow;
            ShBuff bf;
            sh_kit_buff_spec_to_buff(&ms, "aglna2:airSlow", 0.2, u->slot, &bf);
            bf.value = slow;
            sh_unit_apply_strongest(b, e, &bf);
        }
    }

    /* Complete in-flight S3 movement on arrival (re-picking best flyer target as in JS) */
    if (aux->ai[5] && b->time + 1e-9 >= aux->af[1]) {
        aux->ai[5] = 0;
        sh_kit_remove_buff_tag(b, u->slot, "aglna2:move");
        int32_t er = 0, ec = 0;
        if (aglna2_s3_pick_move(b, u, aux, &er, &ec)) {
            bool home = (er == aux->ai[1] && ec == aux->ai[2]);
            if (home) aglna2_drop_marker(rt, b, aux);
            if (opa_move_redeploy(b, u, er, ec, false)) {
                if (!home && aux->ai[4] < 0) {
                    ShTokenSpec msp;
                    sh_token_spec_init(&msp, SH_TOK_INERT_MARKER);
                    snprintf(msp.token_id, sizeof(msp.token_id), "token_10071_aglna2_agairp");
                    msp.untargetable = true;
                    msp.ground = true;
                    msp.base.block_cnt = 0.0;
                    msp.profile.no_attack = true;
                    aux->ai[4] = sh_kit_spawn_token(rt, u->slot, "token_10071_aglna2_agairp",
                                                    aux->ai[1], aux->ai[2], (ShDir)aux->ai[3], &msp);
                    if (opa_valid_slot(b, aux->ai[4])) {
                        ShKitBuffSpec mf = {0};
                        mf.flags = SH_FLAG_INVULNERABLE | SH_FLAG_UNTARGETABLE | SH_FLAG_ISOLATED | SH_FLAG_NO_BLOCK | SH_FLAG_NO_HEAL;
                        mf.persist = true;
                        sh_kit_add_buff(b, aux->ai[4], u->slot, "trait:aglna2:marker", &mf);
                    }
                }
            }
        }
    }

    /* Fly to an unblocked blockable flyer in original 3-9 every 0.1s while blocking nothing */
    aux->af[0] += dt;
    if (aux->af[0] >= 0.1 - 1e-9 && !aux->ai[5] && u->blocking_count == 0 && opa_unit_can_act(b, u)) {
        aux->af[0] = 0.0;
        int32_t er = 0, ec = 0;
        if (aglna2_s3_pick_move(b, u, aux, &er, &ec)) {
            double dur = sh_hypot((double)(er - u->tile_r), (double)(ec - u->tile_c)) / 2.0;
            aux->ai[5] = 1;
            aux->af[1] = b->time + dur;
            opa_release_blocked(b, u);
            ShKitBuffSpec mv = {0};
            mv.flags = SH_FLAG_DISARM | SH_FLAG_INVULNERABLE | SH_FLAG_NO_HEAL | SH_FLAG_NO_BLOCK;
            sh_kit_add_timed_buff(b, u->slot, u->slot, "aglna2:move", dur + 1.0, &mv);
        }
    }
}

static void aglna2_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    OpAUnitAux *aux = opa_aux_get(b, u, false);
    sh_kit_remove_buff_tag(b, u->slot, "skill:aglna2:blocked");
    sh_kit_remove_buff_tag(b, u->slot, "skill:aglna2:unblocked");
    sh_kit_remove_buff_tag(b, u->slot, "aglna2:move");
    if (aux) {
        aux->ai[5] = 0;
        aglna2_drop_marker(rt, b, aux);
        if (reason != SH_SK_END_DEATH && sh_kit_unit_up(u) &&
            (u->tile_r != aux->ai[1] || u->tile_c != aux->ai[2])) {
            opa_move_redeploy(b, u, aux->ai[1], aux->ai[2], false);
        }
    }
    opa_restore_profile(b, u);
    opa_restore_range(b, u);
    opa_release_blocked(b, u);
}

static void aglna2_fire_t1_extra(ShBattle *b, ShUnit *u, ShUnit *e) {
    if (!b || !u || !e || !sh_kit_unit_up(u)) return;
    if (e->side != SH_SIDE_ENEMY || !e->alive || e->hp <= 0.0) return;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || (st->flags & (SH_KIT_ST_FLAG_USER_BASE << 2))) return;
    double mass_lim = sh_kit_talent_bb(u, 0, "mass_level", 3.0);
    double hi = sh_kit_talent_bb(u, 0, "atk_scale_hi", 0.45);
    double lo = sh_kit_talent_bb(u, 0, "atk_scale_lo", 0.30);
    double sc = sh_unit_stats_fast(b, e)->mass_level <= mass_lim ? hi : lo;
    if (sc > 0.0) {
        st->flags |= (SH_KIT_ST_FLAG_USER_BASE << 2);
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
        o.is_talent = true;
        sh_kit_deal_damage(b, u->slot, e->slot, &o);
        st->flags &= ~(SH_KIT_ST_FLAG_USER_BASE << 2);
    }
}

static void aglna2_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opa_valid_slot(b, slot) || !opa_valid_slot(b, hc->target_slot)) return;
    if (hc->dmg_type == SH_DMG_ELEMENTAL) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || (st->flags & (SH_KIT_ST_FLAG_USER_BASE << 2))) return;
    OpAUnitAux *aux = opa_aux_get(b, u, false);
    if (aux) {
        for (int32_t i = 0; i < aux->id_count; i++) {
            if (aux->ids[i] == hc->target_slot) {
                aux->ids[i] = aux->ids[--aux->id_count];
                break;
            }
        }
    }
    aglna2_fire_t1_extra(b, u, &b->units[hc->target_slot]);
}

static void aglna2_on_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpAUnitAux *aux = opa_aux_get(b, u, false);
    if (!aux || aux->id_count <= 0) return;
    int32_t pending[32];
    int32_t pn = aux->id_count < 32 ? aux->id_count : 32;
    for (int32_t i = 0; i < pn; i++) pending[i] = aux->ids[i];
    aux->id_count = 0;
    for (int32_t i = 0; i < pn; i++) {
        if (opa_valid_slot(b, pending[i])) {
            aglna2_fire_t1_extra(b, u, &b->units[pending[i]]);
        }
    }
}

static void aglna2_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || hc->value > 0.5 || !opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (st && st->i[0] == 1 && rt && sh_kit_unit_up(u)) {
        ShSkillRuntime *sk = sh_kit_skill_rt(rt, slot);
        if (sk && !sk->active) sh_skill_rt_cast(sk, b, u);
    }
}

static void aglna2_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return;

    /* T1 Weightless aura while airborne (non-stacking across multiple sources; expires naturally when uncovered) */
    bool airborne = sh_kit_unit_up(u) && ((sh_unit_stats_fast(b, u)->flags & SH_FLAG_LIFTOFF) != 0u);
    if (!airborne) return;
    uint32_t wkh = sh_key_hash("aglna2:weightless");
    for (int32_t i = 0; i < b->enemy_count; i++) {
        ShUnit *e = &b->units[b->enemy_slots[i]];
        if (!e->alive || !sh_kit_can_target_enemy(b, u, e, true, false, false) ||
            !opa_enemy_in_unit_range(b, u, e)) continue;
        int32_t bi = sh_unit_find_buff(b, e, wkh);
        if (bi < 0) {
            ShKitBuffSpec ws = {0};
            ws.mass_flat = -1.0;
            sh_kit_add_timed_buff(b, e->slot, slot, "aglna2:weightless", SH_KIT_PROTECT_TICK_HOLD, &ws);
        } else {
            int16_t bid = e->buff_ids[bi];
            if (bid >= 0 && bid < b->buff_pool_cap && b->buff_pool[bid].time_left < SH_KIT_PROTECT_TICK_HOLD) {
                b->buff_pool[bid].time_left = SH_KIT_PROTECT_TICK_HOLD;
            }
        }
    }
}

static void aglna2_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShOpKitState *st = sh_kit_state_unit(u);
    /* Track outgoing hits so dodged or shield-absorbed hits still trigger T1 extra arts in aglna2_on_attack */
    if (hc->source_slot == slot && hc->dmg_type != SH_DMG_ELEMENTAL && !hc->cancel &&
        !(st && (st->flags & (SH_KIT_ST_FLAG_USER_BASE << 2))) &&
        opa_valid_slot(b, hc->target_slot) && b->units[hc->target_slot].side == SH_SIDE_ENEMY) {
        OpAUnitAux *aux = opa_aux_get(b, u, true);
        if (aux && aux->id_count < 32) aux->ids[aux->id_count++] = hc->target_slot;
    }
    /* S3 air shelter vs flying enemy phys/arts */
    if (hc->target_slot == slot && st && st->i[0] == 3 && rt && sh_kit_skill_active(rt, slot) &&
        opa_valid_slot(b, hc->source_slot)) {
        ShUnit *src = &b->units[hc->source_slot];
        if (sh_unit_is_flying_fast(b, src) && (hc->dmg_type == SH_DMG_PHYS || hc->dmg_type == SH_DMG_ARTS)) {
            double dr = sh_kit_bb(u, "damage_resistance", 0.35);
            if (dr > 0.0) hc->mul *= (1.0 - dr);
        }
    }
}

static void aglna2_on_before_status(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->target_slot != slot) return;
    if (!opa_is_resistible_status(hc->status)) return;
    if (sh_kit_has_buff(b, slot, "aglna2:chant") || sh_kit_has_buff(b, slot, "aglna2:move")) hc->cancel = true;
}

static void aglna2_on_death(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    OpAUnitAux *aux = opa_aux_get(b, &b->units[slot], false);
    if (aux) aglna2_drop_marker(rt, b, aux);
}

static bool kit_char_1015_aglna2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opa_sel_skill(ctx, "skchr_aglna2_1", "skchr_aglna2_2", "skchr_aglna2_3", 3);
    ctx->st->i[0] = sel;
    ctx->st->i[3] = u->stat_attacks;
    ctx->st->i[5] = -1;
    sh_kit_remove_buff_tag(b, u->slot, "trait:skywalker");

    /* T2 airborne ally operator aura */
    ShKitAuraCfg ac = {0};
    ac.key = "talent:aglna2:dance";
    ac.target_side = SH_SIDE_ALLY;
    ac.area = SH_AURA_AREA_GLOBAL;
    ac.include_self = true;
    ac.ops_only = true;
    ac.interval = 0.2;
    ac.buff_duration = 0.4;
    ac.strongest_only = true;
    ac.filter_fn = aglna2_t2_filter;
    ac.mods_fn = aglna2_t2_mods;
    sh_kit_register_aura(ctx->rt, u->slot, &ac);

    opa_hook(ctx, SH_HOOK_DEPLOY, aglna2_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_TICK, aglna2_on_tick, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_HIT, aglna2_on_hit, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_DAMAGED, aglna2_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_ATTACK, aglna2_on_attack, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_BEFORE_STATUS, aglna2_on_before_status, (void *)(intptr_t)u->slot, 10, false);
    opa_hook(ctx, SH_HOOK_DEATH, aglna2_on_death, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.50);
        sb.flags = SH_FLAG_LIFTOFF | SH_FLAG_BLOCK_FLY;
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_NEVER, SH_SP_NONE,
            0.0, 0.0, opa_dur(u, 56.0), &sb, aglna2_s1_start, aglna2_s1_end, NULL, NULL);
        if (sk && sh_kit_unit_up(u)) sh_skill_rt_cast(sk, b, u);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.70);
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", -0.3), opa_base_bat(b, u, 1.3), false);
        sb.flags = SH_FLAG_LIFTOFF | SH_FLAG_BLOCK_FLY;
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            opa_sp_cost(u, 30.0), opa_init_sp(u, 15.0), opa_dur(u, 22.0), &sb,
            aglna2_s2_start, aglna2_s2_end, NULL, NULL);
        opa_set_trigger_grid(sk, OPA_GRID_R3_10, 15);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.10);
        sb.flags = SH_FLAG_LIFTOFF | SH_FLAG_BLOCK_FLY;
        int32_t ammo = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "attack@trigger_time", 30.0)));
        ShSkillRuntime *sk = sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            opa_sp_cost(u, 35.0), opa_init_sp(u, 20.0), ammo, &sb,
            aglna2_s3_start, aglna2_s3_end, NULL, NULL);
        opa_set_trigger_grid(sk, OPA_GRID_AGLNA2_S3, 19);
        if (sk) sk->on_tick = aglna2_s3_tick;
    }
    return true;
}

/* =========================================================================
 * 2. char_180_amgoat — Eyjafjalla (op-amgoat.js)
 *    Core Caster: T1 global Caster ATK aura (CCR-X stg2+ carried),
 *    T2 deploy random SP + CCR-Y stg3 ASPD (max if elite in range),
 *    S1 Duet (2nd+ cast boosted), S2 Ignition (charges, RES cut + 1.5 splash
 *    + 2nd hit on main), S3 Volcano (x-3 random multi-target rapid fire).
 * ========================================================================= */

static bool amgoat_caster_filter(const ShBattle *b, const ShUnit *src, const ShUnit *tgt, void *uctx) {
    (void)src; (void)uctx;
    return opa_is_caster_op(b, tgt);
}

static void amgoat_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return;
    if (st->i[1] != u->deploy_seq) { st->i[1] = u->deploy_seq; st->i[2] = 0; }
    st->i[2]++;
    ShKitBuffSpec sp = {0};
    if (st->i[2] >= 2) {
        sp.aspd = sh_kit_bb(u, "amgoat_s_1[b].attack_speed", 40.0);
        sp.atk_pct = sh_kit_bb(u, "amgoat_s_1[b].atk", 0.50);
    } else {
        sp.aspd = sh_kit_bb(u, "amgoat_s_1[a].attack_speed", 40.0);
    }
    sh_kit_add_buff(b, u->slot, u->slot, "skill:amgoat:duet", &sp);
}

static void amgoat_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sh_kit_remove_buff_tag(b, u->slot, "skill:amgoat:duet");
}

static void amgoat_s2_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *no_ammo, void *ud) {
    (void)sk; (void)no_ammo; (void)ud;
    int32_t tgts[2];
    if (opa_pick_default_targets(b, u->slot, NULL, 0, 1, true, false, tgts) <= 0) return;
    ShUnit *main = &b->units[tgts[0]];
    double mr = sh_kit_bb(u, "magic_resistance", -0.25);
    double rdur = sh_kit_bb(u, "duration", 6.0);
    double sc1 = sh_kit_bb(u, "atk_scale", 1.85);
    double sc2 = sh_kit_bb(u, "atk_scale_2", sc1);

    /* Main RES cut first */
    if (mr != 0.0 && rdur > 0.0) {
        ShKitBuffSpec rs = {0};
        rs.res_mul = fmax(0.0, 1.0 + mr);
        rs.value = fabs(mr);
        ShBuff bf;
        sh_kit_buff_spec_to_buff(&rs, "amgoat:ignite", rdur, u->slot, &bf);
        bf.value = fabs(mr);
        sh_unit_apply_strongest(b, main, &bf);
    }
    /* Explosion radius 1.5 around main: main target first, then splash, then 2nd half hit on main */
    ShOpKitState *st = sh_kit_state_unit(u);
    if (main->alive) {
        ShKitDmgOpts om;
        sh_kit_dmg_opts_default(&om, SH_DMG_ARTS, sc1);
        om.is_attack = true;
        om.is_skill = true;
        sh_kit_deal_damage(b, u->slot, main->slot, &om);
    }
    int32_t foes[128];
    int32_t fn = opa_enemies_in_body_radius(b, u->slot, main->x, main->y, 1.5, true, false, foes, 128);
    for (int32_t i = 0; i < fn; i++) {
        if (foes[i] == main->slot || !b->units[foes[i]].alive) continue;
        if (st) st->flags |= (SH_KIT_ST_FLAG_USER_BASE << 1);
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc1);
        o.is_attack = true;
        o.is_skill = true;
        o.is_splash = true;
        sh_kit_deal_damage(b, u->slot, foes[i], &o);
        if (st) st->flags &= ~(SH_KIT_ST_FLAG_USER_BASE << 1);
        if (mr != 0.0 && rdur > 0.0 && b->units[foes[i]].alive) {
            ShKitBuffSpec rs = {0};
            rs.res_mul = fmax(0.0, 1.0 + mr);
            rs.value = fabs(mr);
            ShBuff bf;
            sh_kit_buff_spec_to_buff(&rs, "amgoat:ignite", rdur, u->slot, &bf);
            bf.value = fabs(mr);
            sh_unit_apply_strongest(b, &b->units[foes[i]], &bf);
        }
    }
    /* Second half hit on main */
    if (main->alive && main->hp > 0.0) {
        if (st) st->flags |= (SH_KIT_ST_FLAG_USER_BASE << 1);
        ShKitDmgOpts o2;
        sh_kit_dmg_opts_default(&o2, SH_DMG_ARTS, sc2);
        o2.is_attack = true;
        o2.is_skill = true;
        sh_kit_deal_damage(b, u->slot, main->slot, &o2);
        if (st) st->flags &= ~(SH_KIT_ST_FLAG_USER_BASE << 1);
    }
}

static void amgoat_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) {
        p->max_targets = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "attack@max_target", 6.0)));
    }
    opa_apply_range(b, u, OPA_GRID_X3, 25);
}

static void amgoat_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    opa_restore_profile(b, u);
    opa_restore_range(b, u);
}

static void amgoat_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!rt || !sh_kit_unit_up(u)) return;

    double sp_lo = sh_kit_talent_bb(u, 1, "sp_min", 10.0);
    double sp_hi = sh_kit_talent_bb(u, 1, "sp_max", 20.0);
    double as_lo = sh_kit_talent_bb(u, 1, "attack_speed_min", 0.0);
    double as_hi = sh_kit_talent_bb(u, 1, "attack_speed_max", 0.0);
    bool max_rule = sh_kit_talent_bb(u, 1, "factor", 0.0) > 0.0;
    bool top = false;
    if (max_rule) {
        for (int32_t i = 0; i < b->enemy_count; i++) {
            ShUnit *e = &b->units[b->enemy_slots[i]];
            if (sh_kit_is_elite_or_boss(b, e) && sh_kit_can_target_enemy(b, u, e, true, false, false) &&
                opa_enemy_in_unit_range(b, u, e)) {
                top = true; break;
            }
        }
    }
    if (sp_hi > sp_lo) {
        double sp = top ? (ceil(sp_hi) - 1.0) : floor(sp_lo + sh_rng_next(&b->rng) * (sp_hi - sp_lo));
        if (sp > 0.0) sh_kit_grant_sp(rt, slot, sp, SH_SP_REASON_GRANT);
    }
    if (as_hi > as_lo) {
        double as = top ? (ceil(as_hi) - 1.0) : floor(as_lo + sh_rng_next(&b->rng) * (as_hi - as_lo));
        if (as > 0.0) {
            ShKitBuffSpec bs = {0}; bs.aspd = as;
            sh_kit_add_buff(b, slot, slot, "talent:amgoat:wildfire", &bs);
        }
    }
}

static void amgoat_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opa_valid_slot(b, hc->target_slot)) return;
    if (hc->dmg_type == SH_DMG_ELEMENTAL) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st && (st->flags & (SH_KIT_ST_FLAG_USER_BASE << 1))) return;
    double sp = sh_kit_trait_bb(u, "sp", 0.0);
    if (sp > 0.0 && sh_kit_is_elite_or_boss(b, &b->units[hc->target_slot])) {
        ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
        if (rt) sh_kit_grant_sp(rt, slot, sp, SH_SP_REASON_GRANT);
    }
}

static void amgoat_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    /* Carried T1 aura when CCR-X stage 2+ even if down */
    if (st && (st->flags & (SH_KIT_ST_FLAG_USER_BASE << 0))) {
        double a = sh_kit_talent_bb(u, 0, "atk", 0.24);
        if (a > 0.0) {
            for (int32_t i = 0; i < b->ally_count; i++) {
                ShUnit *al = &b->units[b->ally_slots[i]];
                if (!sh_kit_unit_up(al) || !opa_is_caster_op(b, al)) continue;
                ShKitBuffSpec bs = {0}; bs.atk_pct = a; bs.value = a;
                ShBuff bf;
                sh_kit_buff_spec_to_buff(&bs, "talent:amgoat:casters", 0.6, slot, &bf);
                bf.value = a;
                sh_unit_apply_strongest(b, al, &bf);
            }
        }
    }
}

static bool kit_char_180_amgoat(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opa_sel_skill(ctx, "skchr_amgoat_1", "skchr_amgoat_2", "skchr_amgoat_3", 3);
    ctx->st->i[0] = sel;

    /* Module traits: CCR-X resIgnoreFlat, CCR-Y SP on elite hit */
    double pen = sh_kit_trait_bb(u, "magic_resist_penetrate_fixed", opa_is_mod(ctx, "equip_1") ? 10.0 : 0.0);
    if (pen > 0.0) {
        ShKitBuffSpec sp = {0}; sp.res_ignore_flat = pen; sp.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "trait:amgoat:resIgnore", &sp);
    }

    /* T1 Caster global ATK aura */
    bool carried = opa_is_mod_stage(ctx, "equip_1", 2);
    double t0_atk = sh_kit_talent_bb(u, 0, "atk", carried ? 0.24 : 0.16);
    if (carried) {
        ctx->st->flags |= (SH_KIT_ST_FLAG_USER_BASE << 0);
        opa_hook(ctx, SH_HOOK_TICK, amgoat_on_tick, (void *)(intptr_t)u->slot, 0, false);
    } else if (t0_atk > 0.0) {
        ShKitAuraCfg ac = {0};
        ac.key = "talent:amgoat:casters";
        ac.target_side = SH_SIDE_ALLY;
        ac.area = SH_AURA_AREA_GLOBAL;
        ac.include_self = true;
        ac.ops_only = true;
        ac.interval = 0.5;
        ac.buff_duration = 0.7;
        ac.strongest_only = true;
        ac.spec.atk_pct = t0_atk;
        ac.spec.value = t0_atk;
        ac.filter_fn = amgoat_caster_filter;
        sh_kit_register_aura(ctx->rt, u->slot, &ac);
    }

    opa_hook(ctx, SH_HOOK_DEPLOY, amgoat_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_DAMAGED, amgoat_on_damaged, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opa_sp_cost(u, 35.0), opa_init_sp(u, 15.0), opa_dur(u, 25.0), NULL,
            amgoat_s1_start, amgoat_s1_end, NULL, NULL);
        if (sk) sk->manual = true;
    } else if (sel == 2) {
        opa_setup_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opa_sp_cost(u, 6.0), opa_init_sp(u, 0.0), opa_max_charges(u, 2), true,
            NULL, NULL, amgoat_s2_atk, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.30);
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", -1.1), opa_base_bat(b, u, 1.6), false);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            opa_sp_cost(u, 80.0), opa_init_sp(u, 55.0), opa_dur(u, 15.0), &sb,
            amgoat_s3_start, amgoat_s3_end, NULL, NULL);
        if (sk) {
            sk->manual = true;
            sk->no_range_extend = true;
            opa_set_trigger_grid(sk, OPA_GRID_X3, 25);
        }
    }
    return true;
}

/* =========================================================================
 * 3. char_4229_aphris — Aphris (op-aphris.js)
 *    Blast Caster: dynamic extending/bending beam path via Relays
 *    (token_10070_aphris_pc), T1 relay ATK buff & auto-redeploy,
 *    T2 allied ops on beam RES ignore, S1 toggle keeps relays,
 *    S2 infinite bending beam channel, S3 ammo 3s disarm + relay bonus hits.
 * ========================================================================= */

static int32_t aphris_build_path(ShBattle *b, ShUnit *u, bool beam,
                                 int32_t *out_rc, int32_t *out_relay_pos, int32_t *out_relay_cnt) {
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g) return 0;
    int32_t dr = 0, dc = 0;
    sh_dir_vec((ShDir)u->dir, &dr, &dc);
    int32_t reach = beam ? 64 : 5;
    int32_t r = u->tile_r, c = u->tile_c;
    int32_t n = 0, rcnt = 0;
    bool seen[SH_TILES];
    memset(seen, 0, sizeof(seen));
    int32_t k0 = r * SH_COLS + c;
    if (k0 >= 0 && k0 < SH_TILES) seen[k0] = true;
    out_rc[n*2] = r; out_rc[n*2+1] = c; n++;

    int32_t steps = 0;
    while (steps < reach && n < SH_MAX_RANGE_CELLS) {
        int32_t nr = r + dr, nc = c + dc;
        if (!sh_grid_in_bounds(nr, nc)) break;
        int32_t nk = nr * SH_COLS + nc;
        if (seen[nk]) break;
        seen[nk] = true;
        out_rc[n*2] = nr; out_rc[n*2+1] = nc; n++;
        r = nr; c = nc; steps++;
        int32_t oslot = b->occ[nk];
        if (opa_valid_slot(b, oslot)) {
            ShUnit *o = &b->units[oslot];
            if (o->alive && o->deployed && o != u) {
                if (o->kind == SH_KIND_TOKEN && o->owner_slot == u->slot) {
                    reach += 2;
                    sh_dir_vec((ShDir)o->dir, &dr, &dc);
                    if (out_relay_pos && rcnt < 8) out_relay_pos[rcnt++] = n - 1;
                } else if (beam && o->kind == SH_KIND_OP && o->side == SH_SIDE_ALLY) {
                    sh_dir_vec((ShDir)o->dir, &dr, &dc);
                }
            }
        }
    }
    if (out_relay_cnt) *out_relay_cnt = rcnt;
    return n;
}

static void aphris_refresh_path(ShBattle *b, ShUnit *u) {
    if (!sh_kit_unit_up(u) || u->ally_idx < 0 || !b->ally_ranges) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShOpKitState *st = sh_kit_state_unit(u);
    bool beam = (st && st->i[0] == 2 && rt && sh_kit_skill_active(rt, u->slot));
    int32_t abs_rc[SH_MAX_RANGE_CELLS * 2];
    int32_t rpos[8];
    int32_t rcnt = 0;
    int32_t n = aphris_build_path(b, u, beam, abs_rc, rpos, &rcnt);
    if (n <= 0) return;
    ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    ar->rel_range_count = (int16_t)n;
    for (int32_t i = 0; i < n; i++) {
        int32_t lr = 0, lc = 0;
        sh_to_local(abs_rc[i*2] - u->tile_r, abs_rc[i*2+1] - u->tile_c, (ShDir)u->dir, &lr, &lc);
        ar->rel_range_rc[i*2] = (int8_t)lr;
        ar->rel_range_rc[i*2+1] = (int8_t)lc;
    }
    sh_unit_refresh_range(b, u);
    OpAUnitAux *aux = opa_aux_get(b, u, true);
    if (aux) {
        aux->ai[0] = rcnt;
        for (int32_t i = 0; i < rcnt; i++) aux->ai[1 + i] = rpos[i];
    }
}

static void aphris_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) p->no_attack = true;
    OpAUnitAux *aux = opa_aux_get(b, u, true);
    if (aux) { aux->af[0] = 0.0; aux->af[1] = 0.167; }
    aphris_refresh_path(b, u);
}

static void aphris_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    OpAUnitAux *aux = opa_aux_get(b, u, false);
    if (!aux || !sh_kit_unit_up(u)) return;
    double iv = sh_kit_bb(u, "interval", 0.5);
    if (iv < 0.05) iv = 0.5;
    double sc = sh_kit_bb(u, "atk_scale", 1.25);
    aux->af[0] += dt;
    int32_t guard = 0;
    while (aux->af[0] >= aux->af[1] - 1e-6 && guard++ < 8) {
        aux->af[1] += iv;
        int32_t foes[64];
        int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, 64);
        for (int32_t i = 0; i < fn; i++) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
            o.is_skill = true;
            sh_kit_deal_damage(b, u->slot, foes[i], &o);
        }
    }
}

static void aphris_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    opa_restore_profile(b, u);
    aphris_refresh_path(b, u);
}

static void aphris_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) p->dmg_mul = sh_kit_bb(u, "attack@atk_scale", 1.5);
    double ct = sh_kit_bb(u, "charge_time", 3.0);
    if (ct > 0.0) {
        ShKitBuffSpec ch = {0}; ch.flags = SH_FLAG_DISARM;
        sh_kit_add_timed_buff(b, u->slot, u->slot, "aphris:charge", ct, &ch);
    }
}

static void aphris_s3_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *no_ammo, void *ud) {
    (void)sk; (void)no_ammo; (void)ud;
    OpAUnitAux *aux = opa_aux_get(b, u, false);
    int32_t n_relays = aux ? aux->ai[0] : 0;
    int32_t max_t = (int32_t)floor(sh_kit_bb(u, "attack@max_times", 1.0));
    int32_t n = (max_t >= 0 && n_relays > max_t) ? max_t : n_relays;
    double slow = sh_kit_bb(u, "attack@origin_sluggish", 0.5) + sh_kit_bb(u, "attack@extra_sluggish", 0.5) * (double)n;
    double ex = sh_kit_bb(u, "attack@extra_atk_scale", 0.6);
    int32_t foes[64];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, 64);
    for (int32_t i = 0; i < fn; i++) {
        if (slow > 0.0) sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_SLUGGISH, slow, 0.0);
        for (int32_t k = 0; k < n && ex > 0.0 && b->units[foes[i]].alive; k++) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, ex);
            o.is_skill = true;
            sh_kit_deal_damage(b, u->slot, foes[i], &o);
        }
    }
}

static void aphris_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sh_kit_remove_buff_tag(b, u->slot, "aphris:charge");
    opa_restore_profile(b, u);
}

static void aphris_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!sh_kit_unit_up(u)) return;
    aphris_refresh_path(b, u);

    /* T1 ATK buff while any relay stands */
    bool has_relay = false;
    for (int32_t i = 0; i < b->ally_count; i++) {
        ShUnit *t = &b->units[b->ally_slots[i]];
        if (sh_kit_unit_up(t) && t->kind == SH_KIND_TOKEN && t->owner_slot == slot) { has_relay = true; break; }
    }
    double link_atk = sh_kit_talent_bb(u, 0, "atk", 0.25);
    if (link_atk > 0.0) {
        ShKitBuffSpec lb = {0}; lb.atk_pct = link_atk;
        sh_kit_hold_buff(b, slot, slot, "aphris:link", has_relay, &lb);
    }
}

static bool kit_char_4229_aphris(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opa_sel_skill(ctx, "skchr_aphris_1", "skchr_aphris_2", "skchr_aphris_3", 3);
    ctx->st->i[0] = sel;
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) { p->dmg_type = SH_DMG_ARTS; p->range_aoe = true; p->can_hit_fly = true; }

    /* T2 RES ignore aura on beam path */
    double res_pen = sh_kit_talent_bb(u, 1, "magic_resist_penetrate_fixed", 13.0);
    if (res_pen > 0.0) {
        ShKitAuraCfg ac = {0};
        ac.key = "aphris:sampling";
        ac.target_side = SH_SIDE_ALLY;
        ac.area = SH_AURA_AREA_RANGE;
        ac.include_self = true;
        ac.ops_only = true;
        ac.interval = 0.25;
        ac.buff_duration = 0.45;
        ac.strongest_only = true;
        ac.spec.res_ignore_flat = res_pen;
        ac.spec.value = res_pen;
        sh_kit_register_aura(ctx->rt, u->slot, &ac);
    }

    opa_hook(ctx, SH_HOOK_TICK, aphris_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.55);
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            opa_sp_cost(u, 35.0), opa_init_sp(u, 10.0), 0.0, &sb, NULL, NULL, NULL, NULL);
    } else if (sel == 2) {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opa_sp_cost(u, 25.0), opa_init_sp(u, 10.0), opa_dur(u, 8.0), NULL,
            aphris_s2_start, aphris_s2_end, aphris_s2_tick, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.80);
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", -1.1), opa_base_bat(b, u, 2.9), false);
        int32_t ammo = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "attack@trigger_time", 20.0)));
        sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opa_sp_cost(u, 45.0), opa_init_sp(u, 25.0), ammo, &sb,
            aphris_s3_start, aphris_s3_end, aphris_s3_atk, NULL);
    }
    return true;
}

/* =========================================================================
 * Shared Hit-Rate Miss System (Ascalon S3, Crownslayer T1, Ela S1)
 * ========================================================================= */

static void opa_register_miss_src(const ShBattle *b, OpAMissKind kind, ShUnit *u,
                                  double phys, double arts, double extra) {
    if (!b || !u) return;
    int32_t free_idx = -1;
    for (int32_t i = 0; i < OPA_MISS_SRC_CAP; i++) {
        if (g_opa_miss[i].active) {
            if (g_opa_miss[i].battle == b && g_opa_miss[i].unit_slot == u->slot && g_opa_miss[i].kind == kind) {
                g_opa_miss[i].unit_id = u->id;
                g_opa_miss[i].phys_cut = phys;
                g_opa_miss[i].arts_cut = arts;
                g_opa_miss[i].extra_val = extra;
                return;
            }
        } else if (free_idx < 0) free_idx = i;
    }
    if (free_idx < 0) free_idx = u->slot % OPA_MISS_SRC_CAP;
    g_opa_miss[free_idx].active = true;
    g_opa_miss[free_idx].battle = b;
    g_opa_miss[free_idx].kind = kind;
    g_opa_miss[free_idx].unit_slot = u->slot;
    g_opa_miss[free_idx].unit_id = u->id;
    g_opa_miss[free_idx].phys_cut = phys;
    g_opa_miss[free_idx].arts_cut = arts;
    g_opa_miss[free_idx].extra_val = extra;
}

static void opa_miss_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)ud;
    if (!b || !hc || hc->cancel) return;
    if (!opa_valid_slot(b, hc->source_slot) || !opa_valid_slot(b, hc->target_slot)) return;
    if (hc->dmg_type != SH_DMG_PHYS && hc->dmg_type != SH_DMG_ARTS) return;
    ShUnit *e = &b->units[hc->source_slot];
    if (e->side != SH_SIDE_ENEMY) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    bool flying = sh_unit_is_flying_fast(b, e);

    /* Ascalon S3 hit-rate cut (ground enemies in S3 range) */
    double cut_ascln = 0.0;
    if (!flying) {
        for (int32_t i = 0; i < OPA_MISS_SRC_CAP; i++) {
            const OpAMissSrc *s = &g_opa_miss[i];
            if (!s->active || s->battle != b || s->kind != OPA_MISS_ASCLN) continue;
            if (!opa_valid_slot(b, s->unit_slot)) continue;
            ShUnit *u = &b->units[s->unit_slot];
            if (u->id != s->unit_id || !sh_kit_unit_up(u) || !rt || !sh_kit_skill_active(rt, u->slot)) continue;
            if (!opa_enemy_in_unit_range(b, u, e)) continue;
            double v = (hc->dmg_type == SH_DMG_ARTS) ? s->arts_cut : s->phys_cut;
            if (v > cut_ascln) cut_ascln = v;
        }
        if (cut_ascln > 0.0 && sh_rng_next(&b->rng) < fmin(1.0, cut_ascln)) {
            hc->cancel = true;
            hc->stop_propagation = true;
            /* Ascalon heals if she was the target */
            for (int32_t i = 0; i < OPA_MISS_SRC_CAP; i++) {
                const OpAMissSrc *s = &g_opa_miss[i];
                if (s->active && s->battle == b && s->kind == OPA_MISS_ASCLN &&
                    s->unit_slot == hc->target_slot && s->extra_val > 0.0) {
                    ShUnit *t = &b->units[hc->target_slot];
                    if (sh_kit_unit_up(t) && rt && sh_kit_skill_active(rt, t->slot)) {
                        sh_kit_heal(b, t->slot, t->slot, sh_unit_stats_fast(b, t)->max_hp * s->extra_val, false, 0.0, false);
                    }
                }
            }
            return;
        }
    }

    /* Crownslayer T1 smoke hit-rate cut (ground enemies in x-4 or S3 x-1) */
    double cut_crosly = 0.0;
    if (!flying) {
        for (int32_t i = 0; i < OPA_MISS_SRC_CAP; i++) {
            const OpAMissSrc *s = &g_opa_miss[i];
            if (!s->active || s->battle != b || s->kind != OPA_MISS_CROSLY) continue;
            if (!opa_valid_slot(b, s->unit_slot)) continue;
            ShUnit *u = &b->units[s->unit_slot];
            if (u->id != s->unit_id || !sh_kit_unit_up(u) || !rt || !sh_kit_skill_active(rt, u->slot)) continue;
            ShOpKitState *st = sh_kit_state_unit(u);
            double v = (hc->dmg_type == SH_DMG_ARTS) ? s->arts_cut : s->phys_cut;
            if (st && st->i[0] == 2) v *= s->extra_val;
            int32_t keys[32];
            int32_t kn = (st && st->i[0] == 3)
                ? sh_absolute_range_keys(OPA_GRID_X1, 13, u->tile_r, u->tile_c, (ShDir)u->dir, 0, keys, 32)
                : sh_absolute_range_keys(OPA_GRID_X4, 9, u->tile_r, u->tile_c, (ShDir)u->dir, 0, keys, 32);
            uint64_t bits[(SH_TILES + 63) / 64] = {0};
            for (int32_t k = 0; k < kn; k++) if (keys[k] >= 0 && keys[k] < SH_TILES) bits[keys[k] >> 6] |= (UINT64_C(1) << (keys[k] & 63));
            if (opa_unit_on_range_bits(e, bits) && v > cut_crosly) cut_crosly = v;
        }
        if (cut_crosly > 0.0 && sh_rng_next(&b->rng) < fmin(1.0, cut_crosly)) {
            hc->cancel = true;
            hc->stop_propagation = true;
            return;
        }
    }

    /* Ela S1 influence hit-rate cut */
    double cut_ela = 0.0;
    for (int32_t i = 0; i < OPA_INFL_CAP; i++) {
        const OpAInfluence *inf = &g_opa_infl[i];
        if (!inf->active || inf->battle != b || inf->enemy_slot != e->slot || inf->enemy_id != e->id) continue;
        if (inf->until <= b->time + 1e-9) continue;
        double v = (hc->dmg_type == SH_DMG_ARTS) ? inf->arts_cut : inf->phys_cut;
        if (v > cut_ela) cut_ela = v;
    }
    if (cut_ela > 0.0 && sh_rng_next(&b->rng) < fmin(1.0, cut_ela)) {
        hc->cancel = true;
        hc->stop_propagation = true;
    }
}

/* =========================================================================
 * 4. char_4132_ascln — Ascalon (op-ascln.js)
 *    Stalker Specialist: 50%/65% dodge, AMB-X slow aura, T1 Dread stacking
 *    slow + arts DoT (AMB-Y stg3 heal on Dread kill), T2 ASPD + highland bonus,
 *    S1 charges 2-hit, S2 slow + kill Dread spread, S3 y-10 taunt + miss cut + heal.
 * ========================================================================= */

static void ascln_add_dread(ShBattle *b, ShUnit *src, ShUnit *e) {
    if (!b || !src || !e || !e->alive || e->side != SH_SIDE_ENEMY || e->hp <= 0.0) return;
    int32_t max_s = (int32_t)fmax(1.0, floor(sh_kit_talent_bb(src, 0, "max_stack_cnt", 3.0)));
    double ms = fabs(sh_kit_talent_bb(src, 0, "move_speed", -0.18));
    double dur = sh_kit_talent_bb(src, 0, "debuff_duration", 25.0);
    double iv = sh_kit_talent_bb(src, 0, "interval", 1.0);
    double ratio = sh_kit_talent_bb(src, 0, "atk_ratio", 0.10);
    if (!(dur > 0.0)) return;

    int32_t idx = -1, free_idx = -1;
    for (int32_t i = 0; i < OPA_DREAD_CAP; i++) {
        if (g_opa_dread[i].active) {
            if (g_opa_dread[i].battle == b && g_opa_dread[i].src_slot == src->slot &&
                g_opa_dread[i].src_id == src->id && g_opa_dread[i].enemy_slot == e->slot &&
                g_opa_dread[i].enemy_id == e->id) {
                idx = i; break;
            }
        } else if (free_idx < 0) free_idx = i;
    }
    if (idx < 0) {
        idx = free_idx >= 0 ? free_idx : ((src->slot * 7 + e->slot) % OPA_DREAD_CAP);
        memset(&g_opa_dread[idx], 0, sizeof(OpADreadRec));
        g_opa_dread[idx].active = true;
        g_opa_dread[idx].battle = b;
        g_opa_dread[idx].src_slot = src->slot;
        g_opa_dread[idx].src_id = src->id;
        g_opa_dread[idx].enemy_slot = e->slot;
        g_opa_dread[idx].enemy_id = e->id;
    }
    OpADreadRec *dr = &g_opa_dread[idx];
    dr->stacks = dr->stacks < max_s ? dr->stacks + 1 : max_s;
    dr->max_stacks = max_s;
    dr->move_speed = ms;
    dr->atk_ratio = ratio;
    dr->interval = iv > 0.05 ? iv : 1.0;
    dr->until = b->time + dur;

    char key[40];
    snprintf(key, sizeof(key), "ascln:dread#%d", src->id);
    ShKitBuffSpec bs = {0};
    bs.move_mul = fmax(0.0, 1.0 - ms * (double)dr->stacks);
    bs.zero_move_mul = (bs.move_mul <= 0.0);
    sh_kit_add_timed_buff(b, e->slot, src->slot, key, dur, &bs);
}

static void ascln_apply_t2(ShBattle *b, ShUnit *u) {
    double base = sh_kit_talent_bb(u, 1, "attack_speed", 10.0);
    double add  = sh_kit_talent_bb(u, 1, "attack_speed_add", 6.0);
    int32_t cnt = (int32_t)fmax(1.0, floor(sh_kit_talent_bb(u, 1, "cnt", 1.0)));
    int32_t hi = sh_kit_highland_near(b, u);
    double v = base + (hi >= cnt ? add : 0.0);
    if (v != 0.0) {
        ShKitBuffSpec bs = {0}; bs.aspd = v; bs.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "talent:ascln:shadow", &bs);
    }
}

static void ascln_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *no_ammo, void *ud) {
    (void)sk; (void)no_ammo; (void)ud;
    double sc = sh_kit_bb(u, "atk_scale", 1.75);
    int32_t foes[64];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, false, true, false, foes, 64);
    for (int32_t h = 0; h < 2; h++) {
        for (int32_t i = 0; i < fn; i++) {
            if (!b->units[foes[i]].alive) continue;
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
            o.is_attack = true;
            o.is_skill = true;
            sh_kit_deal_damage(b, u->slot, foes[i], &o);
        }
    }
}

static void ascln_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_apply_range(b, u, OPA_GRID_Y10, 18);
}

static void ascln_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    opa_restore_range(b, u);
}

static void ascln_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    double dt = hc ? hc->dt : SH_TICK;

    /* Tick Dread DoTs belonging to this Ascalon */
    for (int32_t i = 0; i < OPA_DREAD_CAP; i++) {
        OpADreadRec *dr = &g_opa_dread[i];
        if (!dr->active || dr->battle != b || dr->src_slot != slot || dr->src_id != u->id) continue;
        if (!sh_kit_unit_up(u) || !opa_valid_slot(b, dr->enemy_slot) ||
            !b->units[dr->enemy_slot].alive || b->units[dr->enemy_slot].id != dr->enemy_id ||
            b->time >= dr->until - 1e-9) {
            dr->active = false;
            continue;
        }
        dr->acc += dt;
        if (dr->acc >= dr->interval - 1e-9) {
            dr->acc -= dr->interval;
            if (dr->atk_ratio > 0.0) {
                ShKitDmgOpts o;
                sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, dr->atk_ratio * (double)dr->stacks);
                o.is_talent = true;
                o.is_dot = true;
                o.bypass_dodge = true;
                o.emit_hooks = false;
                sh_kit_deal_damage(b, slot, dr->enemy_slot, &o);
            }
        }
    }

    /* S2 slow aura */
    if (st && st->i[0] == 2 && rt && sh_kit_skill_active(rt, slot) && sh_kit_unit_up(u)) {
        double ms = fabs(sh_kit_bb(u, "move_speed", -0.35));
        if (ms > 0.0) {
            int32_t foes[64];
            int32_t fn = sh_kit_enemies_in_range(b, slot, NULL, 0, true, false, false, foes, 64);
            for (int32_t i = 0; i < fn; i++) {
                ShKitBuffSpec sb = {0};
                sb.move_mul = fmax(0.0, 1.0 - ms);
                sb.value = ms;
                ShBuff bf;
                sh_kit_buff_spec_to_buff(&sb, "ascln:s2slow", 0.35, slot, &bf);
                bf.value = ms;
                sh_unit_apply_strongest(b, &b->units[foes[i]], &bf);
            }
        }
    }
}

static void ascln_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || hc->dmg_type != SH_DMG_PHYS || !opa_valid_slot(b, hc->target_slot)) return;
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side == SH_SIDE_ENEMY && e->alive) ascln_add_dread(b, &b->units[slot], e);
}

static void ascln_on_death(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    char key[40];
    snprintf(key, sizeof(key), "ascln:dread#%d", u->id);
    if (hc->unit_slot == slot) {
        for (int32_t i = 0; i < OPA_DREAD_CAP; i++) {
            if (g_opa_dread[i].active && g_opa_dread[i].battle == b && g_opa_dread[i].src_slot == slot) {
                if (opa_valid_slot(b, g_opa_dread[i].enemy_slot)) {
                    sh_kit_remove_buff_tag(b, g_opa_dread[i].enemy_slot, key);
                }
                g_opa_dread[i].active = false;
            }
        }
        return;
    }
    if (!sh_kit_unit_up(u) || !opa_valid_slot(b, hc->unit_slot)) return;
    ShUnit *v = &b->units[hc->unit_slot];
    if (v->side != SH_SIDE_ENEMY) return;

    /* AMB-Y stage 3: heal when enemy with Dread is killed */
    double hr = sh_kit_talent_bb(u, 0, "hp_ratio", 0.0);
    if (hr > 0.0 && sh_kit_has_buff(b, v->slot, key)) {
        sh_kit_heal(b, slot, slot, sh_unit_stats_fast(b, u)->max_hp * hr, false, 0.0, false);
    }
    /* S2: ground enemy killed in range spreads Dread within range_radius (1.3) */
    if (st && st->i[0] == 2 && rt && sh_kit_skill_active(rt, slot) &&
        !sh_unit_is_flying_fast(b, v) && opa_enemy_in_unit_range(b, u, v)) {
        double rad = sh_kit_bb(u, "range_radius", 1.3);
        int32_t foes[32];
        int32_t fn = sh_kit_enemies_in_radius(b, slot, v->x, v->y, rad, false, true, false, foes, 32);
        for (int32_t i = 0; i < fn; i++) {
            if (foes[i] != v->slot) ascln_add_dread(b, u, &b->units[foes[i]]);
        }
    }
}

static void ascln_on_dodge(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->target_slot != slot) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (st && st->i[0] == 3 && rt && sh_kit_skill_active(rt, slot) && sh_kit_unit_up(u)) {
        double hr = sh_kit_bb(u, "attack@hp_ratio", 0.05);
        if (hr > 0.0) sh_kit_heal(b, slot, slot, sh_unit_stats_fast(b, u)->max_hp * hr, false, 0.0, false);
    }
}

static void ascln_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (b && hc && hc->unit_slot == slot) ascln_apply_t2(b, &b->units[slot]);
}

static bool kit_char_4132_ascln(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opa_sel_skill(ctx, "skchr_ascln_1", "skchr_ascln_2", "skchr_ascln_3", 2);
    ctx->st->i[0] = sel;
    ctx->st->i[3] = u->stat_attacks;
    ctx->st->i[5] = -1;

    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) { p->all_in_range = true; p->ground_only = true; p->can_hit_fly = false; }

    double dodge = sh_kit_trait_bb(u, "prob", opa_is_mod(ctx, "equip_2") ? 0.65 : 0.50);
    if (dodge > 0.0) {
        ShKitBuffSpec sp = {0}; sp.dodge_phys = dodge; sp.dodge_arts = dodge; sp.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "trait:stalker", &sp);
    }
    ascln_apply_t2(b, u);

    /* AMB-X slow aura */
    double mx = opa_hidden_bb(ctx->rt, u, "move_speed", opa_is_mod(ctx, "equip_1") ? -0.20 : 0.0);
    if (mx < 0.0) {
        ShKitAuraCfg ac = {0};
        ac.key = "ascln:ambx";
        ac.target_side = SH_SIDE_ENEMY;
        ac.area = SH_AURA_AREA_RANGE;
        ac.interval = 0.25;
        ac.buff_duration = 0.45;
        ac.spec.move_mul = fmax(0.0, 1.0 + mx);
        sh_kit_register_aura(ctx->rt, u->slot, &ac);
    }

    opa_hook(ctx, SH_HOOK_TICK, ascln_on_tick, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_DAMAGED, ascln_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_DEATH, ascln_on_death, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_DEPLOY, ascln_on_deploy, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        int32_t ch = opa_is_synthetic_arena(ctx->rt, u->slot) ? opa_max_charges(u, 3) : (ctx->golden ? 3 : 2);
        opa_setup_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opa_sp_cost(u, 6.0), opa_init_sp(u, 0.0), ch, true,
            NULL, NULL, ascln_s1_atk, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.15);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opa_sp_cost(u, 38.0), opa_init_sp(u, 20.0), opa_dur(u, 35.0), &sb,
            NULL, NULL, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.90);
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", -1.5), opa_base_bat(b, u, 3.5), false);
        sb.taunt = sh_kit_bb(u, "taunt_level", 2.0);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            opa_sp_cost(u, 45.0), opa_init_sp(u, 30.0), opa_dur(u, 45.0), &sb,
            ascln_s3_start, ascln_s3_end, NULL, NULL);
        opa_set_trigger_grid(sk, OPA_GRID_ASCLN_S3, 18);
        opa_register_miss_src(b, OPA_MISS_ASCLN, u,
            fabs(sh_kit_bb(u, "attack@damage_hitrate_physical", -0.50)),
            fabs(sh_kit_bb(u, "attack@damage_hitrate_magical", -0.50)),
            sh_kit_bb(u, "attack@hp_ratio", 0.05));
        if (sh_kit_once(ctx->rt, "opa:miss_hook")) {
            opa_hook(ctx, SH_HOOK_HIT, opa_miss_on_hit, NULL, 280, false);
        }
        opa_hook(ctx, SH_HOOK_DODGE, ascln_on_dodge, (void *)(intptr_t)u->slot, 0, false);
    }
    return true;
}

/* =========================================================================
 * 5. char_456_ash — Ash (op-ash.js)
 *    Marksman Sniper: T1 flashbang stun (+ MAR-X stg3 phys dmg mark),
 *    T2 1st deploy SP, MAR-Y ground ASPD, MAR-X fly scale,
 *    S1 toggle 2-hit, S2 ammo 31/30 + flashbang + vs stunned ATK scale,
 *    S3 breach shell (2 uses/deploy, 1.2 path hit+push, 1.5 wall/end blast).
 * ========================================================================= */

static void ash_do_flashbang(ShBattle *b, ShUnit *u) {
    if (!b || !sh_kit_unit_up(u)) return;
    double stun = sh_kit_talent_bb(u, 0, "stun", 4.0);
    double scale = sh_kit_talent_bb(u, 0, "damage_scale", 1.0);
    double keep = sh_kit_talent_bb(u, 0, "scale_duration", 6.0);
    if (!(stun > 0.0) && !(scale > 1.0)) return;
    int32_t tgts[2];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_FLYING_FIRST, 1, true, false, tgts) <= 0) return;
    ShUnit *main = &b->units[tgts[0]];
    int32_t foes[32];
    int32_t fn = sh_kit_enemies_in_radius(b, u->slot, main->x, main->y, 1.0, true, false, false, foes, 32);
    char mkey[40];
    snprintf(mkey, sizeof(mkey), "ash:flash:%d", u->id);
    for (int32_t i = 0; i < fn; i++) {
        if (stun > 0.0) sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_STUN, stun, 0.0);
        if (scale > 1.0 && keep > 0.0 && b->units[foes[i]].alive) {
            ShKitBuffSpec ms = {0};
            sh_kit_add_timed_buff(b, foes[i], u->slot, mkey, keep, &ms);
        }
    }
}

static void ash_flash_sched_cb(ShBattle *b, uint32_t sid, int32_t cnt, void *ud) {
    (void)sid; (void)cnt;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (opa_valid_slot(b, slot)) ash_do_flashbang(b, &b->units[slot]);
}

static void ash_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) p->multi_hit = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "attack@times", 2.0)));
}

static void ash_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    opa_restore_profile(b, u);
}

static void ash_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st && st->i[2] && sk) {
        sk->ammo_left = 30;
        sk->ammo_max = 30;
    }
    if (b->hooks) {
        sh_sched_after(b->hooks, b->time, 0.233, ash_flash_sched_cb, (void *)(intptr_t)u->slot, u->slot, false);
    } else {
        ash_do_flashbang(b, u);
    }
}

static void ash_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)b; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) st->i[2] = (reason == SH_SK_END_AMMO) ? 1 : 0;
}

static void ash_shell_burst(ShBattle *b, OpAShell *sh, double x, double y, bool wall) {
    sh->active = false;
    double sc = wall ? sh->wall_scale : sh->blast_scale;
    int32_t foes[32];
    int32_t fn = sh_kit_enemies_in_radius(b, sh->src_slot, x, y, 1.5, true, false, false, foes, 32);
    for (int32_t i = 0; i < fn; i++) {
        ShUnit *e = &b->units[foes[i]];
        double fmul = (sh->fly_scale != 1.0 && sh_unit_is_flying_fast(b, e)) ? sh->fly_scale : 1.0;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 0.0);
        o.flat_amount = sh->atk * sc * fmul;
        o.is_skill = true;
        sh_kit_deal_damage(b, sh->src_slot, e->slot, &o);
    }
}

static void ash_shell_path_hit(ShBattle *b, OpAShell *sh) {
    int32_t foes[32];
    int32_t fn = sh_kit_enemies_in_radius(b, sh->src_slot, sh->x, sh->y, 1.2, true, false, false, foes, 32);
    for (int32_t i = 0; i < fn; i++) {
        ShUnit *e = &b->units[foes[i]];
        bool seen = false;
        for (int32_t k = 0; k < sh->hit_count; k++) if (sh->hit_ids[k] == e->id) { seen = true; break; }
        if (seen) continue;
        if (sh->hit_count < 16) sh->hit_ids[sh->hit_count++] = e->id;
        double fmul = (sh->fly_scale != 1.0 && sh_unit_is_flying_fast(b, e)) ? sh->fly_scale : 1.0;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 0.0);
        o.flat_amount = sh->atk * sh->path_scale * fmul;
        o.is_skill = true;
        sh_kit_deal_damage(b, sh->src_slot, e->slot, &o);
        if (e->alive && e->hp > 0.0 && sh->force > -3) {
            ShDisplaceOpts dp;
            memset(&dp, 0, sizeof(dp));
            dp.mode = SH_DISPLACE_PUSH;
            dp.strength = sh->force;
            dp.has_dir = true;
            dp.dir_x = sh->dc;
            dp.dir_y = sh->dr;
            sh_displace_unit(b, sh->src_slot, e->slot, &dp);
        }
    }
}

static void ash_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || st->i[3] >= 2) return;
    st->i[3]++;
    int32_t dr = 0, dc = 0;
    sh_dir_vec((ShDir)u->dir, &dr, &dc);
    const ShGrid *g = sh_battle_grid_ro(b);
    int32_t idx = -1;
    for (int32_t i = 0; i < OPA_SHELL_CAP; i++) if (!g_opa_shells[i].active) { idx = i; break; }
    if (idx < 0) idx = 0;
    OpAShell *sh = &g_opa_shells[idx];
    memset(sh, 0, sizeof(*sh));
    sh->active = true;
    sh->battle = b;
    sh->src_slot = u->slot;
    sh->src_id = u->id;
    sh->x = (double)u->tile_c;
    sh->y = (double)u->tile_r;
    sh->dr = (double)dr;
    sh->dc = (double)dc;
    sh->left = 4.0;
    sh->cur_r = u->tile_r;
    sh->cur_c = u->tile_c;
    sh->cur_low = g && sh_grid_in_bounds(u->tile_r, u->tile_c) &&
                  g->tiles[u->tile_r * SH_COLS + u->tile_c].height == SH_HEIGHT_LOW;
    sh->atk = sh_unit_stats_fast(b, u)->atk;
    sh->path_scale = sh_kit_bb(u, "atk_scale", 3.5);
    sh->wall_scale = sh_kit_bb(u, "hitwall_scale", 6.6);
    sh->blast_scale = sh_kit_bb(u, "not_hitwall_scale", 3.3);
    sh->force = (int32_t)llround(sh_kit_bb(u, "force", 2.0));
    sh->fly_scale = sh_kit_trait_bb(u, "atk_scale", 1.0);
    ash_shell_path_hit(b, sh);
}

static void ash_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    double dt = hc ? hc->dt : SH_TICK;
    const ShGrid *g = sh_battle_grid_ro(b);
    for (int32_t i = 0; i < OPA_SHELL_CAP; i++) {
        OpAShell *sh = &g_opa_shells[i];
        if (!sh->active || sh->battle != b || sh->src_slot != slot) continue;
        double step = fmin(10.0 * dt, sh->left);
        sh->x += sh->dc * step;
        sh->y += sh->dr * step;
        sh->left -= step;
        int32_t r = (int32_t)llround(sh->y), c = (int32_t)llround(sh->x);
        if (r != sh->cur_r || c != sh->cur_c) {
            bool off = !g || !sh_grid_in_rect(g, r, c);
            bool now_high = !off && g->tiles[r * SH_COLS + c].height != SH_HEIGHT_LOW;
            if (off || (sh->cur_low && now_high)) {
                double ex = (double)sh->cur_c + sh->dc * 0.5;
                double ey = (double)sh->cur_r + sh->dr * 0.5;
                sh->x = ex; sh->y = ey;
                ash_shell_path_hit(b, sh);
                ash_shell_burst(b, sh, ex, ey, true);
                continue;
            }
            sh->cur_r = r; sh->cur_c = c;
            sh->cur_low = !now_high;
        }
        ash_shell_path_hit(b, sh);
        if (sh->left <= 1e-9) ash_shell_burst(b, sh, sh->x, sh->y, false);
    }
}

static void ash_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || hc->value > 0.5) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!st) return;
    st->i[1]++; /* builds */
    st->i[2] = 0; /* s2Short */
    st->i[3] = 0; /* s3Used */
    if (st->i[1] == 1 && rt) {
        double sp = sh_kit_talent_bb(u, 1, "sp", 20.0);
        if (sp > 0.0) sh_kit_grant_sp(rt, slot, sp, SH_SP_REASON_INIT);
    }
    if (b->hooks) {
        sh_sched_after(b->hooks, b->time, 0.233, ash_flash_sched_cb, (void *)(intptr_t)slot, slot, false);
    }
}

static void ash_on_dmg_calc(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opa_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY) return;
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    /* S2 vs stunned ATK scale */
    if (st && st->i[0] == 2 && rt && sh_kit_skill_active(rt, slot) && opa_has_status(b, e, SH_STATUS_STUN)) {
        double s2s = sh_kit_bb(u, "ash_s_2[atk_scale].atk_scale", 2.5);
        if (s2s > 0.0) hc->amount *= s2s;
    }
    /* MAR-X stage 3 flash mark phys damage mul */
    double dscale = sh_kit_talent_bb(u, 0, "damage_scale", 1.0);
    if (dscale > 1.0 && hc->dmg_type == SH_DMG_PHYS) {
        char mkey[40];
        snprintf(mkey, sizeof(mkey), "ash:flash:%d", u->id);
        if (sh_kit_has_buff(b, e->slot, mkey)) hc->mul *= dscale;
    }
}

static bool kit_char_456_ash(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opa_sel_skill(ctx, "skchr_ash_1", "skchr_ash_2", "skchr_ash_3", 2);
    ctx->st->i[0] = sel;
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) { p->priority = SH_PRIO_FLY; p->can_hit_fly = true; }

    /* MAR-Y ground ASPD */
    double g_aspd = opa_hidden_bb(ctx->rt, u, "attack_speed", opa_is_mod(ctx, "equip_1") ? 8.0 : 0.0);
    if (g_aspd > 0.0) {
        ShTraitModSpec tm = {0};
        tm.kind = SH_TRAIT_MOD_GROUND_ASPD;
        tm.value = g_aspd;
        tm.count = 1;
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }

    opa_hook(ctx, SH_HOOK_DEPLOY, ash_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_DAMAGE_CALCULATE, ash_on_dmg_calc, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_TICK, ash_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.30);
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            opa_sp_cost(u, 49.0), opa_init_sp(u, 0.0), 0.0, &sb,
            ash_s1_start, ash_s1_end, NULL, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", -0.8), opa_base_bat(b, u, 1.0), false);
        sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opa_sp_cost(u, 25.0), opa_init_sp(u, 10.0), 31, &sb,
            ash_s2_start, ash_s2_end, NULL, NULL);
    } else {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_SKILL_RANGE, SH_SP_TIME,
            opa_sp_cost(u, 30.0), opa_init_sp(u, 15.0), false,
            ash_s3_start, NULL, NULL);
    }
    return true;
}

/* =========================================================================
 * 6. char_4055_bgsnow — Pozemka (op-bgsnow.js)
 *    Heavyshooter Sniper: ARC-Y front-line 1.05x + bypass dodge,
 *    T1 Typewriter countdown summon + T2 DEF down aura (stronger adjacent),
 *    S1 toggle crit, S2 charges 3-hit (1 normal + 2 un-dodgeable DoT),
 *    S3 3-1 range rapid fire + front 3 tiles atk_up scale.
 * ========================================================================= */

static bool bgsnow_in_front_line(const ShUnit *u, const ShUnit *e) {
    int32_t er = (int32_t)llround(e->y), ec = (int32_t)llround(e->x);
    int32_t lr = 0, lc = 0;
    sh_to_local(er - u->tile_r, ec - u->tile_c, (ShDir)u->dir, &lr, &lc);
    return lr == 0 && lc >= 0;
}

static bool bgsnow_in_front3(const ShUnit *u, const ShUnit *e) {
    int32_t er = (int32_t)llround(e->y), ec = (int32_t)llround(e->x);
    int32_t lr = 0, lc = 0;
    sh_to_local(er - u->tile_r, ec - u->tile_c, (ShDir)u->dir, &lr, &lc);
    return lr == 0 && lc >= 0 && lc <= 3;
}

static void bgsnow_s2_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *no_ammo, void *ud) {
    (void)sk; (void)no_ammo; (void)ud;
    int32_t tgts[2];
    if (sh_kit_pick_n_targets(b, u->slot, OPA_GRID_R3_1, 10, SH_SORT_NEAREST_GOAL, 1, true, false, tgts) <= 0) return;
    double sc = sh_kit_bb(u, "atk_scale", 1.75);
    /* 1st hit normal phys */
    ShKitDmgOpts o1;
    sh_kit_dmg_opts_default(&o1, SH_DMG_PHYS, sc);
    o1.is_attack = true;
    o1.is_skill = true;
    sh_kit_deal_damage(b, u->slot, tgts[0], &o1);
    /* 2 follow-up un-dodgeable DoT phys hits */
    for (int32_t i = 0; i < 2 && b->units[tgts[0]].alive; i++) {
        ShKitDmgOpts o2;
        sh_kit_dmg_opts_default(&o2, SH_DMG_PHYS, sc);
        o2.is_skill = true;
        o2.is_dot = true;
        o2.bypass_dodge = true;
        sh_kit_deal_damage(b, u->slot, tgts[0], &o2);
    }
}

static void bgsnow_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)b; (void)ud;
    u->atk_cd = 0.0;
}

static void bgsnow_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) p->dmg_mul = sh_kit_bb(u, "atk_scale", 1.50);
    opa_apply_range(b, u, OPA_GRID_R3_1, 10);
}

static void bgsnow_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    opa_restore_profile(b, u);
    opa_restore_range(b, u);
}

static void bgsnow_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opa_valid_slot(b, slot) || !opa_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY) return;

    /* Typewriter hit -> T2 DEF down */
    if (opa_valid_slot(b, hc->source_slot)) {
        ShUnit *src = &b->units[hc->source_slot];
        if (src->kind == SH_KIND_TOKEN && src->owner_slot == slot) {
            double cut1 = fabs(sh_kit_talent_bb(u, 1, "bgsnow_token[def_down]_1.def", -0.20));
            double cut2 = fabs(sh_kit_talent_bb(u, 1, "bgsnow_token[def_down]_2.def", -0.25));
            double dur  = sh_kit_talent_bb(u, 1, "duration", 5.0);
            int32_t dr = abs(src->tile_r - u->tile_r), dc = abs(src->tile_c - u->tile_c);
            bool ring8 = (sh_kit_state_unit(u) && (sh_kit_state_unit(u)->flags & (SH_KIT_ST_FLAG_USER_BASE << 0)));
            bool near = sh_kit_unit_up(u) && (ring8 ? (dr <= 1 && dc <= 1 && (dr + dc > 0)) : (dr + dc == 1));
            sh_kit_apply_status(b, e->slot, src->slot, SH_STATUS_DEF_DOWN, dur, near ? cut2 : cut1);
            return;
        }
    }

    if (hc->source_slot != slot) return;
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);

    /* S1 toggle crit */
    if (st && st->i[0] == 1 && rt && sh_kit_skill_active(rt, slot)) {
        double prob = sh_kit_bb(u, "prob", 0.35);
        double sc = sh_kit_bb(u, "atk_scale", 1.60);
        if (prob > 0.0 && sc != 1.0 && sh_rng_next(&b->rng) < prob) hc->amount *= sc;
    }
    /* S3 front 3 tiles extra scale */
    if (st && st->i[0] == 3 && rt && sh_kit_skill_active(rt, slot)) {
        double sc = sh_kit_bb(u, "atk_scale", 1.50);
        double fsc = sh_kit_bb(u, "bgsnow_s_3[atk_up].atk_scale", 1.80);
        if (sc > 0.0 && fsc != sc && bgsnow_in_front3(u, e)) hc->amount *= (fsc / sc);
    }
    /* ARC-Y front line 1.05x + bypass dodge */
    double front_sc = sh_kit_trait_bb(u, "atk_scale", 1.0);
    if (front_sc > 0.0 && front_sc != 1.0 && bgsnow_in_front_line(u, e)) {
        hc->amount *= front_sc;
    }
}

static bool kit_char_4055_bgsnow(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opa_sel_skill(ctx, "skchr_bgsnow_1", "skchr_bgsnow_2", "skchr_bgsnow_3", 3);
    ctx->st->i[0] = sel;
    if (opa_is_mod_stage(ctx, "equip_1", 2)) ctx->st->flags |= (SH_KIT_ST_FLAG_USER_BASE << 0);

    opa_hook(ctx, SH_HOOK_HIT, bgsnow_on_hit, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.45);
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            opa_sp_cost(u, 15.0), opa_init_sp(u, 0.0), 0.0, &sb, NULL, NULL, NULL, NULL);
    } else if (sel == 2) {
        ShSkillRuntime *sk = opa_setup_charges(ctx->rt, u->slot, SH_TRIG_SKILL_RANGE, SH_SP_TIME,
            opa_sp_cost(u, 12.0), opa_init_sp(u, 0.0), opa_max_charges(u, 2), true,
            bgsnow_s2_start, NULL, bgsnow_s2_atk, NULL);
        opa_set_trigger_grid(sk, OPA_GRID_R3_1, 10);
    } else {
        ShKitBuffSpec sb = {0};
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", -0.6), opa_base_bat(b, u, 1.6), false);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            opa_sp_cost(u, 35.0), opa_init_sp(u, 20.0), opa_dur(u, 20.0), &sb,
            bgsnow_s3_start, bgsnow_s3_end, NULL, NULL);
        opa_set_trigger_grid(sk, OPA_GRID_R3_1, 10);
    }
    return true;
}

/* =========================================================================
 * 7. char_2013_cerber — Ceobe (op-cerber.js)
 *    Core Caster: T1 Shell DEF-scaled bonus arts (CCR-X ramps per hit on same
 *    target), T2 Lonely x-5 ATK+ASPD (CCR-Y checked on deploy),
 *    CCR-X RES ignore, CCR-Y SP on elite hit, S1 unblocked-first bind,
 *    S2 rapid-fire highDef, S3 3-3 phys lowDef silence.
 * ========================================================================= */

static bool cerber_is_lonely(const ShBattle *b, const ShUnit *u) {
    static const int32_t x5[5][2] = {{0,0},{1,0},{-1,0},{0,1},{0,-1}};
    for (int32_t i = 0; i < 5; i++) {
        int32_t r = u->tile_r + x5[i][0], c = u->tile_c + x5[i][1];
        if (!sh_grid_in_bounds(r, c)) continue;
        int32_t oslot = b->occ[r * SH_COLS + c];
        if (opa_valid_slot(b, oslot) && oslot != u->slot) {
            const ShUnit *o = &b->units[oslot];
            if (o->alive && o->deployed && o->side == SH_SIDE_ALLY) return false;
        }
    }
    return true;
}

static void cerber_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *no_ammo, void *ud) {
    (void)sk; (void)no_ammo; (void)ud;
    int32_t tgts[2];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_UNBLOCKED_FIRST, 1, true, false, tgts) <= 0) return;
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sh_kit_bb(u, "atk_scale", 1.90));
    o.is_attack = true;
    o.is_skill = true;
    sh_kit_deal_damage(b, u->slot, tgts[0], &o);
    double dur = sh_kit_bb(u, "duration", 3.0);
    if (dur > 0.0 && b->units[tgts[0]].alive) {
        sh_kit_apply_status(b, tgts[0], u->slot, SH_STATUS_BIND, dur, 0.0);
    }
}

static void cerber_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) p->priority = SH_PRIO_HIGH_DEF;
}

static void cerber_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    opa_restore_profile(b, u);
}

static void cerber_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) { p->dmg_type = SH_DMG_PHYS; p->priority = SH_PRIO_LOW_DEF; }
    opa_apply_range(b, u, OPA_GRID_R3_3, 12);
}

static void cerber_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    opa_restore_profile(b, u);
    opa_restore_range(b, u);
}

static void cerber_shell_proc(ShBattle *b, ShUnit *u, ShUnit *e) {
    if (!b || !u || !e || !e->alive || e->side != SH_SIDE_ENEMY || e->hp <= 0.0) return;
    double base = sh_kit_talent_bb(u, 0, "basic_atk_scale", sh_kit_talent_bb(u, 0, "atk_scale", 0.44));
    double delta = sh_kit_talent_bb(u, 0, "delta_atk_scale", 0.0);
    double top = sh_kit_talent_bb(u, 0, "max_atk_scale", base);
    if (!(base > 0.0)) return;
    ShOpKitState *st = sh_kit_state_unit(u);
    double sc = base;
    if (delta > 0.0 && st) {
        sc = (st->i[2] == e->id) ? fmin(top, st->f[0] + delta) : base;
        st->i[2] = e->id;
        st->f[0] = sc;
    }
    double def = sh_unit_stats_fast(b, e)->def;
    if (def > 0.0) {
        if (st) st->flags |= (SH_KIT_ST_FLAG_USER_BASE << 1);
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 0.0);
        o.flat_amount = def * sc;
        o.is_talent = true;
        sh_kit_deal_damage(b, u->slot, e->slot, &o);
        if (st) st->flags &= ~(SH_KIT_ST_FLAG_USER_BASE << 1);
    }
}

static void cerber_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opa_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY || !e->alive) return;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st && (st->flags & (SH_KIT_ST_FLAG_USER_BASE << 1))) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (st && st->i[0] == 3 && rt && sh_kit_skill_active(rt, slot)) {
        double sil = sh_kit_bb(u, "attack@silence", 5.0);
        if (sil > 0.0) sh_kit_apply_status(b, e->slot, slot, SH_STATUS_SILENCE, sil, 0.0);
    }
}

static void cerber_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opa_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st && (st->flags & (SH_KIT_ST_FLAG_USER_BASE << 1))) return;
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY) return;
    cerber_shell_proc(b, u, e);

    /* CCR-Y SP on elite hit */
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    double sp = sh_kit_trait_bb(u, "sp", 0.0);
    if (sp > 0.0 && rt && sh_kit_is_elite_or_boss(b, e)) {
        sh_kit_grant_sp(rt, slot, sp, SH_SP_REASON_GRANT);
    }
}

static void cerber_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || !sh_kit_unit_up(u)) return;

    /* T2 dynamic lonely check (when not CCR-Y stage 2+) */
    if (st->flags & (SH_KIT_ST_FLAG_USER_BASE << 0)) {
        if (st->i[5] != u->deploy_seq) {
            st->i[5] = u->deploy_seq;
            ShKitBuffSpec lb = {0};
            lb.atk_pct = sh_kit_talent_bb(u, 1, "atk", 0.15);
            lb.aspd = sh_kit_talent_bb(u, 1, "attack_speed", 15.0);
            sh_kit_hold_buff(b, slot, slot, "talent:cerber:lone", cerber_is_lonely(b, u), &lb);
        }
    } else {
        ShKitBuffSpec lb = {0};
        lb.atk_pct = sh_kit_talent_bb(u, 1, "atk", 0.08);
        lb.aspd = sh_kit_talent_bb(u, 1, "attack_speed", 8.0);
        sh_kit_hold_buff(b, slot, slot, "talent:cerber:lone", cerber_is_lonely(b, u), &lb);
    }
}

static void cerber_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return;
    st->i[2] = -1;
    st->f[0] = sh_kit_talent_bb(u, 0, "basic_atk_scale", sh_kit_talent_bb(u, 0, "atk_scale", 0.44));
    if (st->flags & (SH_KIT_ST_FLAG_USER_BASE << 0)) {
        ShKitBuffSpec lb = {0};
        lb.atk_pct = sh_kit_talent_bb(u, 1, "atk", 0.15);
        lb.aspd = sh_kit_talent_bb(u, 1, "attack_speed", 15.0);
        sh_kit_hold_buff(b, slot, slot, "talent:cerber:lone", cerber_is_lonely(b, u), &lb);
    }
}

static bool kit_char_2013_cerber(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opa_sel_skill(ctx, "skchr_cerber_1", "skchr_cerber_2", "skchr_cerber_3", 2);
    ctx->st->i[0] = sel;
    ctx->st->i[2] = -1;
    ctx->st->i[3] = u->stat_attacks;
    ctx->st->i[5] = -1;
    if (opa_is_mod_stage(ctx, "equip_2", 2)) ctx->st->flags |= (SH_KIT_ST_FLAG_USER_BASE << 0);

    double pen = sh_kit_trait_bb(u, "magic_resist_penetrate_fixed", opa_is_mod(ctx, "equip_1") ? 10.0 : 0.0);
    if (pen > 0.0) {
        ShKitBuffSpec sp = {0}; sp.res_ignore_flat = pen; sp.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "trait:cerber:resIgnore", &sp);
    }

    opa_hook(ctx, SH_HOOK_HIT, cerber_on_hit, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_DAMAGED, cerber_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_TICK, cerber_on_tick, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_DEPLOY, cerber_on_deploy, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        int32_t ch = opa_max_charges(u, opa_is_synthetic_arena(ctx->rt, u->slot) ? 2 : 1);
        opa_setup_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opa_sp_cost(u, 11.0), opa_init_sp(u, 0.0), ch, true,
            NULL, NULL, cerber_s1_atk, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", 0.4), opa_base_bat(b, u, 1.6), true);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opa_sp_cost(u, 40.0), opa_init_sp(u, 25.0), opa_dur(u, 36.0), &sb,
            cerber_s2_start, cerber_s2_end, NULL, NULL);
        if (sk) sk->manual = true;
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.10);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            opa_sp_cost(u, 70.0), opa_init_sp(u, 50.0), opa_dur(u, 57.0), &sb,
            cerber_s3_start, cerber_s3_end, NULL, NULL);
        if (sk) sk->manual = true;
        opa_set_trigger_grid(sk, OPA_GRID_R3_3, 12);
    }
    return true;
}

/* =========================================================================
 * 8. char_179_cgbird — Nightingale (op-cgbird.js)
 *    Multi-target Medic: RIN-Y 4 heals, RIN-X expanded range y-3,
 *    T1 range RES aura (+ RIN-X stg2+ healingTakenMul), T2 Phantom cages
 *    (stock cap 3, phys dodge + 3%/s HP drain), S1 Heal Up, S2 charges arts
 *    barrier + RES flat, S3 Sanctuary y-4 range RES mul + arts dodge.
 * ========================================================================= */

static void cgbird_s2_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *no_ammo, void *ud) {
    (void)sk; (void)no_ammo; (void)ud;
    int32_t healed[8];
    int32_t hn = 0;
    const ShAttackProfile *p = sh_unit_profile_ro(b, u);
    int32_t cnt = (p && p->max_targets > 1) ? p->max_targets : 3;
    double atk = sh_unit_stats_fast(b, u)->atk;
    sh_kit_heal_lowest(b, u->slot, 0.0, true, cnt, atk, false, 0.0, false, 1.0, healed, &hn);
    double sh_hp = atk * sh_kit_bb(u, "atk_scale", 0.70);
    double dur = sh_kit_bb(u, "duration", 5.0);
    double res = sh_kit_bb(u, "magic_resistance", 20.0);
    ShOpKitState *st = sh_kit_state_unit(u);
    int32_t seq = st ? ++st->i[2] : 1;
    for (int32_t i = 0; i < hn; i++) {
        char bkey[40];
        snprintf(bkey, sizeof(bkey), "cgbird:barrier#%d:%d", u->id, seq);
        sh_kit_add_shield(b, healed[i], u->slot, bkey, sh_hp, dur, (uint8_t)(1u << SH_DMG_ARTS));
        if (res > 0.0) {
            ShKitBuffSpec rs = {0}; rs.res_flat = res; rs.value = res;
            ShBuff bf;
            sh_kit_buff_spec_to_buff(&rs, "cgbird:barrierRes", dur, u->slot, &bf);
            bf.value = res;
            sh_unit_apply_strongest(b, &b->units[healed[i]], &bf);
        }
    }
}

static void cgbird_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_apply_range(b, u, OPA_GRID_Y4, 19);
}

static void cgbird_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    opa_restore_range(b, u);
}

static void cgbird_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return;
    int32_t cnt = (int32_t)floor(sh_kit_talent_bb(u, 1, "cnt", 2.0));
    st->i[1] += cnt;
    if (st->i[1] > 3) st->i[1] = 3;
}

static bool kit_char_179_cgbird(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opa_sel_skill(ctx, "skcom_heal_up[3]", "skchr_cgbird_2", "skchr_cgbird_3", 3);
    ctx->st->i[0] = sel;
    ctx->st->i[1] = (int32_t)fmin(3.0, floor(sh_kit_talent_bb(u, 1, "cnt", 2.0)));

    ShAttackProfile *p = opa_profile_mut(b, u);
    int32_t heals = (int32_t)floor(opa_hidden_bb(ctx->rt, u, "attack@max_target",
        sh_kit_trait_bb(u, "attack@max_target", opa_is_mod(ctx, "equip_2") ? 4.0 : 3.0)));
    if (heals < 3) heals = 3;
    if (p) { p->is_heal = true; p->dmg_type = SH_DMG_HEAL; p->max_targets = heals; }

    /* RIN-X expanded range y-3 */
    if (opa_is_mod(ctx, "equip_1")) {
        opa_apply_range(b, u, OPA_GRID_Y3, 13);
    }

    /* T1 White Fiend's Protection */
    double res = sh_kit_talent_bb(u, 0, "magic_resistance", 17.0);
    double hs = sh_kit_talent_bb(u, 0, "heal_scale", opa_is_mod_stage(ctx, "equip_1", 2) ? 1.05 : 1.0);
    if (res > 0.0 || hs != 1.0) {
        ShKitAuraCfg ac = {0};
        ac.key = "talent:cgbird:res";
        ac.target_side = SH_SIDE_ALLY;
        ac.area = SH_AURA_AREA_RANGE;
        ac.include_self = true;
        ac.interval = 0.2;
        ac.buff_duration = 0.4;
        ac.strongest_only = true;
        ac.spec.res_flat = res;
        ac.spec.healing_taken_mul = hs;
        ac.spec.value = res + (hs - 1.0) * 100.0;
        sh_kit_register_aura(ctx->rt, u->slot, &ac);
    }

    opa_hook(ctx, SH_HOOK_DEPLOY, cgbird_on_deploy, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.50);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
            opa_sp_cost(u, 30.0), opa_init_sp(u, 15.0), opa_dur(u, 30.0), &sb, NULL, NULL, NULL, NULL);
    } else if (sel == 2) {
        opa_setup_charges(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
            opa_sp_cost(u, 8.0), opa_init_sp(u, 0.0), opa_max_charges(u, 3), true,
            NULL, NULL, cgbird_s2_atk, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.65);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
            opa_sp_cost(u, 120.0), opa_init_sp(u, 100.0), opa_dur(u, 60.0), &sb,
            cgbird_s3_start, cgbird_s3_end, NULL, NULL);
        opa_set_trigger_grid(sk, OPA_GRID_Y4, 19);

        double mr = sh_kit_bb(u, "magic_resistance", 1.05);
        double prob = sh_kit_bb(u, "prob", 0.20);
        if (mr > 0.0 || prob > 0.0) {
            ShKitAuraCfg s3a = {0};
            s3a.key = "skill:cgbird:sanctuary";
            s3a.target_side = SH_SIDE_ALLY;
            s3a.area = SH_AURA_AREA_RANGE;
            s3a.include_self = true;
            s3a.only_while_skill = true;
            s3a.interval = 0.2;
            s3a.buff_duration = 0.4;
            s3a.strongest_only = true;
            s3a.spec.res_mul = 1.0 + mr;
            s3a.spec.dodge_arts = prob;
            s3a.spec.value = mr;
            sh_kit_register_aura(ctx->rt, u->slot, &s3a);
        }
    }
    return true;
}

/* =========================================================================
 * 9. char_010_chen — Ch'en (op-chen.js)
 *    Swordmaster Guard: 2-hit normal, SWO-X skill dmg mul, SWO-Y DEF ignore,
 *    T1 Scolding periodic attack/hit SP global (+ SWO-X stg3 self extra),
 *    T2 ATK/DEF/dodgePhys, S1 single sheath strike + stun, S2 3-12 arts+phys
 *    to air+ground, S3 x-1 10-slash invuln/noBlock + final stun.
 * ========================================================================= */

static const double CHEN_S3_SLASH_AT[10] = {
    0.6, 0.8, 1.0, 1.2, 1.4, 1.6, 1.8, 2.0, 2.2, 2.833
};

static void chen_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *no_ammo, void *ud) {
    (void)sk; (void)no_ammo; (void)ud;
    int32_t tgts[2];
    if (opa_pick_default_targets(b, u->slot, NULL, 0, 1, false, true, tgts) <= 0) return;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) st->flags |= SH_KIT_ST_FLAG_ACTIVE;
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sh_kit_bb(u, "atk_scale", 2.40));
    o.is_attack = true;
    o.is_skill = true;
    sh_kit_deal_damage(b, u->slot, tgts[0], &o);
    if (st) st->flags &= ~SH_KIT_ST_FLAG_ACTIVE;
    double stun = sh_kit_bb(u, "stun", 1.5);
    if (stun > 0.0 && b->units[tgts[0]].alive) sh_kit_apply_status(b, tgts[0], u->slot, SH_STATUS_STUN, stun, 0.0);
}

static void chen_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    int32_t max_t = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "max_target", 7.0)));
    int32_t tgts[32];
    int32_t tn = opa_pick_default_targets(b, u->slot, OPA_GRID_R3_12, 8, max_t > 32 ? 32 : max_t, true, false, tgts);
    double sc = sh_kit_bb(u, "atk_scale", 4.0);
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) st->flags |= SH_KIT_ST_FLAG_ACTIVE;
    for (int32_t i = 0; i < tn; i++) {
        ShKitDmgOpts oa;
        sh_kit_dmg_opts_default(&oa, SH_DMG_ARTS, sc);
        oa.is_skill = true;
        sh_kit_deal_damage(b, u->slot, tgts[i], &oa);
        if (b->units[tgts[i]].alive) {
            ShKitDmgOpts op;
            sh_kit_dmg_opts_default(&op, SH_DMG_PHYS, sc);
            op.is_skill = true;
            sh_kit_deal_damage(b, u->slot, tgts[i], &op);
        }
    }
    if (st) st->flags &= ~SH_KIT_ST_FLAG_ACTIVE;
}

static int32_t chen_s3_pick(ShBattle *b, ShUnit *u, int32_t cur_slot) {
    int32_t foes[128];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, OPA_GRID_X1, 13, false, true, false, foes, 128);
    if (fn <= 0) return -1;
    if (cur_slot >= 0) {
        for (int32_t i = 0; i < fn; i++) if (foes[i] == cur_slot) return cur_slot;
    }
    opa_sort_nearest_src(b, u->slot, foes, fn);
    return foes[0];
}

static void chen_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_release_blocked(b, u);
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) p->no_attack = true;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) { st->f[1] = 0.0; st->i[1] = 0; st->i[2] = -1; st->flags |= SH_KIT_ST_FLAG_ACTIVE; }
}

static void chen_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || !sh_kit_unit_up(u)) return;
    int32_t times = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "times", 10.0)));
    if (times > 10) times = 10;
    st->f[1] += dt;
    if (st->i[1] < times && chen_s3_pick(b, u, st->i[2]) < 0) {
        sh_skill_rt_end(sk, b, u, SH_SK_END_DURATION);
        return;
    }
    double sc = sh_kit_bb(u, "atk_scale", 2.50);
    double stun = sh_kit_bb(u, "stun", 4.0);
    while (st->i[1] < times && st->f[1] + 1e-9 >= CHEN_S3_SLASH_AT[st->i[1]]) {
        int32_t tgt = chen_s3_pick(b, u, st->i[2]);
        if (tgt < 0) { sh_skill_rt_end(sk, b, u, SH_SK_END_DURATION); return; }
        st->i[2] = tgt;
        st->i[1]++;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, tgt, &o);
        if (st->i[1] == times && b->units[tgt].alive && stun > 0.0) {
            sh_kit_apply_status(b, tgt, u->slot, SH_STATUS_STUN, stun, 0.0);
        }
        if (!u->alive || !sk->active) return;
    }
}

static void chen_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    opa_restore_profile(b, u);
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) st->flags &= ~SH_KIT_ST_FLAG_ACTIVE;
}

static void chen_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!st || !rt || !sh_kit_unit_up(u)) return;
    double dt = hc ? hc->dt : SH_TICK;
    double iv = sh_kit_talent_bb(u, 0, "interval", 4.0);
    double sp = sh_kit_talent_bb(u, 0, "sp", 1.0);
    if (iv > 0.0 && sp > 0.0) {
        st->f[0] += dt;
        if (st->f[0] >= iv - 1e-9) {
            st->f[0] -= iv;
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t aslot = b->ally_slots[i];
                ShUnit *a = &b->units[aslot];
                if (!sh_kit_unit_up(a)) continue;
                ShSkillRuntime *ask = sh_kit_skill_rt(rt, aslot);
                if (ask && (ask->sp_type == SH_SP_ATTACK || ask->sp_type == SH_SP_HIT)) {
                    sh_kit_grant_sp(rt, aslot, sp, SH_SP_REASON_GRANT);
                }
            }
            if (st->flags & (SH_KIT_ST_FLAG_USER_BASE << 0)) {
                sh_kit_grant_sp(rt, slot, 1.0, SH_SP_REASON_GRANT);
            }
        }
    }
}

static void chen_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot) return;
    ShUnit *u = &b->units[slot];
    double smul = sh_kit_trait_bb(u, "damage_scale", 1.0);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShOpKitState *st = sh_kit_state_unit(u);
    if (smul != 1.0 && ((st && (st->flags & SH_KIT_ST_FLAG_ACTIVE)) || (rt && sh_kit_skill_active(rt, slot)))) hc->mul *= smul;
}

static void chen_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opa_valid_slot(b, slot)) return;
    ShOpKitState *st = sh_kit_state_unit(&b->units[slot]);
    if (st) st->f[0] = 0.0;
}

static void chen_on_before_status(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->target_slot != slot) return;
    ShOpKitState *st = sh_kit_state_unit(&b->units[slot]);
    if (st && (st->flags & SH_KIT_ST_FLAG_ACTIVE) &&
        (hc->status == SH_STATUS_STUN || hc->status == SH_STATUS_FREEZE)) {
        hc->cancel = true;
    }
}

static bool kit_char_010_chen(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opa_sel_skill(ctx, "skchr_chen_1", "skchr_chen_2", "skchr_chen_3", 2);
    ctx->st->i[0] = sel;
    if (opa_is_mod_stage(ctx, "equip_1", 3)) ctx->st->flags |= (SH_KIT_ST_FLAG_USER_BASE << 0);

    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) { p->multi_hit = 2; p->can_hit_fly = false; p->ground_only = true; }

    /* T2 permanent ATK/DEF/dodgePhys */
    ShKitBuffSpec t2 = {0};
    t2.atk_pct = sh_kit_talent_bb(u, 1, "atk", 0.06);
    t2.def_pct = sh_kit_talent_bb(u, 1, "def", 0.06);
    t2.dodge_phys = sh_kit_talent_bb(u, 1, "prob", 0.13);
    t2.persist = true;
    sh_kit_add_buff(b, u->slot, u->slot, "talent:chen:knife", &t2);

    /* SWO-Y DEF ignore */
    double pen = sh_kit_trait_bb(u, "def_penetrate_fixed", opa_is_mod(ctx, "equip_2") ? 70.0 : 0.0);
    if (pen > 0.0) {
        ShKitBuffSpec ps = {0}; ps.def_ignore_flat = pen; ps.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "trait:chen:pierce", &ps);
    }

    opa_hook(ctx, SH_HOOK_DEPLOY, chen_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_TICK, chen_on_tick, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_HIT, chen_on_hit, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_BEFORE_STATUS, chen_on_before_status, (void *)(intptr_t)u->slot, 10, false);

    if (sel == 1) {
        opa_setup_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            opa_sp_cost(u, 4.0), opa_init_sp(u, 0.0), opa_max_charges(u, 1), true,
            NULL, NULL, chen_s1_atk, NULL);
    } else if (sel == 2) {
        ShSkillRuntime *sk = opa_setup_charges(ctx->rt, u->slot, SH_TRIG_SKILL_RANGE, SH_SP_ATTACK,
            opa_sp_cost(u, 20.0), opa_init_sp(u, 20.0), opa_max_charges(u, 1), false,
            chen_s2_start, NULL, NULL, NULL);
        if (sk) {
            sk->manual = true;
            sk->no_range_extend = true;
            opa_set_trigger_grid(sk, OPA_GRID_R3_12, 8);
        }
    } else {
        ShKitBuffSpec sb = {0};
        sb.flags = SH_FLAG_INVULNERABLE | SH_FLAG_NO_BLOCK;
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_ATTACK,
            opa_sp_cost(u, 30.0), opa_init_sp(u, 0.0), 2.933, &sb,
            chen_s3_start, chen_s3_end, chen_s3_tick, NULL);
        if (sk) {
            sk->manual = true;
            sk->no_range_extend = true;
            opa_set_trigger_grid(sk, OPA_GRID_X1, 13);
        }
    }
    return true;
}

/* =========================================================================
 * 10. char_1013_chen2 — Ch'en the Holungday (op-chen2.js)
 *     Spreadshooter Sniper: all-in-range + front-row 1.5/1.6x,
 *     T1 Spare Shot ammo refund aura, T2 Holiday ASPD (+water terrain bonus,
 *     RPR-Y stg3 turns field into water during skill),
 *     S1 ammo(4) frontScale all, S2 ammo(8/20 charged) + slime,
 *     S3 ammo(32, 2/atk) 2-6 range 2-hit frontScale all + slime.
 * ========================================================================= */

static bool chen2_water_get(const ShBattle *b) {
    for (int32_t i = 0; i < OPA_WATER_CAP; i++) {
        if (g_opa_water[i].active && g_opa_water[i].battle == b) return g_opa_water[i].on;
    }
    return false;
}

static void chen2_water_set(const ShBattle *b, bool on) {
    int32_t free_idx = -1;
    for (int32_t i = 0; i < OPA_WATER_CAP; i++) {
        if (g_opa_water[i].active && g_opa_water[i].battle == b) { g_opa_water[i].on = on; return; }
        if (!g_opa_water[i].active && free_idx < 0) free_idx = i;
    }
    if (free_idx < 0) free_idx = 0;
    g_opa_water[free_idx].active = true;
    g_opa_water[free_idx].battle = b;
    g_opa_water[free_idx].on = on;
}

static void chen2_leave_slime(ShBattle *b, ShUnit *u) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges) return;
    double life = sh_kit_bb(u, "attack@projectile_life_time", 5.0);
    double ms   = sh_kit_bb(u, "attack@move_speed", -0.45);
    double def  = sh_kit_bb(u, "attack@def", -200.0);
    if (!(life > 0.0)) return;
    int32_t idx = -1, free_idx = -1;
    for (int32_t i = 0; i < OPA_SLIME_SRC_CAP; i++) {
        if (g_opa_slime[i].active) {
            if (g_opa_slime[i].battle == b && g_opa_slime[i].src_slot == u->slot) { idx = i; break; }
        } else if (free_idx < 0) free_idx = i;
    }
    if (idx < 0) {
        idx = free_idx >= 0 ? free_idx : (u->slot % OPA_SLIME_SRC_CAP);
        memset(&g_opa_slime[idx], 0, sizeof(OpASlimeSrc));
        g_opa_slime[idx].active = true;
        g_opa_slime[idx].battle = b;
        g_opa_slime[idx].src_slot = u->slot;
        g_opa_slime[idx].src_id = u->id;
    }
    OpASlimeSrc *sl = &g_opa_slime[idx];
    const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    double until = b->time + life;
    for (int32_t k = 0; k < ar->range_key_count; k++) {
        int32_t tk = ar->range_keys[k];
        bool found = false;
        for (int32_t j = 0; j < sl->tile_count; j++) {
            if (sl->tiles[j].key == tk) {
                sl->tiles[j].until = until;
                sl->tiles[j].ms = ms;
                sl->tiles[j].def_flat = def;
                found = true; break;
            }
        }
        if (!found && sl->tile_count < OPA_SLIME_TILE_CAP) {
            sl->tiles[sl->tile_count++] = (OpASlimeTile){ tk, until, ms, def };
        }
    }
}

static void chen2_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) p->dmg_mul = sh_kit_trait_bb(u, "atk_scale", 1.5);
}

static void chen2_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    opa_restore_profile(b, u);
}

static void chen2_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)b; (void)ud;
    if (sk) {
        int32_t ch_ammo = (int32_t)floor(sh_kit_bb(u, "attack@another_trigger_time", 20.0));
        if (sk->max_charges > 1 && sk->charges + 1 >= sk->max_charges && ch_ammo > sk->ammo_left) {
            sh_skill_rt_add_ammo(sk, ch_ammo - sk->ammo_left);
        }
        sk->charges = 0;
        sk->sp = 0.0;
    }
}

static double chen2_best_spare_prob(const ShBattle *b, const ShUnit *u) {
    double best_p = 0.0;
    for (int32_t i = 0; i < OPA_SPARE_CAP; i++) {
        const OpASpareSrc *sp = &g_opa_spare[i];
        if (!sp->active || sp->battle != b || !opa_valid_slot(b, sp->unit_slot)) continue;
        const ShUnit *s = &b->units[sp->unit_slot];
        if (s->id != sp->unit_id || !sh_kit_unit_up(s)) continue;
        double q = (u == s) ? sp->prob_self :
                   (opa_is_sniper_op(b, u) ? sp->prob_sniper :
                    ((!u->ground && u->kind == SH_KIND_OP) ? sp->prob_other : 0.0));
        if (q > best_p) best_p = q;
    }
    return fmin(1.0, best_p);
}

static void chen2_s2_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *no_ammo, void *ud) {
    (void)sk; (void)ud;
    chen2_leave_slime(b, u);
    /* T1 spare shot roll (single roll per attack) */
    double ps = chen2_best_spare_prob(b, u);
    if (no_ammo && ps > 0.0 && sh_rng_next(&b->rng) < ps) *no_ammo = true;
}

static void chen2_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) { p->multi_hit = 2; p->dmg_mul = sh_kit_trait_bb(u, "atk_scale", 1.5); }
    opa_apply_range(b, u, OPA_GRID_CHEN2_S3, 9);
}

static void chen2_s3_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *no_ammo, void *ud) {
    (void)ud;
    chen2_leave_slime(b, u);
    double ps = chen2_best_spare_prob(b, u);
    if (ps > 0.0 && sh_rng_next(&b->rng) < ps) {
        if (no_ammo) *no_ammo = true;
        return;
    }
    /* Spend 2nd bullet (engine spends 1st) */
    if (sk && sk->ammo_left > 1) sk->ammo_left--;
}

static void chen2_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    opa_restore_profile(b, u);
    opa_restore_range(b, u);
}

static void chen2_apply_holiday(ShBattle *b, ShUnit *u) {
    ShOpKitState *st = sh_kit_state_unit(u);
    bool w = chen2_water_get(b);
    bool from_mod = (st && (st->flags & (SH_KIT_ST_FLAG_USER_BASE << 0)));
    double ca = sh_kit_talent_bb(u, 1, "chen2_t_2[common].atk", from_mod ? 0.15 : 0.0);
    double cs = sh_kit_talent_bb(u, 1, "chen2_t_2[common].attack_speed", from_mod ? 12.0 : 8.0);
    double ma = sh_kit_talent_bb(u, 1, "chen2_t_2[map].atk", from_mod ? 0.28 : 0.0);
    double ms = sh_kit_talent_bb(u, 1, "chen2_t_2[map].attack_speed", from_mod ? 20.0 : 4.0);
    ShKitBuffSpec hb = {0};
    hb.atk_pct = w ? (from_mod ? (ma != 0.0 ? ma : ca) : (ca + ma)) : ca;
    hb.aspd = w ? (from_mod ? (ms != 0.0 ? ms : cs) : (cs + ms)) : cs;
    hb.persist = true;
    sh_kit_add_buff(b, u->slot, u->slot, "talent:chen2:holiday", &hb);
}

static void chen2_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    double dt = hc ? hc->dt : SH_TICK;
    chen2_apply_holiday(b, u);

    /* Tick slime tiles */
    for (int32_t i = 0; i < OPA_SLIME_SRC_CAP; i++) {
        OpASlimeSrc *sl = &g_opa_slime[i];
        if (!sl->active || sl->battle != b || sl->src_slot != slot) continue;
        sl->tick_acc += dt;
        if (sl->tick_acc < 0.2 - 1e-9) continue;
        sl->tick_acc = 0.0;
        int32_t w = 0;
        for (int32_t j = 0; j < sl->tile_count; j++) {
            if (sl->tiles[j].until > b->time + 1e-9) sl->tiles[w++] = sl->tiles[j];
        }
        sl->tile_count = w;
        if (w <= 0) continue;
        char skey[40];
        snprintf(skey, sizeof(skey), "chen2:slime#%d", sl->src_id);
        for (int32_t ei = 0; ei < b->enemy_count; ei++) {
            ShUnit *e = &b->units[b->enemy_slots[ei]];
            if (!e->alive || e->hidden || !e->deployed || sh_unit_is_flying_fast(b, e)) continue;
            int32_t er = (int32_t)llround(e->y), ec = (int32_t)llround(e->x);
            if (!sh_grid_in_bounds(er, ec)) continue;
            int32_t ek = er * SH_COLS + ec;
            for (int32_t j = 0; j < sl->tile_count; j++) {
                if (sl->tiles[j].key == ek) {
                    ShKitBuffSpec sb = {0};
                    sb.move_mul = fmax(0.0, 1.0 + sl->tiles[j].ms);
                    sb.def_flat = sl->tiles[j].def_flat;
                    sh_kit_add_timed_buff(b, e->slot, slot, skey, 0.25, &sb);
                    break;
                }
            }
        }
    }
}

static void chen2_on_skill_ev(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || !(st->flags & (SH_KIT_ST_FLAG_USER_BASE << 0))) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    bool on = rt && sh_kit_skill_active(rt, slot) && u->alive && u->deployed;
    chen2_water_set(b, on);
    chen2_apply_holiday(b, u);
}

static void chen2_on_death(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || !(st->flags & (SH_KIT_ST_FLAG_USER_BASE << 0))) return;
    chen2_water_set(b, false);
    chen2_apply_holiday(b, u);
}

static void chen2_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opa_valid_slot(b, slot) || !opa_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY || hc->dmg_type != SH_DMG_PHYS) return;
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    bool active = (rt && sh_kit_skill_active(rt, slot));
    /* S1 and S3 already apply front-row scale to all enemies via profile->dmg_mul */
    if (active && st && (st->i[0] == 1 || st->i[0] == 3)) return;
    double fs = sh_kit_trait_bb(u, "atk_scale", 1.5);
    if (fs <= 1.0 + 1e-9) return;
    int32_t dr = 0, dc = 0;
    sh_dir_vec((ShDir)u->dir, &dr, &dc);
    bool in_front = false;
    for (int32_t k = 0; k < 4; k++) {
        int32_t tr = u->tile_r + dr * k;
        int32_t tc = u->tile_c + dc * k;
        if (e->hit_area.active) {
            if (sh_body_on_tile(e, tr, tc)) { in_front = true; break; }
        } else {
            if ((int32_t)llround(e->y) == tr && (int32_t)llround(e->x) == tc) { in_front = true; break; }
        }
    }
    if (in_front) hc->amount *= fs;
}

static void chen2_on_ammo_used(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t owner_slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opa_valid_slot(b, hc->unit_slot)) return;
    ShUnit *u = &b->units[hc->unit_slot];
    if (u->side != SH_SIDE_ALLY) return;
    /* Skip Chen2 S2/S3 (already rolled once per attack in chen2_s2_atk/chen2_s3_atk) */
    for (int32_t i = 0; i < OPA_SPARE_CAP; i++) {
        const OpASpareSrc *sp = &g_opa_spare[i];
        if (sp->active && sp->battle == b && sp->unit_slot == u->slot && sp->unit_id == u->id) {
            const ShOpKitState *ust = sh_kit_state_unit(u);
            if (ust && (ust->i[0] == 2 || ust->i[0] == 3)) return;
            break;
        }
    }
    /* Deduplicate: only the first live Chen2 source rolls T1 Spare Shot per ammoUsed event */
    int32_t first_src = -1;
    double best_p = 0.0;
    for (int32_t i = 0; i < OPA_SPARE_CAP; i++) {
        const OpASpareSrc *sp = &g_opa_spare[i];
        if (!sp->active || sp->battle != b || !opa_valid_slot(b, sp->unit_slot)) continue;
        ShUnit *s = &b->units[sp->unit_slot];
        if (s->id != sp->unit_id || !sh_kit_unit_up(s)) continue;
        if (first_src < 0) first_src = sp->unit_slot;
        double q = (u == s) ? sp->prob_self :
                   (opa_is_sniper_op(b, u) ? sp->prob_sniper :
                    ((!u->ground && u->kind == SH_KIND_OP) ? sp->prob_other : 0.0));
        if (q > best_p) best_p = q;
    }
    if (first_src != owner_slot) return;
    if (best_p > 0.0 && sh_rng_next(&b->rng) < fmin(1.0, best_p)) {
        ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
        ShSkillRuntime *sk = rt ? sh_kit_skill_rt(rt, u->slot) : NULL;
        if (sk && sk->active && sk->kind == SH_SK_AMMO) sk->ammo_left++;
    }
}

static bool kit_char_1013_chen2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opa_sel_skill(ctx, "skchr_chen2_1", "skchr_chen2_2", "skchr_chen2_3", 3);
    ctx->st->i[0] = sel;
    if (opa_is_mod_stage(ctx, "equip_2", 3)) ctx->st->flags |= (SH_KIT_ST_FLAG_USER_BASE << 0);

    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) { p->all_in_range = true; p->can_hit_fly = true; }

    /* Register T1 Spare Shot source */
    double p_self = sh_kit_talent_bb(u, 0, "e_spareshot_chen.prob", sh_kit_talent_bb(u, 0, "spareshot_chen.prob", 0.22));
    double p_snip = sh_kit_talent_bb(u, 0, "chen2_t_002[spareshot][sniper].prob", p_self);
    double p_oth  = sh_kit_talent_bb(u, 0, "chen2_t_002[spareshot][other].prob", 0.0);
    int32_t sp_i = -1;
    for (int32_t i = 0; i < OPA_SPARE_CAP; i++) {
        if (g_opa_spare[i].active && g_opa_spare[i].battle == b && g_opa_spare[i].unit_slot == u->slot) {
            sp_i = i; break;
        }
        if (!g_opa_spare[i].active && sp_i < 0) sp_i = i;
    }
    if (sp_i < 0) sp_i = u->slot % OPA_SPARE_CAP;
    g_opa_spare[sp_i] = (OpASpareSrc){ true, b, u->slot, u->id, p_self, p_snip, p_oth };

    chen2_apply_holiday(b, u);
    opa_hook(ctx, SH_HOOK_TICK, chen2_on_tick, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_HIT, chen2_on_hit, (void *)(intptr_t)u->slot, 10, false);
    opa_hook(ctx, SH_HOOK_SKILL_START, chen2_on_skill_ev, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_SKILL_END, chen2_on_skill_ev, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_DEATH, chen2_on_death, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_AMMO_USED, chen2_on_ammo_used, (void *)(intptr_t)u->slot, 100, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.80);
        int32_t ammo = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "attack@trigger_time", 4.0)));
        sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            opa_sp_cost(u, 4.0), opa_init_sp(u, 0.0), ammo, &sb,
            chen2_s1_start, chen2_s1_end, NULL, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.70);
        int32_t ammo = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "attack@trigger_time", 8.0)));
        ShSkillRuntime *sk = sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opa_sp_cost(u, 22.0), opa_init_sp(u, 10.0), ammo, &sb,
            chen2_s2_start, NULL, chen2_s2_atk, NULL);
        if (sk) {
            sk->manual = true;
            if (opa_is_synthetic_arena(ctx->rt, u->slot)) sk->max_charges = 2;
        }
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.00);
        int32_t ammo = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "attack@trigger_time", 32.0)));
        ShSkillRuntime *sk = sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            opa_sp_cost(u, 55.0), opa_init_sp(u, 35.0), ammo, &sb,
            chen2_s3_start, chen2_s3_end, chen2_s3_atk, NULL);
        opa_set_trigger_grid(sk, OPA_GRID_CHEN2_S3, 9);
    }
    return true;
}

/* =========================================================================
 * 11. char_1050_chen3 — Ch'en the Dawnstreak (op-chen3.js)
 *     Arts Fighter Guard: AFT-X unblocked ASPD, T1 ATK/ASPD + weakness retype,
 *     T2 every stack_time s without damage -> random heal + 1 held dodge,
 *     S1 2-hit + silence until skill end, S2 x-1 slashing dash + moveRedeploy +
 *     post-move ATK/dodge buff, S3 3-12 3-target 3-hit + bouncing sword wave.
 * ========================================================================= */

static void chen3_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) p->multi_hit = 2;
}

static void chen3_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    opa_restore_profile(b, u);
}

static bool chen3_gone(const ShBattle *b, int32_t eslot) {
    if (!opa_valid_slot(b, eslot)) return true;
    const ShUnit *e = &b->units[eslot];
    return !e->alive || !e->deployed || e->hidden;
}

static int32_t chen3_pick_nearest_in_list(const ShBattle *b, const int32_t *foes, int32_t fn,
                                          double fx, double fy, int32_t excl_slot) {
    int32_t best = -1;
    double bd = 1e9;
    int32_t bseq = INT32_MAX;
    for (int32_t i = 0; i < fn; i++) {
        if (foes[i] == excl_slot) continue;
        const ShUnit *e = &b->units[foes[i]];
        double d = sh_body_dist(e, fx, fy);
        if (d < bd - 1e-9 || (fabs(d - bd) <= 1e-9 && e->spawn_seq < bseq)) {
            bd = d;
            bseq = e->spawn_seq;
            best = foes[i];
        }
    }
    return best;
}

static int32_t chen3_s2_nearest(ShBattle *b, ShUnit *u, double fx, double fy, int32_t excl_slot, bool range_only) {
    int32_t foes[128];
    int32_t fn = 0;
    if (!range_only) {
        fn = sh_kit_enemies_in_radius(b, u->slot, fx, fy, 1.7, true, false, false, foes, 128);
        int32_t pick = chen3_pick_nearest_in_list(b, foes, fn, fx, fy, excl_slot);
        if (pick >= 0) return pick;
    }
    fn = sh_kit_enemies_in_range(b, u->slot, OPA_GRID_X1, 13, true, false, false, foes, 128);
    return chen3_pick_nearest_in_list(b, foes, fn, fx, fy, excl_slot);
}

static bool chen3_landable(const ShBattle *b, const ShUnit *u, int32_t r, int32_t c) {
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g || !sh_grid_in_rect(g, r, c) || !sh_grid_can_stand(g, r, c, false)) return false;
    for (int32_t i = 0; i < b->ally_count; i++) {
        const ShUnit *a = &b->units[b->ally_slots[i]];
        if (!a->alive && a->down_at_home && a->home_r == r && a->home_c == c) return false;
    }
    if (r == u->tile_r && c == u->tile_c) return true;
    int32_t k = r * SH_COLS + c;
    if (b->occ[k] >= 0 && b->occ[k] != u->slot) {
        const ShUnit *occ = &b->units[b->occ[k]];
        if (occ->alive && occ->deployed) return false;
    }
    return true;
}

static void chen3_s2_land(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, OpAUnitAux *aux) {
    sh_kit_remove_buff_tag(b, u->slot, "skill:chen3:dash");
    opa_restore_profile(b, u);
    aux->ai[0] = 2; /* phase 2 */
    int32_t tr = u->tile_r, tc = u->tile_c;
    if (aux->ai[4] >= 0 && !aux->ai[3] && !chen3_gone(b, aux->ai[4]) &&
        chen3_landable(b, u, aux->ai[5], aux->ai[6])) {
        tr = aux->ai[5]; tc = aux->ai[6];
    }
    opa_move_redeploy(b, u, tr, tc, false);
    if (!u->alive || !sk || !sk->active) return;
    double p = sh_kit_bb(u, "chen3_s2[respawn_buff].prob", 0.50);
    ShKitBuffSpec rb = {0};
    rb.atk_pct = sh_kit_bb(u, "chen3_s2[respawn_buff].atk", 0.80);
    rb.dodge_phys = p;
    rb.dodge_arts = p;
    sh_kit_add_buff(b, u->slot, u->slot, "skill:chen3:respawn", &rb);
    sk->time_left = fmax(0.01, sk->duration);
}

static bool chen3_s2_handover(ShBattle *b, ShUnit *u, OpAUnitAux *aux) {
    double fx = opa_valid_slot(b, aux->ai[4]) ? b->units[aux->ai[4]].x : u->x;
    double fy = opa_valid_slot(b, aux->ai[4]) ? b->units[aux->ai[4]].y : u->y;
    int32_t nxt = chen3_s2_nearest(b, u, fx, fy, aux->ai[4], false);
    if (nxt < 0) {
        aux->ai[3] = 1; /* target lost */
        return false;
    }
    aux->ai[4] = nxt;
    aux->ai[3] = 0;
    aux->ai[2]++;
    return true;
}

static void chen3_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    opa_release_blocked(b, u);
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) p->no_attack = true;
    ShKitBuffSpec db = {0};
    db.flags = SH_FLAG_INVULNERABLE | SH_FLAG_NO_BLOCK | SH_FLAG_NO_SP | SH_FLAG_SILENCE;
    sh_kit_add_buff(b, u->slot, u->slot, "skill:chen3:dash", &db);
    OpAUnitAux *aux = opa_aux_get(b, u, true);
    if (aux) {
        aux->ai[0] = 1; /* phase 1 */
        aux->ai[1] = 0; /* slashes done */
        aux->ai[2] = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "times", 10.0)));
        aux->ai[3] = 0; /* lost flag */
        aux->ai[4] = chen3_s2_nearest(b, u, u->x, u->y, -1, true);
        aux->ai[5] = u->tile_r;
        aux->ai[6] = u->tile_c;
        aux->af[0] = 0.0;
        if (aux->ai[4] < 0) chen3_s2_land(sk, b, u, aux);
    }
}

static void chen3_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)ud;
    OpAUnitAux *aux = opa_aux_get(b, u, false);
    if (!aux || aux->ai[0] != 1) return;
    sk->time_left = fmax(0.01, sk->duration) + dt;
    aux->af[0] += dt;
    if (chen3_gone(b, aux->ai[4]) && !chen3_s2_handover(b, u, aux)) {
        chen3_s2_land(sk, b, u, aux);
        return;
    }
    double sc = sh_kit_bb(u, "atk_scale", 1.80);
    while (aux->ai[1] < aux->ai[2] && aux->af[0] + 1e-9 >= 0.4 * (double)aux->ai[1]) {
        ShUnit *e = &b->units[aux->ai[4]];
        aux->ai[1]++;
        aux->ai[5] = sh_js_round_i32_fast(e->y);
        aux->ai[6] = sh_js_round_i32_fast(e->x);
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, e->slot, &o);
        if (!u->alive || !sk->active) return;
        if (chen3_gone(b, aux->ai[4]) && !chen3_s2_handover(b, u, aux)) {
            chen3_s2_land(sk, b, u, aux);
            return;
        }
    }
    if (aux->ai[1] >= aux->ai[2] && aux->af[0] + 1e-9 >= 0.4 * (double)aux->ai[2]) {
        chen3_s2_land(sk, b, u, aux);
    }
}

static void chen3_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sh_kit_remove_buff_tag(b, u->slot, "skill:chen3:dash");
    sh_kit_remove_buff_tag(b, u->slot, "skill:chen3:respawn");
    opa_restore_profile(b, u);
    OpAUnitAux *aux = opa_aux_get(b, u, false);
    if (aux) aux->ai[0] = 0;
}

static bool chen3_wave_blocked(const ShBattle *b, double x, double y, int32_t dr, int32_t dc) {
    const ShGrid *g = sh_battle_grid_ro(b);
    int32_t r = (int32_t)llround(y + (double)dr * 0.25);
    int32_t c = (int32_t)llround(x + (double)dc * 0.25);
    if (!g || !sh_grid_in_rect(g, r, c)) return true;
    const ShTile *t = &g->tiles[r * SH_COLS + c];
    return t->height == SH_HEIGHT_HIGH || t->special == SH_SPECIAL_START || t->special == SH_SPECIAL_END;
}

static void chen3_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) {
        p->max_targets = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "attack@max_target", 3.0)));
        p->multi_hit = 3;
        p->dmg_mul = sh_kit_bb(u, "attack@atk_scale", 1.15);
    }
    opa_apply_range(b, u, OPA_GRID_R3_12, 8);
    OpAUnitAux *aux = opa_aux_get(b, u, true);
    if (aux) {
        int32_t dr = 0, dc = 0;
        sh_dir_vec((ShDir)u->dir, &dr, &dc);
        aux->ai[7] = 1; /* wave active */
        aux->ai[8] = dr;
        aux->ai[9] = dc;
        aux->af[2] = u->x;
        aux->af[3] = u->y;
        aux->id_count = 0;
    }
}

static void chen3_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    OpAUnitAux *aux = opa_aux_get(b, u, false);
    if (!aux || !aux->ai[7] || !sh_kit_unit_up(u)) return;
    for (int32_t turn = 0; turn < 4 && chen3_wave_blocked(b, aux->af[2], aux->af[3], aux->ai[8], aux->ai[9]); turn++) {
        int32_t dr = aux->ai[8];
        aux->ai[8] = -aux->ai[9];
        aux->ai[9] = dr;
        aux->id_count = 0;
    }
    if (!chen3_wave_blocked(b, aux->af[2], aux->af[3], aux->ai[8], aux->ai[9])) {
        aux->af[2] += (double)aux->ai[9] * 1.5 * dt;
        aux->af[3] += (double)aux->ai[8] * 1.5 * dt;
    }
    double ratio = sh_kit_bb(u, "hp_ratio", 0.08);
    double min_sc = sh_kit_bb(u, "projectile_min_atk_scale", 1.20);
    double atk = sh_unit_stats_fast(b, u)->atk;
    int32_t foes[128];
    int32_t fn = sh_kit_enemies_in_radius(b, u->slot, aux->af[2], aux->af[3], 1.3, true, false, false, foes, 128);
    for (int32_t i = 0; i < fn; i++) {
        ShUnit *e = &b->units[foes[i]];
        bool seen = false;
        for (int32_t k = 0; k < aux->id_count; k++) if (aux->ids[k] == e->id) { seen = true; break; }
        if (seen) continue;
        if (aux->id_count < 32) aux->ids[aux->id_count++] = e->id;
        double amt = fmax(ratio * e->hp, min_sc * atk);
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 0.0);
        o.flat_amount = amt;
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, e->slot, &o);
    }
}

static void chen3_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    opa_restore_profile(b, u);
    opa_restore_range(b, u);
    OpAUnitAux *aux = opa_aux_get(b, u, false);
    if (aux) aux->ai[7] = 0;
}

static void chen3_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || !sh_kit_unit_up(u)) return;
    double dt = hc ? hc->dt : SH_TICK;

    /* Detect damage taken via direct sh_deal_damage paths (e.g., mortar shells) as well */
    if (u->stat_taken > st->f[1] + 1e-9) {
        st->f[1] = u->stat_taken;
        st->i[1] = 0;
        st->f[0] = 0.0;
    }

    /* T2 timer: every stack_time s without damage -> heal + 1 held dodge */
    int32_t st_sec = (int32_t)fmax(1.0, floor(sh_kit_talent_bb(u, 1, "stack_time", 7.0)));
    st->f[0] += dt;
    while (st->f[0] >= 1.0 - 1e-9) {
        st->f[0] -= 1.0;
        st->i[1]++;
        if (st->i[1] >= st_sec) {
            st->i[1] = 0;
            st->flags |= SH_KIT_ST_FLAG_TRIGGERED; /* holds 1 dodge */
            double lo = sh_kit_talent_bb(u, 1, "heal_atk_scale_min", 50.0);
            double hi = sh_kit_talent_bb(u, 1, "heal_atk_scale_max", lo + 100.0);
            int32_t span = (int32_t)fmax(1.0, floor(hi - lo));
            double pct = lo + (double)((int32_t)(sh_rng_next(&b->rng) * (double)span));
            sh_kit_heal(b, slot, slot, sh_unit_stats_fast(b, u)->atk * pct / 100.0, false, 0.0, false);
        }
    }
}

static void chen3_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    /* T1 weakness retype */
    if (hc->source_slot == slot && opa_valid_slot(b, hc->target_slot) && b->units[hc->target_slot].side == SH_SIDE_ENEMY) {
        opa_weakness_retype(b, u, &b->units[hc->target_slot], hc);
        ShOpKitState *st = sh_kit_state_unit(u);
        ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
        if (st && st->i[0] == 1 && rt && sh_kit_skill_active(rt, slot)) {
            ShSkillRuntime *sk = sh_kit_skill_rt(rt, slot);
            if (sk) sh_kit_apply_status(b, hc->target_slot, slot, SH_STATUS_SILENCE, fmax(0.05, sk->time_left), 0.0);
        }
    }
    /* T2 held dodge consumes on phys/arts hit (lowest priority: S2 respawn dodge rolls first) */
    if (hc->target_slot == slot && !hc->cancel && (hc->dmg_type == SH_DMG_PHYS || hc->dmg_type == SH_DMG_ARTS)) {
        ShOpKitState *st = sh_kit_state_unit(u);
        if (st && (st->flags & SH_KIT_ST_FLAG_TRIGGERED)) {
            const ShUnitStats *us = sh_unit_stats_fast(b, u);
            double innate = (hc->dmg_type == SH_DMG_ARTS) ? us->dodge_arts : us->dodge_phys;
            if (innate > 0.0 && sh_rng_next(&b->rng) < fmin(1.0, innate)) {
                hc->cancel = true; /* innate/S2 dodge won, keep T2 held dodge */
            } else {
                st->flags &= ~SH_KIT_ST_FLAG_TRIGGERED;
                hc->cancel = true;
            }
        }
    }
}

static void chen3_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->target_slot != slot || !(hc->amount > 0.0)) return;
    ShOpKitState *st = sh_kit_state_unit(&b->units[slot]);
    if (st) { st->i[1] = 0; st->f[0] = 0.0; }
}

static void chen3_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return;
    /* Preserve T2 dodge/counter across S2 moveRedeploy (hc->value >= 0.5), reset on fresh deploy */
    st->f[1] = u->stat_taken;
    if (hc->value < 0.5) {
        st->i[1] = 0;
        st->f[0] = 0.0;
        st->flags &= ~SH_KIT_ST_FLAG_TRIGGERED;
    }
}

static void chen3_on_before_status(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->target_slot != slot || !opa_valid_slot(b, slot)) return;
    OpAUnitAux *aux = opa_aux_get(b, &b->units[slot], false);
    if (aux && aux->ai[0] == 1 && (hc->status == SH_STATUS_STUN || hc->status == SH_STATUS_FREEZE)) {
        hc->cancel = true;
    }
}

static bool kit_char_1050_chen3(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opa_sel_skill(ctx, "skchr_chen3_1", "skchr_chen3_2", "skchr_chen3_3", 3);
    ctx->st->i[0] = sel;
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) { p->dmg_type = SH_DMG_ARTS; p->can_hit_fly = false; p->ground_only = true; }

    /* T1 permanent ATK + ASPD */
    ShKitBuffSpec t1 = {0};
    t1.atk_pct = sh_kit_talent_bb(u, 0, "atk", 0.16);
    t1.aspd = sh_kit_talent_bb(u, 0, "attack_speed", 16.0);
    t1.persist = true;
    sh_kit_add_buff(b, u->slot, u->slot, "talent:chen3:insight", &t1);

    /* AFT-X unblocked ASPD */
    double u_aspd = sh_kit_trait_bb(u, "attack_speed", opa_is_mod(ctx, "equip_1") ? 8.0 : 0.0);
    if (u_aspd != 0.0) {
        ShTraitModSpec tm = {0};
        tm.kind = SH_TRAIT_MOD_UNBLOCKED_ASPD;
        tm.value = u_aspd;
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }

    opa_hook(ctx, SH_HOOK_DEPLOY, chen3_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_TICK, chen3_on_tick, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_HIT, chen3_on_hit, (void *)(intptr_t)u->slot, 5, false);
    opa_hook(ctx, SH_HOOK_DAMAGED, chen3_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_BEFORE_STATUS, chen3_on_before_status, (void *)(intptr_t)u->slot, 10, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.85);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opa_sp_cost(u, 25.0), opa_init_sp(u, 15.0), opa_dur(u, 20.0), &sb,
            chen3_s1_start, chen3_s1_end, NULL, NULL);
        if (sk) sk->manual = true;
    } else if (sel == 2) {
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SKILL_RANGE, SH_SP_TIME,
            opa_sp_cost(u, 30.0), opa_init_sp(u, 15.0), opa_dur(u, 6.0), NULL,
            chen3_s2_start, chen3_s2_end, chen3_s2_tick, NULL);
        if (sk) {
            sk->manual = true;
            sk->no_range_extend = true;
            opa_set_trigger_grid(sk, OPA_GRID_X1, 13);
        }
    } else {
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_CUSTOM_RANGE, SH_SP_TIME,
            opa_sp_cost(u, 45.0), opa_init_sp(u, 30.0), opa_dur(u, 30.0), NULL,
            chen3_s3_start, chen3_s3_end, chen3_s3_tick, NULL);
        if (sk) {
            sk->manual = true;
            opa_set_trigger_grid(sk, OPA_GRID_R3_12, 8);
        }
    }
    return true;
}

/* =========================================================================
 * 12. char_2024_chyue — Chongyue (op-chyue.js)
 *     Fighter Guard: FGT-X phys dodge, FGT-Y high-HP ASPD,
 *     T1 normal attack chance to mark (dmg mul), T2 skill kill restores SP
 *     (FGT-X stg3 +1 SP if no kill), S1 charges(3) full-charge multi-hit,
 *     S2 x-4 air+ground + levitate marked + 0.5s slam, S3 0.8 splash & 5-cast
 *     awakening (x-6 range, 2-hit normal + 1 SP, auto-cast S3 double strike).
 * ========================================================================= */

static void chyue_mark(ShBattle *b, ShUnit *u, ShUnit *e) {
    if (!b || !u || !e || !e->alive || e->hp <= 0.0) return;
    char key[40];
    snprintf(key, sizeof(key), "talent:chyue:mark#%d", u->id);
    ShKitBuffSpec ms = {0};
    sh_kit_add_timed_buff(b, e->slot, u->slot, key, sh_kit_talent_bb(u, 0, "up_duration", 2.5), &ms);
}

static void chyue_settle(ShBattle *b, ShUnit *u) {
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!st || !rt || !sh_kit_unit_up(u)) return;
    bool killed = (st->flags & SH_KIT_ST_FLAG_TRIGGERED) != 0u;
    st->flags &= ~SH_KIT_ST_FLAG_TRIGGERED;
    double sp = killed ? sh_kit_talent_bb(u, 1, "sp", 3.0) : opa_hidden_bb(rt, u, "sp", 0.0);
    if (sp > 0.0) sh_kit_grant_sp(rt, u->slot, sp, SH_SP_REASON_IGNORE_LOCK);
}

static void chyue_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)b; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || !sk) return;
    st->flags &= ~SH_KIT_ST_FLAG_TRIGGERED;
    bool full = (sk->max_charges > 1 && sk->charges >= sk->max_charges - 1);
    st->i[2] = full ? (int32_t)fmax(1.0, floor(sh_kit_bb(u, "times", 3.0))) : 1;
    if (full) { sk->charges = 0; sk->sp = 0.0; }
}

static void chyue_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *no_ammo, void *ud) {
    (void)sk; (void)no_ammo; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    int32_t hits = (st && st->i[2] > 0) ? st->i[2] : 1;
    int32_t tgts[2];
    if (opa_pick_default_targets(b, u->slot, NULL, 0, 1, false, true, tgts) <= 0) return;
    double sc = sh_kit_bb(u, "atk_scale", 2.50);
    if (st) st->flags |= (SH_KIT_ST_FLAG_USER_BASE << 1);
    for (int32_t h = 0; h < hits && b->units[tgts[0]].alive; h++) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
        o.is_attack = true;
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, tgts[0], &o);
    }
    if (st) { st->flags &= ~(SH_KIT_ST_FLAG_USER_BASE << 1); st->i[2] = 1; }
    chyue_settle(b, u);
}

static void chyue_s2_second_cb(ShBattle *b, uint32_t sid, int32_t cnt, void *ud) {
    (void)sid; (void)cnt;
    int32_t packed = (int32_t)(intptr_t)ud;
    int32_t slot = packed & 0x3FF;
    int32_t seq_lo = (packed >> 10) & 0xFFFF;
    if (!opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!sh_kit_unit_up(u) || ((u->deploy_seq & 0xFFFF) != seq_lo)) return;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) { st->flags &= ~SH_KIT_ST_FLAG_TRIGGERED; st->flags |= (SH_KIT_ST_FLAG_USER_BASE << 1); }
    int32_t foes[128];
    int32_t fn = sh_kit_enemies_in_range(b, slot, OPA_GRID_X4, 9, true, false, false, foes, 128);
    double sc = sh_kit_bb(u, "atk_scale_down", 2.50);
    for (int32_t i = 0; i < fn; i++) {
        ShUnit *e = &b->units[foes[i]];
        if (!(sh_unit_stats_fast(b, e)->flags & SH_FLAG_LEVITATE)) continue;
        /* Remove levitate buffs */
        for (int32_t bi = e->buff_count - 1; bi >= 0; bi--) {
            if (b->buff_pool[e->buff_ids[bi]].flags & SH_FLAG_LEVITATE) {
                sh_unit_remove_buff_idx(b, e, bi);
            }
        }
        if (!e->alive) continue;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
        o.is_skill = true;
        sh_kit_deal_damage(b, slot, e->slot, &o);
        if (e->alive) chyue_mark(b, u, e);
    }
    if (st) st->flags &= ~(SH_KIT_ST_FLAG_USER_BASE << 1);
    chyue_settle(b, u);
}

static void chyue_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) { st->flags &= ~SH_KIT_ST_FLAG_TRIGGERED; st->flags |= (SH_KIT_ST_FLAG_USER_BASE << 1); }
    int32_t max_t = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "max_target", 4.0)));
    int32_t foes[128];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, OPA_GRID_X4, 9, true, false, false, foes, 128);
    opa_sort_default(b, u->slot, foes, fn);
    char mkey[40];
    snprintf(mkey, sizeof(mkey), "talent:chyue:mark#%d", u->id);
    /* Stable partition marked enemies first */
    int32_t ordered[128]; int32_t on = 0;
    for (int32_t i = 0; i < fn; i++) if (sh_kit_has_buff(b, foes[i], mkey)) ordered[on++] = foes[i];
    for (int32_t i = 0; i < fn; i++) if (!sh_kit_has_buff(b, foes[i], mkey)) ordered[on++] = foes[i];
    int32_t take = on < max_t ? on : max_t;
    double sc = sh_kit_bb(u, "atk_scale", 2.00);
    for (int32_t i = 0; i < take; i++) {
        ShUnit *e = &b->units[ordered[i]];
        bool lift = sh_kit_has_buff(b, e->slot, mkey);
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, e->slot, &o);
        if (lift && e->alive) sh_kit_apply_status(b, e->slot, u->slot, SH_STATUS_LEVITATE, 2.0, 0.0);
    }
    if (st) st->flags &= ~(SH_KIT_ST_FLAG_USER_BASE << 1);
    chyue_settle(b, u);
    if (b->hooks) {
        int32_t packed = (u->slot & 0x3FF) | ((u->deploy_seq & 0xFFFF) << 10);
        sh_sched_after(b->hooks, b->time, 0.499, chyue_s2_second_cb, (void *)(intptr_t)packed, u->slot, false);
    }
}

static void chyue_s3_strike(ShBattle *b, ShUnit *u, int32_t tgt_slot, double cx, double cy, bool is_atk) {
    double sc = sh_kit_bb(u, "atk_scale", 3.60);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
    o.is_attack = is_atk;
    o.is_skill = true;
    if (tgt_slot >= 0 && b->units[tgt_slot].alive) {
        sh_kit_deal_damage(b, u->slot, tgt_slot, &o);
    }
    int32_t foes[128];
    int32_t fn = opa_enemies_in_body_radius(b, u->slot, cx, cy, 0.8, false, true, foes, 128);
    for (int32_t i = 0; i < fn; i++) {
        if (foes[i] == tgt_slot) continue;
        o.is_splash = true;
        sh_kit_deal_damage(b, u->slot, foes[i], &o);
    }
}

static void chyue_s3_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *no_ammo, void *ud) {
    (void)sk; (void)no_ammo; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) { st->flags &= ~SH_KIT_ST_FLAG_TRIGGERED; st->flags |= (SH_KIT_ST_FLAG_USER_BASE << 1); }
    int32_t tgts[2];
    if (opa_pick_default_targets(b, u->slot, NULL, 0, 1, false, true, tgts) <= 0) {
        if (st) st->flags &= ~(SH_KIT_ST_FLAG_USER_BASE << 1);
        return;
    }
    double cx = b->units[tgts[0]].x, cy = b->units[tgts[0]].y;
    chyue_s3_strike(b, u, tgts[0], cx, cy, true);
    if (st && (st->flags & SH_KIT_ST_FLAG_FORM_ALT)) {
        chyue_s3_strike(b, u, tgts[0], cx, cy, false);
    }
    if (st) st->flags &= ~(SH_KIT_ST_FLAG_USER_BASE << 1);
    chyue_settle(b, u);
    if (st) {
        st->i[3] = u->stat_attacks + 1; /* S3 strike replaces normal attack; do not award normal-attack bonus SP */
        st->i[1]++;
        int32_t cap = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "cast_cnt", 5.0)));
        if (!(st->flags & SH_KIT_ST_FLAG_FORM_ALT) && st->i[1] >= cap) {
            st->flags |= SH_KIT_ST_FLAG_FORM_ALT;
            if (sk) sk->manual = false;
            opa_apply_range(b, u, OPA_GRID_X6, 9);
            ShAttackProfile *p = opa_profile_mut(b, u);
            if (p) p->multi_hit = 2;
        }
    }
}

static void chyue_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) {
        st->i[1] = 0;
        st->i[2] = 1;
        st->i[3] = u->stat_attacks;
        if (st->flags & SH_KIT_ST_FLAG_FORM_ALT) {
            st->flags &= ~SH_KIT_ST_FLAG_FORM_ALT;
            opa_restore_range(b, u);
            ShAttackProfile *p = opa_profile_mut(b, u);
            if (p) p->multi_hit = 1;
            ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
            ShSkillRuntime *sk = rt ? sh_kit_skill_rt(rt, slot) : NULL;
            if (sk && st->i[0] == 3) sk->manual = true;
        }
        st->flags &= ~(SH_KIT_ST_FLAG_TRIGGERED | (SH_KIT_ST_FLAG_USER_BASE << 1));
    }
}

static void chyue_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opa_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    double scale = sh_kit_talent_bb(u, 0, "damage_scale", 1.70);
    if (scale != 1.0) {
        char mkey[40];
        snprintf(mkey, sizeof(mkey), "talent:chyue:mark#%d", u->id);
        if (sh_kit_has_buff(b, hc->target_slot, mkey)) hc->mul *= scale;
    }
}

static void chyue_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opa_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY) return;
    ShOpKitState *st = sh_kit_state_unit(u);
    bool in_skill = st && ((st->flags & (SH_KIT_ST_FLAG_USER_BASE << 1)) != 0u);
    if (in_skill) {
        if (e->hp <= 0.0 || !e->alive) st->flags |= SH_KIT_ST_FLAG_TRIGGERED;
        return; /* T1 mark only rolls on normal attacks, not skill hits */
    }
    double prob = sh_kit_talent_bb(u, 0, "prob", 0.25);
    if (e->alive && prob > 0.0 && sh_rng_next(&b->rng) < prob) chyue_mark(b, u, e);
}

static void chyue_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!st || !rt || !sh_kit_unit_up(u)) return;

    /* Awakened S3: +1 bonus SP per normal attack (NOT S3 casts), and immediate auto-cast when ready */
    if (u->stat_attacks > st->i[3]) {
        int32_t delta = u->stat_attacks - st->i[3];
        st->i[3] = u->stat_attacks;
        if (st->flags & SH_KIT_ST_FLAG_FORM_ALT) {
            sh_kit_grant_sp(rt, slot, (double)delta, SH_SP_REASON_IGNORE_LOCK);
        }
    }
    if (st->i[0] == 3 && (st->flags & SH_KIT_ST_FLAG_FORM_ALT) && opa_unit_can_act(b, u)) {
        ShSkillRuntime *sk = sh_kit_skill_rt(rt, slot);
        if (sk && !sk->active && sh_skill_rt_can_cast(sk, b, u, true, false)) {
            int32_t tgts[2];
            if (opa_pick_default_targets(b, slot, NULL, 0, 1, false, true, tgts) > 0) {
                bool dummy = false;
                sk->sp = 0.0;
                sk->charges = 0;
                sk->activations++;
                chyue_s3_atk(sk, b, u, &dummy, NULL);
                u->last_attack_at = b->time;
                u->stat_attacks++;
                st->i[3] = u->stat_attacks;
                double iv = sh_unit_stats_fast(b, u)->interval;
                if (iv > u->atk_cd) u->atk_cd = iv;
            }
        }
    }
}

static bool kit_char_2024_chyue(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opa_sel_skill(ctx, "skchr_chyue_1", "skchr_chyue_2", "skchr_chyue_3", 3);
    ctx->st->i[0] = sel;
    ctx->st->i[3] = u->stat_attacks;
    ctx->st->i[5] = -1;
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) { p->can_hit_fly = false; p->ground_only = true; }

    /* FGT-X phys dodge, FGT-Y high-HP ASPD */
    double dodge = sh_kit_trait_bb(u, "prob", opa_is_mod(ctx, "equip_1") ? 0.15 : 0.0);
    if (dodge > 0.0) {
        ShKitBuffSpec ds = {0}; ds.dodge_phys = dodge; ds.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "trait:chyue:dodge", &ds);
    }
    double hi_aspd = sh_kit_trait_bb(u, "attack_speed", opa_is_mod(ctx, "equip_2") ? 10.0 : 0.0);
    if (hi_aspd != 0.0) {
        ShTraitModSpec tm = {0};
        tm.kind = SH_TRAIT_MOD_HIGH_HP_ASPD;
        tm.value = hi_aspd;
        tm.secondary = sh_kit_trait_bb(u, "hp_ratio", 0.50);
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }

    opa_hook(ctx, SH_HOOK_DEPLOY, chyue_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_HIT, chyue_on_hit, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_DAMAGED, chyue_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_TICK, chyue_on_tick, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShSkillRuntime *sk = opa_setup_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            opa_sp_cost(u, 4.0), opa_init_sp(u, 0.0), opa_max_charges(u, 3), true,
            chyue_s1_start, NULL, chyue_s1_atk, NULL);
        if (sk) sk->manual = true;
    } else if (sel == 2) {
        ShSkillRuntime *sk = opa_setup_charges(ctx->rt, u->slot, SH_TRIG_SKILL_RANGE, SH_SP_TIME,
            opa_sp_cost(u, 11.0), opa_init_sp(u, 7.0), opa_max_charges(u, 2), false,
            chyue_s2_start, NULL, NULL, NULL);
        if (sk) {
            sk->no_range_extend = true;
            opa_set_trigger_grid(sk, OPA_GRID_X4, 9);
        }
    } else {
        ShSkillRuntime *sk = sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            opa_sp_cost(u, 4.0), opa_init_sp(u, 0.0), true, NULL, chyue_s3_atk, NULL);
        if (sk) sk->manual = true;
    }
    return true;
}

/* =========================================================================
 * 13. char_4231_clemnt — Clemensha (op-clemnt.js)
 *     Primal Guard (Erosion): T1 phys crit (higher vs DEF-reduced),
 *     T2 forward-half / blocked dmg reduction, S1 instant + erosion rider,
 *     S2 ASPD + splash + carriage pickup & 1.5-radius erosion/phys vortex,
 *     S3 ammo(10) 3-target erosion rider + erosion-burst 3-wave x-5 bombard.
 * ========================================================================= */

static void clemnt_free_passengers(ShBattle *b, OpACarriage *c) {
    char ckey[40];
    snprintf(ckey, sizeof(ckey), "clemnt:carry:%d", c->src_id);
    for (int32_t i = 0; i < c->pass_count; i++) {
        if (opa_valid_slot(b, c->pass_slots[i])) {
            sh_kit_remove_buff_tag(b, c->pass_slots[i], ckey);
        }
    }
    c->pass_count = 0;
    if (opa_valid_slot(b, c->src_slot)) sh_kit_remove_buff_tag(b, c->src_slot, "clemnt:cast");
}

static void clemnt_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *no_ammo, void *ud) {
    (void)sk; (void)no_ammo; (void)ud;
    int32_t tgts[2];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, tgts) <= 0) return;
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sh_kit_bb(u, "atk_scale", 2.00));
    o.is_attack = true;
    o.is_skill = true;
    o.elem_id = SH_ELEM_EROSION;
    o.elem_ratio_of_dealt = sh_kit_bb(u, "ep_damage_ratio", 0.40);
    sh_kit_deal_damage(b, u->slot, tgts[0], &o);
}

static void clemnt_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_apply_range(b, u, OPA_GRID_CLEMNT_S2, 5);
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) { p->dmg_mul = sh_kit_bb(u, "attack@aoe_atk_scale", 1.25); p->ground_only = true; }
    int32_t dr = 0, dc = 0;
    sh_dir_vec((ShDir)u->dir, &dr, &dc);
    const ShGrid *g = sh_battle_grid_ro(b);
    double dist = 3.0;
    for (int32_t d = 1; d <= 4; d++) {
        int32_t rr = u->tile_r + dr * d, cc = u->tile_c + dc * d;
        if (!g || !sh_grid_ground_passable(g, rr, cc, false) ||
            g->tiles[rr * SH_COLS + cc].height == SH_HEIGHT_HIGH) {
            dist = fmin(dist, fmax(0.0, (double)d - 0.9));
            break;
        }
    }
    int32_t ci = u->slot % 64;
    OpACarriage *c = &g_opa_carriages[ci];
    memset(c, 0, sizeof(*c));
    c->active = true;
    c->battle = b;
    c->src_slot = u->slot;
    c->src_id = u->id;
    c->x = (double)u->tile_c; c->y = (double)u->tile_r;
    c->ox = c->x; c->oy = c->y;
    c->dr = (double)dr; c->dc = (double)dc;
    c->distance = dist;
    c->mass_left = sh_kit_bb(u, "attack@max_passenger_mass", 8.0);
    c->max_pass = (int32_t)fmin((double)OPA_CARRY_CAP, fmax(1.0, floor(sh_kit_bb(u, "attack@max_passenger_cnt", 15.0))));
    c->move_speed_debuff = sh_kit_bb(u, "attack@move_speed", -0.70);
    c->water_elem = sh_kit_bb(u, "attack@water_element", 200.0);
    c->phys_scale = sh_kit_bb(u, "attack@physical_atk_scale", 1.00);
    if (dist <= 1e-9) {
        c->stopped = true;
    } else {
        ShKitBuffSpec cs = {0}; cs.flags = SH_FLAG_DISARM;
        sh_kit_add_timed_buff(b, u->slot, u->slot, "clemnt:cast", 10.0, &cs);
    }
}

static void clemnt_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    OpACarriage *c = &g_opa_carriages[u->slot % 64];
    if (!c->active || c->battle != b || c->src_slot != u->slot || !sh_kit_unit_up(u)) return;
    if (!c->stopped) {
        c->moved = fmin(c->distance, c->moved + 2.0 * dt);
        c->x = c->ox + c->dc * c->moved;
        c->y = c->oy + c->dr * c->moved;
        char ckey[40];
        snprintf(ckey, sizeof(ckey), "clemnt:carry:%d", u->id);
        /* Release dead, hidden, or self-bound passengers before boarding and refund weight */
        for (int32_t j = c->pass_count - 1; j >= 0; j--) {
            bool drop = !opa_valid_slot(b, c->pass_slots[j]);
            ShUnit *pe = drop ? NULL : &b->units[c->pass_slots[j]];
            if (!drop && (!pe->alive || pe->id != c->pass_ids[j] || pe->hidden ||
                          (sh_unit_stats_fast(b, pe)->flags & SH_FLAG_SELF_BOUND))) {
                drop = true;
            }
            if (drop) {
                if (pe) {
                    sh_kit_remove_buff_tag(b, pe->slot, ckey);
                    c->mass_left += sh_unit_stats_fast(b, pe)->mass_level;
                }
                c->pass_count--;
                c->pass_slots[j] = c->pass_slots[c->pass_count];
                c->pass_ids[j] = c->pass_ids[c->pass_count];
            }
        }
        for (int32_t ei = 0; ei < b->enemy_count && c->pass_count < c->max_pass; ei++) {
            ShUnit *e = &b->units[b->enemy_slots[ei]];
            if (!e->alive || !e->deployed || e->hidden || sh_unit_is_flying_fast(b, e)) continue;
            if (sh_unit_stats_fast(b, e)->flags & SH_FLAG_SELF_BOUND) continue;
            if (fabs(e->x - c->x) > 0.55 + 1e-9 || fabs(e->y - c->y) > 0.55 + 1e-9) continue;
            double wt = sh_unit_stats_fast(b, e)->mass_level;
            if (wt > c->mass_left + 1e-9) continue;
            bool dup = false;
            for (int32_t j = 0; j < c->pass_count; j++) if (c->pass_ids[j] == e->id) { dup = true; break; }
            if (dup) continue;
            c->mass_left -= wt;
            c->pass_slots[c->pass_count] = e->slot;
            c->pass_ids[c->pass_count] = e->id;
            c->pass_count++;
            if (e->blocked_by >= 0 && opa_valid_slot(b, e->blocked_by)) {
                ShUnit *blk = &b->units[e->blocked_by];
                if (blk->ally_idx >= 0 && b->ally_ranges) {
                    ShAllyRange *bar = &b->ally_ranges[blk->ally_idx];
                    for (int32_t k = 0; k < blk->blocking_count; k++) {
                        if (bar->blocking[k] == e->slot) {
                            bar->blocking[k] = bar->blocking[--blk->blocking_count];
                            break;
                        }
                    }
                    blk->block_used = blk->block_used > e->block_weight ? blk->block_used - e->block_weight : 0;
                    b->block_gen++;
                }
            }
            e->blocked_by = -1;
            ShKitBuffSpec cb = {0};
            cb.flags = SH_FLAG_NO_MOVE | SH_FLAG_DISARM | SH_FLAG_UNBLOCKABLE;
            sh_kit_add_buff(b, e->slot, u->slot, ckey, &cb);
        }
        for (int32_t j = 0; j < c->pass_count; j++) {
            if (!opa_valid_slot(b, c->pass_slots[j])) continue;
            ShUnit *e = &b->units[c->pass_slots[j]];
            if (e->alive && e->id == c->pass_ids[j]) {
                e->x = c->x; e->y = c->y;
                if (e->route_idx >= 0 && b->routes) {
                    b->routes[e->route_idx].plan_valid = false;
                    e->fast_walk_ready = false;
                }
            }
        }
        if (c->moved >= c->distance - 1e-9) {
            c->stopped = true;
            clemnt_free_passengers(b, c);
        }
        return;
    }
    /* Vortex slow + 1s erosion/phys pulse */
    int32_t foes[128];
    int32_t fn = sh_kit_enemies_in_radius(b, u->slot, c->x, c->y, 1.5, true, false, false, foes, 128);
    char vkey[40];
    snprintf(vkey, sizeof(vkey), "clemnt:vortex:%d", u->id);
    for (int32_t i = 0; i < fn; i++) {
        ShKitBuffSpec vs = {0};
        vs.move_mul = fmax(0.0, 1.0 + c->move_speed_debuff);
        sh_kit_add_timed_buff(b, foes[i], u->slot, vkey, 0.15, &vs);
    }
    c->vortex_acc += dt;
    if (c->vortex_acc >= 1.0 - 1e-9) {
        c->vortex_acc -= 1.0;
        ShOpKitState *st = sh_kit_state_unit(u);
        if (st) st->flags |= (SH_KIT_ST_FLAG_USER_BASE << 2);
        for (int32_t i = 0; i < fn; i++) {
            sh_kit_deal_elem(b, u->slot, foes[i], SH_ELEM_EROSION, c->water_elem, 0.0, SH_DMG_ELEMENTAL, NULL);
            if (b->units[foes[i]].alive) {
                ShKitDmgOpts o;
                sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, c->phys_scale);
                o.is_skill = true;
                o.is_dot = true;
                o.bypass_dodge = true;
                sh_kit_deal_damage(b, u->slot, foes[i], &o);
            }
        }
        if (st) st->flags &= ~(SH_KIT_ST_FLAG_USER_BASE << 2);
    }
}

static void clemnt_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    OpACarriage *c = &g_opa_carriages[u->slot % 64];
    if (c->active && c->battle == b && c->src_slot == u->slot) {
        clemnt_free_passengers(b, c);
        c->active = false;
    }
    opa_restore_range(b, u);
    opa_restore_profile(b, u);
}

static void clemnt_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_apply_range(b, u, OPA_GRID_CLEMNT_S3, 4);
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) {
        p->max_targets = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "attack@max_target", 3.0)));
        p->dmg_mul = sh_kit_bb(u, "attack@atk_scale", 1.50);
    }
}

static void clemnt_s3_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *no_ammo, void *ud) {
    (void)sk; (void)b; (void)u; (void)ud;
    if (no_ammo) *no_ammo = true; /* S3 attacks don't spend ammo; bombardments spend ammo */
}

static void clemnt_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    opa_restore_range(b, u);
    opa_restore_profile(b, u);
}

static void clemnt_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !(hc->amount > 0.0) || hc->dmg_type != SH_DMG_PHYS ||
        !opa_valid_slot(b, slot) || !opa_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *t = &b->units[hc->target_slot];
    if (t->side != SH_SIDE_ENEMY) return;
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!st || !rt || !sh_kit_skill_active(rt, slot)) return;
    if (st->flags & (SH_KIT_ST_FLAG_USER_BASE << 2)) return; /* skip recursive S2 splash / S3 bombard */

    if (st->i[0] == 2) {
        /* S2 attack splash: up to (max_target - 1) ground enemies within 1.1 collider radius take 1.0x ATK physical */
        int32_t extra = (int32_t)floor(sh_kit_bb(u, "attack@max_target", 5.0)) - 1;
        if (extra > 0) {
            int32_t foes[128];
            int32_t fn = opa_enemies_in_body_radius(b, slot, t->x, t->y, 1.1, false, true, foes, 128);
            st->flags |= (SH_KIT_ST_FLAG_USER_BASE << 2);
            int32_t hit = 0;
            for (int32_t i = 0; i < fn && hit < extra; i++) {
                if (foes[i] == t->slot) continue;
                ShKitDmgOpts o;
                sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 1.0);
                o.is_attack = true; o.is_skill = true; o.is_splash = true;
                sh_kit_deal_damage(b, slot, foes[i], &o);
                hit++;
            }
            st->flags &= ~(SH_KIT_ST_FLAG_USER_BASE << 2);
        }
    } else if (st->i[0] == 3) {
        /* S3 erosion rider: dealt * ep_damage_ratio */
        double er = sh_kit_bb(u, "attack@ep_damage_ratio", 0.35);
        if (er > 0.0 && t->alive) {
            sh_kit_deal_elem(b, slot, t->slot, SH_ELEM_EROSION, hc->amount * er, 0.0, SH_DMG_ELEMENTAL, NULL);
        }
    }
}

static void clemnt_bomb_cb(ShBattle *b, uint32_t sid, int32_t cnt, void *ud) {
    (void)sid; (void)cnt;
    int32_t packed = (int32_t)(intptr_t)ud;
    int32_t slot = packed & 0x3FF;
    int32_t r = (packed >> 10) & 0x3F;
    int32_t c = (packed >> 16) & 0x3F;
    if (!opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    double s3_sc = sh_kit_bb(u, "s3_atk_scale", 2.00);
    double ep_sc = sh_kit_bb(u, "ep_damage_scale", 1.20);
    double cached_atk = (st && st->f[2] > 0.0) ? st->f[2] : sh_unit_stats_fast(b, u)->atk;
    static const int32_t x5[5][2] = {{0,0},{1,0},{-1,0},{0,1},{0,-1}};
    if (st) st->flags |= (SH_KIT_ST_FLAG_USER_BASE << 2);
    for (int32_t i = 0; i < b->enemy_count; i++) {
        ShUnit *e = &b->units[b->enemy_slots[i]];
        if (!sh_kit_can_target_enemy(b, u, e, false, true, false)) continue;
        bool in_x5 = false;
        for (int32_t d = 0; d < 5; d++) {
            if (sh_body_on_tile(e, r + x5[d][0], c + x5[d][1])) { in_x5 = true; break; }
        }
        if (!in_x5) continue;
        ShKitDmgOpts o1;
        sh_kit_dmg_opts_default(&o1, SH_DMG_PHYS, 0.0);
        o1.flat_amount = cached_atk * s3_sc;
        o1.is_skill = true; o1.bypass_dodge = true;
        sh_kit_deal_damage(b, slot, e->slot, &o1);
        if (e->alive) {
            ShKitDmgOpts o2;
            sh_kit_dmg_opts_default(&o2, SH_DMG_ELEMENTAL, 0.0);
            o2.flat_amount = cached_atk * ep_sc;
            o2.elem_id = SH_ELEM_EROSION;
            o2.is_skill = true; o2.bypass_dodge = true;
            sh_kit_deal_damage(b, slot, e->slot, &o2);
        }
    }
    if (st) st->flags &= ~(SH_KIT_ST_FLAG_USER_BASE << 2);
}

static void clemnt_on_elem_burst(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->elem_id != SH_ELEM_EROSION || !opa_valid_slot(b, slot) || !opa_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!st || st->i[0] != 3 || !rt || !sh_kit_skill_active(rt, slot) || !sh_kit_unit_up(u)) return;
    ShSkillRuntime *sk = sh_kit_skill_rt(rt, slot);
    if (!sk || sk->ammo_left <= 0) return;
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY || sh_unit_is_flying_fast(b, e)) return;
    int32_t er = (int32_t)llround(e->y), ec = (int32_t)llround(e->x);
    int32_t tkey = er * SH_COLS + ec;
    /* Per-tile lock (projectile_life_time) */
    OpAUnitAux *aux = opa_aux_get(b, u, true);
    if (aux) {
        double lock_dur = sh_kit_bb(u, "projectile_life_time", 3.5);
        for (int32_t i = 0; i < aux->id_count; i++) {
            if (aux->ids[i] == tkey && aux->times[i] > b->time + 1e-9) return;
        }
        bool updated = false;
        for (int32_t i = 0; i < aux->id_count; i++) {
            if (aux->ids[i] == tkey || aux->times[i] <= b->time + 1e-9) {
                aux->ids[i] = tkey; aux->times[i] = b->time + lock_dur; updated = true; break;
            }
        }
        if (!updated && aux->id_count < 32) {
            aux->ids[aux->id_count] = tkey; aux->times[aux->id_count] = b->time + lock_dur; aux->id_count++;
        }
    }
    st->f[2] = sh_unit_stats_fast(b, u)->atk;
    int32_t packed = (slot & 0x3FF) | ((er & 0x3F) << 10) | ((ec & 0x3F) << 16);
    if (b->hooks) {
        for (int32_t n = 0; n < 3; n++) {
            sh_sched_after(b->hooks, b->time, 0.5 + (double)n, clemnt_bomb_cb,
                           (void *)(intptr_t)packed, slot, false);
        }
    }
    sh_kit_consume_ammo(rt, slot);
}

static void clemnt_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    /* T1 phys crit */
    if (hc->source_slot == slot && hc->dmg_type == SH_DMG_PHYS && opa_valid_slot(b, hc->target_slot)) {
        ShUnit *e = &b->units[hc->target_slot];
        if (e->side == SH_SIDE_ENEMY) {
            const ShUnitBase *eb = sh_unit_base_ro(b, e);
            bool def_down = eb && (sh_unit_stats_fast(b, e)->def < eb->def - 1e-9);
            double prob = def_down ? sh_kit_talent_bb(u, 0, "prob_special", 0.50) : sh_kit_talent_bb(u, 0, "prob_normal", 0.25);
            double sc = sh_kit_talent_bb(u, 0, "t1_atk_scale", 1.50);
            if (prob > 0.0 && sc > 1.0 && sh_rng_next(&b->rng) < prob) hc->amount *= sc;
        }
    }
    /* T2 forward half-plane / blocked damage resistance */
    if (hc->target_slot == slot && (hc->dmg_type == SH_DMG_PHYS || hc->dmg_type == SH_DMG_ARTS) &&
        opa_valid_slot(b, hc->source_slot)) {
        ShUnit *src = &b->units[hc->source_slot];
        int32_t dr = 0, dc = 0;
        sh_dir_vec((ShDir)u->dir, &dr, &dc);
        int32_t sr = (int32_t)llround(src->y), sc = (int32_t)llround(src->x);
        if (src->blocked_by == slot || ((sr - u->tile_r) * dr + (sc - u->tile_c) * dc) >= 0) {
            double res = sh_kit_talent_bb(u, 1, "damage_resistance_normal", 0.20);
            if (res > 0.0) hc->mul *= (1.0 - res);
        }
    }
}

static bool kit_char_4231_clemnt(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opa_sel_skill(ctx, "skchr_clemnt_1", "skchr_clemnt_2", "skchr_clemnt_3", 3);
    ctx->st->i[0] = sel;
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) { p->can_hit_fly = false; p->ground_only = true; }

    opa_hook(ctx, SH_HOOK_HIT, clemnt_on_hit, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_DAMAGED, clemnt_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_ELEMENT_BURST, clemnt_on_elem_burst, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            opa_sp_cost(u, 6.0), opa_init_sp(u, 0.0), true, NULL, clemnt_s1_atk, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.aspd = sh_kit_bb(u, "attack_speed", 40.0);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_CUSTOM_RANGE, SH_SP_TIME,
            opa_sp_cost(u, 30.0), opa_init_sp(u, 15.0), opa_dur(u, 18.0), &sb,
            clemnt_s2_start, clemnt_s2_end, clemnt_s2_tick, NULL);
        opa_set_trigger_grid(sk, OPA_GRID_CLEMNT_S2, 5);
    } else {
        int32_t ammo = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "trigger_time", 10.0)));
        ShSkillRuntime *sk = sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            opa_sp_cost(u, 40.0), opa_init_sp(u, 25.0), ammo, NULL,
            clemnt_s3_start, clemnt_s3_end, clemnt_s3_atk, NULL);
        opa_set_trigger_grid(sk, OPA_GRID_CLEMNT_S3, 4);
    }
    return true;
}

/* =========================================================================
 * 14. char_4228_closur — Closure (op-closur.js)
 *     Tactician Vanguard: Command Center summon (Reinforcements in its range),
 *     1.5x ATK vs Reinforcement-blocked enemies, TAC-X 0.85x dmg taken by
 *     Reinforcements from enemies they block, T2 Rhodes ops ATK%,
 *     S1 SP_FULL barrier + scaling DP, S2 SP_FULL DP + Reinforcement DEF/block +
 *     deploy refund, S3 SP_FULL periodic DP + rapid fire + slowdown stacks +
 *     ramping maxTargets.
 * ========================================================================= */

static bool closur_tile_in_base_range(int32_t sel, int32_t br, int32_t bc, int32_t r, int32_t c) {
    int32_t dr = abs(r - br), dc = abs(c - bc);
    if (sel == 1) return (dr + dc) <= 1;                       /* x-5 */
    if (sel == 2) return (dr <= 1 && dc <= 1);                 /* x-4 */
    return (dr == 0 && dc <= 2) || (dc == 0 && dr <= 2);       /* x-6 */
}

static bool closur_is_reinf(const ShBattle *b, int32_t owner_slot, int32_t ally_slot) {
    if (!b || !opa_valid_slot(b, owner_slot) || !opa_valid_slot(b, ally_slot)) return false;
    const ShUnit *a = &b->units[ally_slot];
    if (!sh_kit_unit_up(a) || a->kind == SH_KIND_DEVICE) return false;
    if (a->kind == SH_KIND_TOKEN && a->owner_slot == owner_slot) return true;
    const ShOpKitState *st = sh_kit_state_unit(&b->units[owner_slot]);
    int32_t sel = st ? st->i[0] : 3;
    for (int32_t i = 0; i < b->ally_count; i++) {
        const ShUnit *t = &b->units[b->ally_slots[i]];
        if (t->kind == SH_KIND_TOKEN && t->owner_slot == owner_slot && sh_kit_unit_up(t)) {
            if (closur_tile_in_base_range(sel, t->tile_r, t->tile_c, a->tile_r, a->tile_c)) return true;
        }
    }
    return false;
}

static void closur_add_range_key(ShAllyRange *ar, int32_t key) {
    if (!ar || key < 0 || key >= SH_TILES) return;
    uint64_t bit = UINT64_C(1) << (key & 63);
    if (ar->range_key_bits[key >> 6] & bit) return;
    ar->range_key_bits[key >> 6] |= bit;
    if (ar->range_key_count < SH_MAX_RANGE_CELLS) {
        ar->range_keys[ar->range_key_count++] = (uint16_t)key;
    }
}

static void closur_sync_extra_range(ShBattle *b, ShUnit *u, bool include_reinf_ranges) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges) return;
    sh_unit_refresh_range(b, u);
    ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    const ShOpKitState *st = sh_kit_state_unit(u);
    int32_t sel = st ? st->i[0] : 3;
    const ShGrid *g = sh_battle_grid_ro(b);
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t aslot = b->ally_slots[i];
        if (!closur_is_reinf(b, u->slot, aslot)) continue;
        const ShUnit *r = &b->units[aslot];
        /* Blocked enemies' tiles */
        if (r->blocking_count > 0 && r->ally_idx >= 0) {
            const ShAllyRange *rar = &b->ally_ranges[r->ally_idx];
            for (int32_t k = 0; k < r->blocking_count; k++) {
                int32_t es = rar->blocking[k];
                if (opa_valid_slot(b, es) && b->units[es].alive && b->units[es].blocked_by == aslot) {
                    int32_t er = (int32_t)floor(b->units[es].y + 0.5);
                    int32_t ec = (int32_t)floor(b->units[es].x + 0.5);
                    if (er >= 0 && er < SH_ROWS && ec >= 0 && ec < SH_COLS) {
                        closur_add_range_key(ar, er * SH_COLS + ec);
                    }
                }
            }
        }
        if (!include_reinf_ranges) continue;
        /* S3: Command Center's skill-grid + every Reinforcement's own base range */
        if (r->kind == SH_KIND_TOKEN && r->owner_slot == u->slot && g) {
            for (int32_t dr = -2; dr <= 2; dr++) {
                for (int32_t dc = -2; dc <= 2; dc++) {
                    int32_t rr = r->tile_r + dr, cc = r->tile_c + dc;
                    if (!sh_grid_in_rect(g, rr, cc)) continue;
                    if (closur_tile_in_base_range(sel, r->tile_r, r->tile_c, rr, cc)) {
                        closur_add_range_key(ar, rr * SH_COLS + cc);
                    }
                }
            }
        } else if (r->ally_idx >= 0 && r != u && g) {
            /* Only union Reinforcement's OWN base range (from rel_range_rc), never its S3 extraRangeKeys! */
            const ShAllyRange *rar = &b->ally_ranges[r->ally_idx];
            for (int32_t k = 0; k < rar->rel_range_count; k++) {
                int32_t or_ = 0, oc_ = 0;
                sh_rotate_offset((int32_t)rar->rel_range_rc[k * 2], (int32_t)rar->rel_range_rc[k * 2 + 1],
                                 (ShDir)r->dir, &or_, &oc_);
                int32_t rr = r->tile_r + or_, cc = r->tile_c + oc_;
                if (sh_grid_in_rect(g, rr, cc)) {
                    closur_add_range_key(ar, rr * SH_COLS + cc);
                }
            }
        }
    }
}

static void closur_spawn_base(ShKitRuntime *rt, ShBattle *b, ShUnit *u) {
    if (!rt || !b || !sh_kit_unit_up(u)) return;
    /* Check both placed and spawned Command Center tokens owned by u */
    for (int32_t i = 0; i < b->ally_count; i++) {
        const ShUnit *t = &b->units[b->ally_slots[i]];
        if (t->kind == SH_KIND_TOKEN && t->owner_slot == u->slot && sh_kit_unit_up(t)) return;
    }
    if (sh_kit_count_tokens(rt, u->slot, SH_TOK_SUMMON_MELEE) > 0) return;
    int32_t tr = -1, tc = -1;
    if (!sh_kit_free_tile_around(b, u, false, true, &tr, &tc)) return;
    ShTokenSpec sp;
    sh_token_spec_init(&sp, SH_TOK_SUMMON_MELEE);
    snprintf(sp.token_id, sizeof(sp.token_id), "token_10066_closur_ourbase");
    sp.ground = true;
    sp.deploy_limit = 1;
    sp.leaves_with_owner = true;
    sp.respawn_delay = 15.0;
    sp.base.max_hp = 2500.0;
    sp.base.atk = 0.0;
    sp.base.def = 400.0;
    sp.base.res = 10.0;
    sp.base.block_cnt = 2.0;
    sp.profile.no_attack = true;
    int32_t tslot = sh_kit_spawn_token(rt, u->slot, "token_10066_closur_ourbase", tr, tc, (ShDir)u->dir, &sp);
    if (opa_valid_slot(b, tslot)) {
        ShKitBuffSpec bf = {0}; bf.flags = SH_FLAG_NO_HEAL; bf.persist = true;
        sh_kit_add_buff(b, tslot, u->slot, "closur:base", &bf);
    }
}

static void closur_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShOpKitState *st = sh_kit_state_unit(u);
    int32_t uses = st ? st->i[1]++ : 0;
    double cost = sh_kit_bb(u, "cost", 8.0) + (double)uses * sh_kit_bb(u, "cost_per_add", 2.0);
    double max_c = sh_kit_bb(u, "cost_add_max", 14.0);
    if (cost > max_c) cost = max_c;
    double dur = opa_dur(u, 8.0);
    if (rt && cost > 0.0) sh_kit_begin_dp_gen(rt, u->slot, dur / cost, (int32_t)floor(cost), 1.0);
    int32_t layers = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "shield_cnt", 1.0)));
    char key[40];
    snprintf(key, sizeof(key), "closur:s1:%d", u->id);
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t aslot = b->ally_slots[i];
        if (closur_is_reinf(b, u->slot, aslot)) {
            sh_kit_add_barrier(b, aslot, u->slot, key, layers, INFINITY, 0u);
        }
    }
}

static void closur_s1_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) sh_kit_tick_dp_gen(rt, b, u->slot, dt);
}

static void closur_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) sh_kit_end_dp_gen(rt, b, u->slot, reason);
}

static void closur_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) p->max_targets = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "attack@max_target", 2.0)));
    double c0 = sh_kit_bb(u, "cost", 4.0);
    if (c0 > 0.0) sh_kit_add_dp(b, u->slot, c0);
    double cp = sh_kit_bb(u, "cost_period", 15.0);
    double step = sh_kit_bb(u, "closur_s_2[add_cost_period].cost", 1.0);
    double iv = sh_kit_bb(u, "closur_s_2[add_cost_period].interval", 2.0);
    if (rt && cp > 0.0 && step > 0.0) sh_kit_begin_dp_gen(rt, u->slot, iv, (int32_t)floor(cp / step), step);
}

static void closur_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) sh_kit_tick_dp_gen(rt, b, u->slot, dt);
    char key[40];
    snprintf(key, sizeof(key), "closur:s2:%d", u->id);
    ShKitBuffSpec rb = {0};
    rb.def_pct = sh_kit_bb(u, "def", 0.60);
    rb.block_cnt = sh_kit_bb(u, "block_cnt", 1.0);
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t aslot = b->ally_slots[i];
        sh_kit_hold_buff(b, aslot, u->slot, key, closur_is_reinf(b, u->slot, aslot), &rb);
    }
    closur_sync_extra_range(b, u, false);
}

static void closur_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) sh_kit_end_dp_gen(rt, b, u->slot, reason);
    char key[40];
    snprintf(key, sizeof(key), "closur:s2:%d", u->id);
    for (int32_t i = 0; i < b->ally_count; i++) sh_kit_remove_buff_tag(b, b->ally_slots[i], key);
    opa_restore_profile(b, u);
    sh_unit_refresh_range(b, u);
}

static void closur_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) p->dmg_mul = sh_kit_bb(u, "attack@atk_scale", 1.25);
    double cp = sh_kit_bb(u, "cost_period", 18.0);
    double step = sh_kit_bb(u, "closur_s_3[add_cost_period].cost", 1.0);
    double iv = sh_kit_bb(u, "closur_s_3[add_cost_period].interval", 1.66);
    if (rt && cp > 0.0 && step > 0.0) sh_kit_begin_dp_gen(rt, u->slot, iv, (int32_t)floor(cp / step), step);
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) { st->i[2] = 0; st->i[3] = 0; st->i[4] = u->stat_attacks; }
    closur_sync_extra_range(b, u, true);
}

static void closur_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) sh_kit_tick_dp_gen(rt, b, u->slot, dt);
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st && u->stat_attacks > st->i[4]) {
        int32_t delta = u->stat_attacks - st->i[4];
        st->i[4] = u->stat_attacks;
        int32_t trig = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "attack_trigger_cnt", 9.0)));
        int32_t max_tr = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "max_trigger_cnt", 6.0)));
        st->i[2] += delta;
        while (st->i[2] >= trig && st->i[3] < max_tr) {
            st->i[2] -= trig;
            st->i[3]++;
            ShKitBuffSpec mb = {0}; mb.max_targets = (double)st->i[3];
            sh_kit_add_buff(b, u->slot, u->slot, "closur:s3", &mb);
        }
    }
    closur_sync_extra_range(b, u, true);
}

static void closur_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) sh_kit_end_dp_gen(rt, b, u->slot, reason);
    sh_kit_remove_buff_tag(b, u->slot, "closur:s3");
    opa_restore_profile(b, u);
    sh_unit_refresh_range(b, u);
}

static void closur_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    /* Trait: 1.5x vs enemies blocked by Reinforcement */
    if (hc->source_slot == slot && opa_valid_slot(b, hc->target_slot)) {
        ShUnit *e = &b->units[hc->target_slot];
        if (e->side == SH_SIDE_ENEMY && e->blocked_by >= 0 && closur_is_reinf(b, slot, e->blocked_by)) {
            hc->amount *= sh_kit_trait_bb(u, "atk_scale", 1.5);
        }
        /* S3 slowdown stacking */
        ShOpKitState *st = sh_kit_state_unit(u);
        ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
        if (st && st->i[0] == 3 && rt && sh_kit_skill_active(rt, slot) && e->side == SH_SIDE_ENEMY) {
            double step = sh_kit_bb(u, "attack@slow_down", 0.08);
            double cap  = sh_kit_bb(u, "attack@slow_down_max", 0.50);
            double dur  = sh_kit_bb(u, "attack@slow_down_time", 3.0);
            if (step > 0.0 && dur > 0.0) {
                int32_t max_st = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "attack@max_stack_cnt", 10.0)));
                char skey[40];
                snprintf(skey, sizeof(skey), "closur:sc:%d", u->id);
                int32_t bid = sh_unit_find_buff(b, e, sh_key_hash(skey));
                int32_t cur_st = (bid >= 0 && b->buff_pool) ? (int32_t)floor(b->buff_pool[bid].value + 0.5) : 0;
                int32_t next_st = cur_st + 1;
                if (next_st > max_st) next_st = max_st;
                ShKitBuffSpec ctr = {0}; ctr.value = (double)next_st;
                sh_kit_add_timed_buff(b, e->slot, slot, skey, dur, &ctr);
                double v = fmin(cap > 0.0 ? cap : 0.80, step * (double)next_st);
                ShKitBuffSpec sl = {0};
                sl.move_mul = fmax(0.0, 1.0 - v);
                sl.bat_pct = v < 0.99 ? (v / (1.0 - v)) : 99.0;
                sl.value = v;
                ShBuff bf;
                sh_kit_buff_spec_to_buff(&sl, "slowdown", dur, slot, &bf);
                bf.value = v;
                sh_unit_apply_strongest(b, e, &bf);
            }
        }
    }
    /* TAC-X: Reinforcements take damage_scale from enemies they block (hidden talent[2]) */
    double guard = opa_hidden_bb(sh_kit_runtime_for_battle(b), u, "damage_scale", 1.0);
    if (guard != 1.0 && opa_valid_slot(b, hc->source_slot) && opa_valid_slot(b, hc->target_slot)) {
        ShUnit *src = &b->units[hc->source_slot];
        if (src->side == SH_SIDE_ENEMY && src->blocked_by == hc->target_slot &&
            closur_is_reinf(b, slot, hc->target_slot)) {
            hc->mul *= guard;
        }
    }
}

static void closur_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (hc->unit_slot == slot) {
        ShOpKitState *st = sh_kit_state_unit(u);
        if (st) st->i[1] = 0;
        closur_spawn_base(rt, b, u);
        return;
    }
    /* S2 deploy DP refund inside base range */
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st && st->i[0] == 2 && rt && sh_kit_skill_active(rt, slot) && hc->value < 0.5 &&
        opa_valid_slot(b, hc->unit_slot)) {
        ShUnit *a = &b->units[hc->unit_slot];
        if (a->kind == SH_KIND_OP && a->player_idx == u->player_idx && closur_is_reinf(b, slot, a->slot)) {
            const ShUnitBase *ab = sh_unit_base_ro(b, a);
            double ret = sh_kit_bb(u, "cost_return", 0.40);
            if (ab && ret > 0.0) sh_kit_add_dp(b, slot, ceil(ab->cost * ret - 1e-9));
        }
    }
}

static void closur_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!st || !rt || !sh_kit_unit_up(u)) return;
    if (st->i[5] != u->deploy_seq) {
        st->i[5] = u->deploy_seq;
        st->i[1] = 0;
        closur_spawn_base(rt, b, u);
    }
}

static bool kit_char_4228_closur(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opa_sel_skill(ctx, "skchr_closur_1", "skchr_closur_2", "skchr_closur_3", 3);
    ctx->st->i[0] = sel;
    ctx->st->i[4] = u->stat_attacks;
    ctx->st->i[5] = -1;

    /* T2 Rhodes Island ops ATK% */
    double rh_atk = sh_kit_talent_bb(u, 1, "atk", 0.04);
    if (rh_atk > 0.0) {
        for (int32_t i = 0; i < b->ally_count; i++) {
            ShUnit *a = &b->units[b->ally_slots[i]];
            if (a->kind == SH_KIND_OP && a->player_idx == u->player_idx && opa_is_rhodes_op(a)) {
                ShKitBuffSpec rb = {0}; rb.atk_pct = rh_atk; rb.persist = true;
                sh_kit_add_buff(b, a->slot, u->slot, "talent:closur:rhodes", &rb);
            }
        }
    }

    closur_spawn_base(ctx->rt, b, u);
    opa_hook(ctx, SH_HOOK_TICK, closur_on_tick, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_HIT, closur_on_hit, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_DEPLOY, closur_on_deploy, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            opa_sp_cost(u, 22.0), opa_init_sp(u, 10.0), opa_dur(u, 8.0), NULL,
            closur_s1_start, closur_s1_end, closur_s1_tick, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.70);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            opa_sp_cost(u, 38.0), opa_init_sp(u, 20.0), opa_dur(u, 30.0), &sb,
            closur_s2_start, closur_s2_end, closur_s2_tick, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", -0.5), opa_base_bat(b, u, 1.0), false);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            opa_sp_cost(u, 45.0), opa_init_sp(u, 25.0), opa_dur(u, 30.0), &sb,
            closur_s3_start, closur_s3_end, closur_s3_tick, NULL);
    }
    return true;
}

/* =========================================================================
 * 15. char_113_cqbw — W (op-cqbw.js)
 *     Artilleryman Sniper: 1.0 splash, ART-X 1.1x vs blocked, ART-Y 100 DEF ignore,
 *     T1 Ambush (after 10s/8s 60% dodge + taunt -1; ART-Y stg3 stacking ATK
 *     reset on dmg), T2 Insult to Injury (stunned enemies in range take 1.21/1.27x
 *     phys; ART-X stg2+ SP on kill), S1 1.2-radius stun grenade, S2 plants Mines,
 *     S3 D12 delayed 3s bombs on highest-HP enemies.
 * ========================================================================= */

static void cqbw_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *no_ammo, void *ud) {
    (void)sk; (void)no_ammo; (void)ud;
    int32_t tgts[2];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, tgts) <= 0) return;
    ShUnit *main = &b->units[tgts[0]];
    double sc = sh_kit_bb(u, "atk_scale", 3.00);
    double stun = sh_kit_bb(u, "stun", 2.5);
    int32_t foes[128];
    int32_t fn = sh_kit_enemies_in_radius(b, u->slot, main->x, main->y, 1.2, true, false, false, foes, 128);
    for (int32_t i = 0; i < fn; i++) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
        o.is_attack = true;
        o.is_skill = true;
        o.is_splash = (foes[i] != main->slot);
        sh_kit_deal_damage(b, u->slot, foes[i], &o);
        if (stun > 0.0 && b->units[foes[i]].alive) sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_STUN, stun, 0.0);
    }
}

static void cqbw_s2_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *no_ammo, void *ud) {
    (void)sk; (void)no_ammo; (void)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!rt || !sh_kit_unit_up(u) || u->ally_idx < 0 || !b->ally_ranges) return;
    const ShGrid *g = sh_battle_grid_ro(b);
    const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    int32_t best_r = -1, best_c = -1;
    double best_d = 1e9;
    /* Priority 1: free deployable tile containing a ground enemy (by target order); else nearest to ground enemy */
    int32_t gfoes[SH_MAX_ENEMIES];
    int32_t gn = 0;
    for (int32_t ei = 0; ei < b->enemy_count; ei++) {
        int32_t es = b->enemy_slots[ei];
        if (sh_kit_can_target_enemy(b, u, &b->units[es], false, true, false)) gfoes[gn++] = es;
    }
    if (gn > 1) sh_kit_sort_targets(b, u->slot, gfoes, gn, SH_SORT_NEAREST_GOAL);
    for (int32_t gi = 0; gi < gn && best_r < 0; gi++) {
        ShUnit *e = &b->units[gfoes[gi]];
        int32_t er = (int32_t)floor(e->y + 0.5), ec = (int32_t)floor(e->x + 0.5);
        int32_t ek = er * SH_COLS + ec;
        if (ek < 0 || ek >= SH_TILES || !(ar->range_key_bits[ek >> 6] & (UINT64_C(1) << (ek & 63)))) continue;
        if (!g || !sh_grid_in_rect(g, er, ec) || !sh_grid_can_stand(g, er, ec, true)) continue;
        if (b->occ[ek] >= 0 && b->units[b->occ[ek]].alive) continue;
        best_r = er; best_c = ec;
    }
    if (best_r < 0) {
        for (int32_t i = 0; i < ar->range_key_count; i++) {
            int32_t k = ar->range_keys[i];
            int32_t r = k / SH_COLS, c = k % SH_COLS;
            if (!g || !sh_grid_in_rect(g, r, c) || !sh_grid_can_stand(g, r, c, true)) continue;
            if (b->occ[k] >= 0 && b->units[b->occ[k]].alive) continue;
            double d = 1e6;
            for (int32_t gi = 0; gi < gn; gi++) {
                ShUnit *e = &b->units[gfoes[gi]];
                double ed = sh_hypot(e->x - (double)c, e->y - (double)r);
                if (ed < d) d = ed;
            }
            if (d < best_d - 1e-9) { best_d = d; best_r = r; best_c = c; }
        }
    }
    if (best_r >= 0) {
        double sc = sh_kit_bb(u, "atk_scale", 2.80);
        double stun = sh_kit_bb(u, "stun", 2.2);
        sh_kit_spawn_mine(rt, u->slot, best_r, best_c, sc, SH_DMG_PHYS, 1.35, SH_STATUS_STUN, stun, 0.0, 0.0);
    }
}

static void cqbw_s3_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *no_ammo, void *ud) {
    (void)sk; (void)no_ammo; (void)ud;
    int32_t max_t = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "max_target", 4.0)));
    int32_t tgts[8];
    int32_t tn = sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_HIGHEST_HP, max_t > 8 ? 8 : max_t, true, false, tgts);
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    double cached = us->atk * us->atk_scale_mul;
    double sc = sh_kit_bb(u, "atk_scale", 3.10);
    double stun = sh_kit_bb(u, "stun", 5.0);
    double bmul = sh_kit_trait_bb(u, "atk_scale", 1.0);
    for (int32_t i = 0; i < tn; i++) {
        int32_t idx = -1;
        for (int32_t j = 0; j < OPA_BOMB_CAP; j++) {
            if (!g_opa_wbombs[j].active || g_opa_wbombs[j].battle != b) { idx = j; break; }
        }
        if (idx < 0) idx = i % OPA_BOMB_CAP;
        ShUnit *e = &b->units[tgts[i]];
        g_opa_wbombs[idx] = (OpAWBomb){
            true, b, u->slot, u->id, e->slot, e->id, e->x, e->y,
            b->time + 3.0, cached, sc, stun, bmul
        };
    }
}

static void cqbw_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    double dt = hc ? hc->dt : SH_TICK;

    /* T1 Ambush timer & ART-Y stage 3 ramp */
    if (st && sh_kit_unit_up(u)) {
        st->f[0] += dt;
        double iv = sh_kit_talent_bb(u, 0, "interval", 10.0);
        if (!(st->flags & SH_KIT_ST_FLAG_TRIGGERED) && st->f[0] >= iv - 1e-9) {
            st->flags |= SH_KIT_ST_FLAG_TRIGGERED;
            ShKitBuffSpec ab = {0};
            ab.dodge_phys = sh_kit_talent_bb(u, 0, "prob", 0.60);
            ab.dodge_arts = ab.dodge_phys;
            ab.taunt = sh_kit_talent_bb(u, 0, "taunt_level", -1.0);
            sh_kit_add_buff(b, slot, slot, "talent:cqbw:ambush", &ab);
        }
        double per = sh_kit_talent_bb(u, 2, "atk", 0.0);
        int32_t cap = (int32_t)floor(sh_kit_talent_bb(u, 2, "max_stack_cnt", 0.0));
        if (per > 0.0 && cap > 0) {
            st->f[1] += dt;
            if (st->f[1] >= 1.0 - 1e-9) {
                st->f[1] -= 1.0;
                ShKitBuffSpec rb = {0};
                rb.atk_pct = per;
                rb.refresh = SH_REFRESH_STACK;
                rb.stacks = 1;
                rb.max_stacks = cap;
                sh_kit_add_buff(b, slot, slot, "talent:cqbw:ramp", &rb);
            }
        }
    }

    /* S3 D12 bombs */
    for (int32_t i = 0; i < OPA_BOMB_CAP; i++) {
        OpAWBomb *wb = &g_opa_wbombs[i];
        if (!wb->active || wb->battle != b || wb->src_slot != slot) continue;
        bool gone = true;
        if (opa_valid_slot(b, wb->target_slot)) {
            ShUnit *e = &b->units[wb->target_slot];
            if (e->alive && e->id == wb->target_id && !e->hidden) {
                uint64_t ef = sh_unit_stats_fast(b, e)->flags;
                if (!(ef & SH_FLAG_INVULNERABLE) || !(ef & SH_FLAG_UNTARGETABLE)) {
                    wb->x = e->x; wb->y = e->y;
                    gone = false;
                }
            }
        }
        if (gone || b->time >= wb->detonate_at - 1e-9) {
            wb->active = false;
            double mul = sh_kit_unit_up(u) ? wb->blocked_mul : 1.0;
            int32_t foes[128];
            int32_t fn = sh_kit_enemies_in_radius(b, slot, wb->x, wb->y, 1.2, true, false, false, foes, 128);
            if (st) st->flags |= (SH_KIT_ST_FLAG_USER_BASE << 2); /* suppress double ART-X in cqbw_on_hit */
            for (int32_t k = 0; k < fn; k++) {
                ShUnit *v = &b->units[foes[k]];
                double m = (mul != 1.0 && v->blocked_by >= 0) ? mul : 1.0;
                ShKitDmgOpts o;
                sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 0.0);
                o.flat_amount = wb->cached_atk * wb->scale * m;
                o.is_skill = true;
                sh_kit_deal_damage(b, slot, v->slot, &o);
                if (wb->stun_dur > 0.0 && v->alive) sh_kit_apply_status(b, v->slot, slot, SH_STATUS_STUN, wb->stun_dur, 0.0);
            }
            if (st) st->flags &= ~(SH_KIT_ST_FLAG_USER_BASE << 2);
        }
    }
}

static void cqbw_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opa_valid_slot(b, slot) || !opa_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY) return;
    ShOpKitState *st = sh_kit_state_unit(u);
    /* ART-X 1.1x vs blocked enemies (skip on D12 burst which already applied blocked_mul) */
    if (hc->source_slot == slot && e->blocked_by >= 0 && hc->dmg_type != SH_DMG_ELEMENTAL &&
        !(st && (st->flags & (SH_KIT_ST_FLAG_USER_BASE << 2)))) {
        double blk = sh_kit_trait_bb(u, "atk_scale", 1.0);
        if (blk != 1.0) hc->amount *= blk;
    }
    /* T2 stunned enemy in W's range takes damage_scale phys (strongest W only — never stacks across multiple W's!) */
    if (hc->dmg_type == SH_DMG_PHYS && sh_kit_unit_up(u) && opa_has_status(b, e, SH_STATUS_STUN) &&
        opa_enemy_in_unit_range(b, u, e)) {
        double my_sc = sh_kit_talent_bb(u, 1, "damage_scale", 1.21);
        if (my_sc > 1.0) {
            ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
            bool best = true;
            if (rt) {
                for (int32_t i = 0; i < b->ally_count; i++) {
                    int32_t as = b->ally_slots[i];
                    if (as == slot || !opa_valid_slot(b, as)) continue;
                    ShUnit *other = &b->units[as];
                    if (!sh_kit_unit_up(other)) continue;
                    if (strcmp(rt->states[as].char_id, "char_113_cqbw") != 0) continue;
                    if (!opa_enemy_in_unit_range(b, other, e)) continue;
                    double osc = sh_kit_talent_bb(other, 1, "damage_scale", 1.21);
                    if (osc > my_sc + 1e-9 || (fabs(osc - my_sc) <= 1e-9 && as < slot)) {
                        best = false;
                        break;
                    }
                }
            }
            if (best) hc->mul *= my_sc;
        }
    }
}

static void cqbw_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (hc->target_slot == slot && hc->amount > 0.0) {
        sh_kit_remove_buff_tag(b, slot, "talent:cqbw:ramp");
        return;
    }
    /* ART-X stage 2+: SP on kill */
    double sp = sh_kit_talent_bb(u, 1, "sp", 0.0);
    if (sp > 0.0 && opa_valid_slot(b, hc->target_slot)) {
        ShUnit *e = &b->units[hc->target_slot];
        if (e->side == SH_SIDE_ENEMY && e->hp <= 0.0 && sh_kit_unit_up(u)) {
            bool mine_kill = opa_valid_slot(b, hc->source_slot) && b->units[hc->source_slot].kind == SH_KIND_TOKEN &&
                             b->units[hc->source_slot].owner_slot == slot;
            if (mine_kill || (hc->source_slot == slot && opa_enemy_in_unit_range(b, u, e))) {
                ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
                if (rt) sh_kit_grant_sp(rt, slot, sp, SH_SP_REASON_IGNORE_LOCK);
            }
        }
    }
}

static void cqbw_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opa_valid_slot(b, slot)) return;
    ShOpKitState *st = sh_kit_state_unit(&b->units[slot]);
    if (st) {
        st->f[0] = 0.0;
        st->f[1] = 0.0;
        st->flags &= ~SH_KIT_ST_FLAG_TRIGGERED;
    }
}

static void cqbw_on_death(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) sh_kit_despawn_tokens(rt, slot, SH_TOK_MINE_TRAP);
}

static bool kit_char_113_cqbw(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opa_sel_skill(ctx, "skchr_cqbw_1", "skchr_cqbw_2", "skchr_cqbw_3", 3);
    ctx->st->i[0] = sel;
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) { p->splash_radius = 1.0; p->can_hit_fly = true; }

    double pen = sh_kit_trait_bb(u, "def_penetrate_fixed", opa_is_mod(ctx, "equip_2") ? 100.0 : 0.0);
    if (pen > 0.0) {
        ShKitBuffSpec sp = {0}; sp.def_ignore_flat = pen; sp.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "trait:cqbw:pierce", &sp);
    }

    opa_hook(ctx, SH_HOOK_DEPLOY, cqbw_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_TICK, cqbw_on_tick, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_HIT, cqbw_on_hit, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_DAMAGED, cqbw_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_DEATH, cqbw_on_death, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShSkillRuntime *sk = sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opa_sp_cost(u, 16.0), opa_init_sp(u, 0.0), true, NULL, cqbw_s1_atk, NULL);
        if (sk) sk->manual = true;
    } else if (sel == 2) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opa_sp_cost(u, 8.0), opa_init_sp(u, 0.0), true, NULL, cqbw_s2_atk, NULL);
    } else {
        ShSkillRuntime *sk = sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opa_sp_cost(u, 33.0), opa_init_sp(u, 20.0), true, NULL, cqbw_s3_atk, NULL);
        if (sk) sk->manual = true;
    }
    return true;
}

/* =========================================================================
 * 16. char_1502_crosly — Crownslayer (op-crosly.js)
 *     Executor Specialist: EXE-Y lonely 4-adj ATK%, T1 Smoke hit-rate cut
 *     during any skill (x-4, x-1 in S3, scaled in S2), T2 phys dmg mul vs
 *     enemies that haven't damaged her (+ EXE-Y stg2+ stun duration mul),
 *     S1/S2/S3 deploy-duration skills (S1 ATK+dodge, S2 taunt -1 + end blast,
 *     S3 stealth + block 0 + every 2s 2-hit stun strike on unmarked enemy in x-1).
 * ========================================================================= */

static void crosly_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) p->no_attack = true;
}

static void crosly_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)ud;
    opa_restore_profile(b, u);
    if (reason != SH_SK_END_DURATION || !opa_unit_can_act(b, u)) return;
    double sc = sh_kit_bb(u, "attack@atk_scale_s2", 3.20);
    if (!(sc > 0.0)) return;
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
    o.is_skill = true;
    sh_kit_deal_in_range(b, u->slot, OPA_GRID_X4, 9, &o, false, true, 0, NULL);
}

static void crosly_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_release_blocked(b, u);
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) p->no_attack = true;
    OpAUnitAux *aux = opa_aux_get(b, u, true);
    if (aux) { aux->af[0] = b->time; aux->id_count = 0; }
}

static void crosly_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)dt; (void)ud;
    OpAUnitAux *aux = opa_aux_get(b, u, false);
    if (!aux || !opa_unit_can_act(b, u)) return;
    if (b->time + 1e-9 < aux->af[0]) return;
    int32_t foes[128];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, OPA_GRID_X1, 13, false, true, false, foes, 128);
    sh_kit_sort_targets(b, u->slot, foes, fn, SH_SORT_NEAREST_GOAL);
    int32_t pick = -1;
    for (int32_t i = 0; i < fn; i++) {
        int32_t eid = b->units[foes[i]].id;
        bool marked = false;
        for (int32_t j = 0; j < aux->id_count; j++) {
            if (aux->ids[j] == eid && aux->times[j] > b->time + 1e-9) { marked = true; break; }
        }
        if (!marked) { pick = foes[i]; break; }
    }
    if (pick < 0) return;
    double cd = fmax(0.1, sh_kit_bb(u, "attack@s3_cd", 2.0));
    double sc = sh_kit_bb(u, "attack@atk_scale_s3", 1.80);
    int32_t hits = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "attack@times", 2.0)));
    double stun = sh_kit_bb(u, "attack@stun", 2.5);
    double mdur = sh_kit_bb(u, "mark_duration", 6.0);
    aux->af[0] = b->time + cd;
    for (int32_t h = 0; h < hits && b->units[pick].alive; h++) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
        o.is_attack = true;
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, pick, &o);
    }
    if (stun > 0.0 && b->units[pick].alive) sh_kit_apply_status(b, pick, u->slot, SH_STATUS_STUN, stun, 0.0);
    /* Mark target */
    int32_t eid = b->units[pick].id;
    bool upd = false;
    for (int32_t j = 0; j < aux->id_count; j++) {
        if (aux->ids[j] == eid) { aux->times[j] = b->time + mdur; upd = true; break; }
    }
    if (!upd && aux->id_count < 32) { aux->ids[aux->id_count] = eid; aux->times[aux->id_count] = b->time + mdur; aux->id_count++; }
}

static void crosly_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    opa_restore_profile(b, u);
}

static void crosly_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    double lonely = sh_kit_trait_bb(u, "atk", 0.0);
    if (lonely > 0.0) {
        ShKitBuffSpec lb = {0}; lb.atk_pct = lonely;
        sh_kit_hold_buff(b, slot, slot, "trait:crosly:lonely", opa_no_operator_beside(b, u), &lb);
    }
}

static bool crosly_is_fresh(const OpAUnitAux *aux, int32_t enemy_id) {
    if (!aux) return true;
    for (int32_t i = 0; i < aux->ai[0] && i < 16; i++) {
        if (aux->ai[1 + i] == enemy_id) return false;
    }
    return true;
}

static void crosly_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->target_slot != slot || hc->dmg_type == SH_DMG_ELEMENTAL ||
        !opa_valid_slot(b, hc->source_slot)) return;
    ShUnit *e = &b->units[hc->source_slot];
    if (e->side != SH_SIDE_ENEMY) return;
    OpAUnitAux *aux = opa_aux_get(b, &b->units[slot], true);
    if (!aux || !crosly_is_fresh(aux, e->id)) return;
    if (aux->ai[0] < 15) { aux->ai[1 + aux->ai[0]] = e->id; aux->ai[0]++; }
}

static void crosly_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || hc->dmg_type != SH_DMG_PHYS || !opa_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY || sh_unit_is_flying_fast(b, e)) return;
    OpAUnitAux *aux = opa_aux_get(b, u, false);
    if (crosly_is_fresh(aux, e->id)) {
        double ds = sh_kit_talent_bb(u, 1, "damage_scale", 1.22);
        if (ds != 1.0) hc->mul *= ds;
    }
}

static void crosly_on_before_status(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || hc->status != SH_STATUS_STUN || !opa_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY) return;
    double osr = opa_hidden_bb(sh_kit_runtime_for_battle(b), u, "one_minus_status_resistance", 0.0);
    OpAUnitAux *aux = opa_aux_get(b, u, false);
    if (osr > 0.0 && crosly_is_fresh(aux, e->id)) hc->duration *= fabs(1.0 + osr);
}

static void crosly_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    OpAUnitAux *aux = opa_aux_get(b, u, true);
    if (aux) aux->ai[0] = 0; /* reset fresh-enemy set on deploy */
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShSkillRuntime *sk = rt ? sh_kit_skill_rt(rt, slot) : NULL;
    if (sk && !sk->active && sh_kit_unit_up(u)) sh_skill_rt_cast(sk, b, u);
}

static bool kit_char_1502_crosly(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opa_sel_skill(ctx, "skchr_crosly_1", "skchr_crosly_2", "skchr_crosly_3", 3);
    ctx->st->i[0] = sel;
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) { p->can_hit_fly = false; p->ground_only = true; }

    /* T1 Smoke hit-rate cut */
    opa_register_miss_src(b, OPA_MISS_CROSLY, u,
        fabs(sh_kit_talent_bb(u, 0, "damage_hitrate_physical", -0.20)),
        fabs(sh_kit_talent_bb(u, 0, "damage_hitrate_magical", -0.20)),
        sh_kit_bb(u, "talent_scale", 1.5));
    opa_hook(ctx, SH_HOOK_DEPLOY, crosly_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    if (sh_kit_once(ctx->rt, "opa:miss_hook")) {
        opa_hook(ctx, SH_HOOK_HIT, opa_miss_on_hit, NULL, 280, false);
    }
    opa_hook(ctx, SH_HOOK_HIT, crosly_on_hit, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_DAMAGED, crosly_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_BEFORE_STATUS, crosly_on_before_status, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_TICK, crosly_on_tick, (void *)(intptr_t)u->slot, 0, false);

    ShSkillRuntime *sk = NULL;
    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.60);
        sb.dodge_phys = sh_kit_bb(u, "prob", 0.50);
        sb.dodge_arts = sb.dodge_phys;
        sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_NEVER, SH_SP_NONE,
            0.0, 0.0, opa_dur(u, 10.0), &sb, NULL, NULL, NULL, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.taunt = sh_kit_bb(u, "taunt_level", -1.0);
        sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_NEVER, SH_SP_NONE,
            0.0, 0.0, opa_dur(u, 8.0), &sb, crosly_s2_start, crosly_s2_end, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.flags = SH_FLAG_STEALTH;
        sb.block_cnt = -99.0;
        sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_NEVER, SH_SP_NONE,
            0.0, 0.0, opa_dur(u, 16.0), &sb, crosly_s3_start, crosly_s3_end, crosly_s3_tick, NULL);
    }
    if (sk && sh_kit_unit_up(u)) sh_skill_rt_cast(sk, b, u);
    return true;
}

/* =========================================================================
 * 17. char_4037_demetr — Demetri (op-demetr.js)
 *     Fighter Guard: FGT-Y high-HP ASPD, T1 Means DEF-down stacks (cap 5 / S2
 *     cap 8 + sluggish at cap 8) + low-HP bonus dmg, T2 deploy/move 80% dodge
 *     decaying 2%/s down to 40%, S1 2-hit attack, S2 3-13 range 3-target ASPD,
 *     S3 x-2 teleporting assault leaving Bond marker + fatal-prevent return.
 * ========================================================================= */

static void demetr_sync_means(ShBattle *b, ShUnit *e) {
    if (!b || !e || !e->alive) return;
    double best_cut = 0.0, best_rem = 0.0, slug_rem = 0.0;
    int32_t best_src = -1, slug_src = -1;
    for (int32_t j = 0; j < OPA_MEANS_CAP; j++) {
        OpAMeansRec *mj = &g_opa_means[j];
        if (!mj->active || mj->battle != b || mj->enemy_slot != e->slot || mj->enemy_id != e->id) continue;
        if (mj->until <= b->time + 1e-9) { mj->active = false; continue; }
        double rem = mj->until - b->time;
        double c = mj->pct * (double)mj->stacks;
        if (c > best_cut) { best_cut = c; best_rem = rem; best_src = mj->src_slot; }
        if (mj->stacks >= mj->cap8 && rem > slug_rem) { slug_rem = rem; slug_src = mj->src_slot; }
    }
    if (best_cut > 0.0) {
        ShKitBuffSpec db = {0};
        db.def_mul = fmax(0.0, 1.0 - best_cut);
        db.value = best_cut;
        sh_kit_add_timed_buff(b, e->slot, best_src, "talent:demetr:means", fmax(0.05, best_rem), &db);
    } else {
        sh_kit_remove_buff_tag(b, e->slot, "talent:demetr:means");
    }
    if (slug_rem > 1e-6) {
        ShKitBuffSpec sl = {0}; sl.move_mul = 0.2;
        ShBuff sbf;
        sh_kit_buff_spec_to_buff(&sl, "talent:demetr:means:sluggish", fmax(0.05, slug_rem), slug_src, &sbf);
        sbf.status = SH_STATUS_SLUGGISH;
        sh_unit_add_buff(b, e, &sbf);
    } else {
        sh_kit_remove_buff_tag(b, e->slot, "talent:demetr:means:sluggish");
    }
}

static void demetr_apply_means(ShBattle *b, ShUnit *u, ShUnit *e) {
    if (!b || !u || !e || !e->alive || e->side != SH_SIDE_ENEMY) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShOpKitState *st = sh_kit_state_unit(u);
    bool s2_on = (st && st->i[0] == 2 && rt && sh_kit_skill_active(rt, u->slot));
    double pct = fabs(sh_kit_talent_bb(u, 0, "attack@def", -0.06));
    int32_t cap5 = (int32_t)fmax(1.0, floor(sh_kit_talent_bb(u, 0, "attack@limited_stack_cnt", 5.0)));
    int32_t cap8 = (int32_t)fmax((double)cap5, floor(sh_kit_talent_bb(u, 0, "attack@s2_limited_stack_cnt", 8.0)));
    double dur = sh_kit_talent_bb(u, 0, "attack@def_dec_duration", 10.0);
    if (!(pct > 0.0) || !(dur > 0.0)) return;

    int32_t idx = -1, free_idx = -1;
    for (int32_t i = 0; i < OPA_MEANS_CAP; i++) {
        if (g_opa_means[i].active) {
            if (g_opa_means[i].battle == b && g_opa_means[i].src_slot == u->slot &&
                g_opa_means[i].src_id == u->id && g_opa_means[i].enemy_slot == e->slot &&
                g_opa_means[i].enemy_id == e->id) { idx = i; break; }
        } else if (free_idx < 0) free_idx = i;
    }
    if (idx < 0) {
        idx = free_idx >= 0 ? free_idx : ((u->slot * 5 + e->slot) % OPA_MEANS_CAP);
        memset(&g_opa_means[idx], 0, sizeof(OpAMeansRec));
        g_opa_means[idx].active = true;
        g_opa_means[idx].battle = b;
        g_opa_means[idx].src_slot = u->slot;
        g_opa_means[idx].src_id = u->id;
        g_opa_means[idx].enemy_slot = e->slot;
        g_opa_means[idx].enemy_id = e->id;
    }
    OpAMeansRec *m = &g_opa_means[idx];
    if (m->until <= b->time + 1e-9) m->stacks = 0;
    int32_t cap = s2_on ? cap8 : cap5;
    if (m->stacks < cap) m->stacks++;
    m->cap5 = cap5; m->cap8 = cap8; m->pct = pct; m->until = b->time + dur;
    demetr_sync_means(b, e);
}

static void demetr_reset_street(ShBattle *b, ShUnit *u) {
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return;
    double init = sh_kit_talent_bb(u, 1, "init_prob", 0.80);
    st->f[1] = init; /* current dodge */
    st->f[2] = 0.0;  /* 1s acc */
    st->i[1] = 0;    /* decay count */
    if (init > 0.0) {
        ShKitBuffSpec db = {0}; db.dodge_phys = init; db.dodge_arts = init;
        sh_kit_add_buff(b, u->slot, u->slot, "talent:demetr:street", &db);
    }
}

static void demetr_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *no_ammo, void *ud) {
    (void)sk; (void)no_ammo; (void)ud;
    int32_t tgts[2];
    if (opa_pick_default_targets(b, u->slot, NULL, 0, 1, false, true, tgts) <= 0) return;
    double sc = sh_kit_bb(u, "atk_scale", 1.85);
    for (int32_t h = 0; h < 2 && b->units[tgts[0]].alive; h++) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
        o.is_attack = true; o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, tgts[0], &o);
    }
}

static void demetr_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) {
        p->max_targets = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "attack@max_target", 3.0)));
        p->dmg_mul = sh_kit_bb(u, "attack@atk_scale", 1.35);
    }
    opa_apply_range(b, u, OPA_GRID_DEMETR_S2, 8);
}

static void demetr_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    opa_restore_profile(b, u);
    opa_restore_range(b, u);
}

static void demetr_retreat_bond(ShKitRuntime *rt, ShBattle *b, OpAUnitAux *aux) {
    if (rt && aux && opa_valid_slot(b, aux->ai[2]) && b->units[aux->ai[2]].alive) {
        sh_token_retreat(&rt->tokens, b, aux->ai[2], true);
    }
    if (aux) aux->ai[2] = -1;
}

static bool demetr_s3_fly(ShBattle *b, ShUnit *u, OpAUnitAux *aux) {
    if (!opa_unit_can_act(b, u) || !aux || aux->ai[3]) return false;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g) return false;
    int32_t keys[32];
    int32_t kn = sh_absolute_range_keys(OPA_GRID_X2, 21, aux->ai[0], aux->ai[1], (ShDir)u->dir, 0, keys, 32);
    int32_t cands[128]; int32_t cn = 0;
    for (int32_t i = 0; i < b->enemy_count && cn < 128; i++) {
        ShUnit *e = &b->units[b->enemy_slots[i]];
        if (!sh_kit_can_target_enemy(b, u, e, false, true, false)) continue;
        bool in_x2 = false;
        for (int32_t k = 0; k < kn; k++) {
            int32_t kr = keys[k] / SH_COLS, kc = keys[k] % SH_COLS;
            if (sh_body_on_tile(e, kr, kc)) { in_x2 = true; break; }
        }
        if (!in_x2) continue;
        int32_t er = sh_js_round_i32_fast(e->y), ec = sh_js_round_i32_fast(e->x);
        if (!sh_grid_in_rect(g, er, ec) || !sh_grid_can_stand(g, er, ec, false)) continue;
        int32_t ek = er * SH_COLS + ec;
        if (g->tiles[ek].height != SH_HEIGHT_LOW) continue;
        bool blocked = false;
        for (int32_t ai = 0; ai < b->ally_count; ai++) {
            const ShUnit *al = &b->units[b->ally_slots[ai]];
            if (al->has_body && al->body_r == er && al->body_c == ec) { blocked = true; break; }
        }
        if (blocked) continue;
        if (!(er == u->tile_r && ec == u->tile_c)) {
            int32_t occ = b->occ[ek];
            if (occ >= 0 && b->units[occ].alive) {
                if (occ != aux->ai[2]) continue;
            } else {
                for (int32_t ai = 0; ai < b->ally_count; ai++) {
                    const ShUnit *al = &b->units[b->ally_slots[ai]];
                    if (al->alive || al->removed || (al->kind != SH_KIND_OP && al->kind != SH_KIND_TOKEN)) continue;
                    int32_t rr = al->has_body ? al->body_r : al->home_r;
                    int32_t rc = al->has_body ? al->body_c : al->home_c;
                    if (rr == er && rc == ec) { blocked = true; break; }
                }
                if (blocked) continue;
            }
        }
        cands[cn++] = e->slot;
    }
    if (cn <= 0) return false;
    opa_sort_default(b, u->slot, cands, cn);
    ShUnit *tgt = &b->units[cands[0]];
    int32_t tr = sh_js_round_i32_fast(tgt->y), tc = sh_js_round_i32_fast(tgt->x);
    bool home = (tr == aux->ai[0] && tc == aux->ai[1]);
    if (home) demetr_retreat_bond(rt, b, aux);
    if (!opa_move_redeploy(b, u, tr, tc, false)) return false;
    if (!home && aux->ai[2] < 0 && rt) {
        ShTokenSpec bsp;
        sh_token_spec_init(&bsp, SH_TOK_INERT_MARKER);
        snprintf(bsp.token_id, sizeof(bsp.token_id), "token_10065_demetr_dmtpos");
        bsp.untargetable = true; bsp.ground = true; bsp.profile.no_attack = true;
        aux->ai[2] = sh_kit_spawn_token(rt, u->slot, "token_10065_demetr_dmtpos", aux->ai[0], aux->ai[1], (ShDir)u->dir, &bsp);
        if (opa_valid_slot(b, aux->ai[2])) {
            ShKitBuffSpec bf = {0}; bf.flags = SH_FLAG_INVULNERABLE | SH_FLAG_ISOLATED; bf.persist = true;
            sh_kit_add_buff(b, aux->ai[2], u->slot, "token:demetr:bond", &bf);
        }
    }
    double idle = sh_kit_bb(u, "attack@demetr_s3[target_timer].interval", 0.5) *
                  fmax(1.0, sh_kit_bb(u, "attack@demetr_s3[target_timer].time_stack", 2.0));
    aux->af[0] = b->time + idle;
    return true;
}

static void demetr_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    OpAUnitAux *aux = opa_aux_get(b, u, true);
    if (!aux) return;
    aux->ai[0] = u->tile_r;
    aux->ai[1] = u->tile_c;
    aux->ai[2] = -1;
    aux->ai[3] = 0; /* undead */
    aux->ai[4] = -1; /* lastHit slot */
    aux->ai[5] = -1; /* lastHit id */
    aux->ai[6] = 0;  /* retarget flag */
    double idle = sh_kit_bb(u, "attack@demetr_s3[target_timer].interval", 0.5) *
                  fmax(1.0, sh_kit_bb(u, "attack@demetr_s3[target_timer].time_stack", 2.0));
    aux->af[0] = b->time + idle;
    aux->af[2] = -1e9;
    if (!demetr_s3_fly(b, u, aux)) {
        opa_move_redeploy(b, u, u->tile_r, u->tile_c, false);
    }
}

static void demetr_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)dt; (void)ud;
    OpAUnitAux *aux = opa_aux_get(b, u, false);
    if (!aux || !sh_kit_unit_up(u)) return;
    if (aux->ai[6]) {
        aux->ai[6] = 0;
        if (demetr_s3_fly(b, u, aux)) return;
    }
    if (b->time + 1e-9 >= aux->af[0]) {
        double iv = fmax(0.05, sh_kit_bb(u, "attack@demetr_s3[target_timer].interval", 0.5));
        if (!demetr_s3_fly(b, u, aux)) {
            int32_t guard = 0;
            while (aux->af[0] <= b->time + 1e-9 && guard++ < 64) aux->af[0] += iv;
        }
    }
}

static void demetr_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    OpAUnitAux *aux = opa_aux_get(b, u, false);
    sh_kit_remove_buff_tag(b, u->slot, "skill:demetr:undeadable");
    if (!aux) return;
    int32_t hr = aux->ai[0], hc = aux->ai[1];
    bool at_home = (u->tile_r == hr && u->tile_c == hc);
    bool bond_up = (opa_valid_slot(b, aux->ai[2]) && b->units[aux->ai[2]].alive);
    demetr_retreat_bond(rt, b, aux);
    if (sh_kit_unit_up(u)) {
        if ((at_home || bond_up) && opa_move_redeploy(b, u, hr, hc, true)) {
            aux->af[1] = b->time + 0.5; /* return grace */
        } else if (rt) {
            sh_kit_retreat_self(rt, b, u->slot, 1.0);
        }
    }
}

static void demetr_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    double dt = hc ? hc->dt : SH_TICK;

    /* T2 dodge decay 2%/s for trig_cnt times */
    if (st && sh_kit_unit_up(u)) {
        double dec = sh_kit_talent_bb(u, 1, "dec_prob", 0.02);
        int32_t cnt = (int32_t)floor(sh_kit_talent_bb(u, 1, "trig_cnt", 20.0));
        if (dec > 0.0 && st->i[1] < cnt) {
            st->f[2] += dt;
            while (st->f[2] >= 1.0 - 1e-9 && st->i[1] < cnt) {
                st->f[2] -= 1.0;
                st->f[1] = fabs(st->f[1] - dec);
                st->i[1]++;
                ShKitBuffSpec db = {0}; db.dodge_phys = st->f[1]; db.dodge_arts = st->f[1];
                sh_kit_add_buff(b, slot, slot, "talent:demetr:street", &db);
            }
        }
    }

    /* Drop Means > cap5 back to cap5 when not in S2; re-sync on expiration */
    bool s2_on = (st && st->i[0] == 2 && rt && sh_kit_skill_active(rt, slot) && sh_kit_unit_up(u));
    for (int32_t i = 0; i < OPA_MEANS_CAP; i++) {
        OpAMeansRec *m = &g_opa_means[i];
        if (!m->active || m->battle != b || m->src_slot != slot) continue;
        if (b->time >= m->until - 1e-9 || !opa_valid_slot(b, m->enemy_slot) || !b->units[m->enemy_slot].alive) {
            int32_t eslot = m->enemy_slot;
            m->active = false;
            if (opa_valid_slot(b, eslot) && b->units[eslot].alive) demetr_sync_means(b, &b->units[eslot]);
            continue;
        }
        if (m->stacks > m->cap5 && !s2_on) {
            m->stacks = m->cap5;
            demetr_sync_means(b, &b->units[m->enemy_slot]);
        }
    }
}

static void demetr_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opa_valid_slot(b, slot) || !opa_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!st || st->i[0] != 3 || !rt || !sh_kit_skill_active(rt, slot) || !sh_kit_unit_up(u)) return;
    if (b->units[hc->target_slot].side != SH_SIDE_ENEMY) return;
    OpAUnitAux *aux = opa_aux_get(b, u, false);
    if (!aux) return;
    double idle = sh_kit_bb(u, "attack@demetr_s3[target_timer].interval", 0.5) *
                  fmax(1.0, sh_kit_bb(u, "attack@demetr_s3[target_timer].time_stack", 2.0));
    aux->af[0] = b->time + idle;
}

static void demetr_on_death(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opa_valid_slot(b, slot) || !opa_valid_slot(b, hc->unit_slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!st || st->i[0] != 3 || !rt || !sh_kit_skill_active(rt, slot) || !sh_kit_unit_up(u)) return;
    OpAUnitAux *aux = opa_aux_get(b, u, false);
    if (!aux || aux->ai[4] < 0) return;
    ShUnit *e = &b->units[hc->unit_slot];
    if (e->side != SH_SIDE_ENEMY || e->slot != aux->ai[4] || e->id != aux->ai[5]) return;
    double listen = sh_kit_bb(u, "attack@finish_listener_duration", 3.0);
    if (sh_kit_is_elite_or_boss(b, e) && (b->time - aux->af[2]) <= listen + 1e-9) {
        aux->ai[4] = -1;
        aux->ai[6] = 1; /* retarget on next S3 tick */
    }
}

static void demetr_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opa_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY) return;
    demetr_apply_means(b, u, e);

    /* Track lastHit for S3 elite/boss finish retarget */
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (st && st->i[0] == 3 && rt && sh_kit_skill_active(rt, slot)) {
        OpAUnitAux *aux = opa_aux_get(b, u, false);
        if (aux) {
            aux->ai[4] = e->slot;
            aux->ai[5] = e->id;
            aux->af[2] = b->time;
        }
    }

    /* T1 linear low-HP damage increase */
    double hp_hi = sh_kit_talent_bb(u, 0, "min_hp_ratio", 1.0);
    double hp_lo = sh_kit_talent_bb(u, 0, "max_hp_ratio", 0.20);
    double add_lo = sh_kit_talent_bb(u, 0, "min_add_on_scale", 0.0);
    double add_hi = sh_kit_talent_bb(u, 0, "max_add_on_scale", 0.40);
    if (add_hi > 0.0 || add_lo > 0.0) {
        double r = opa_hp_ratio(b, e);
        double t = (hp_hi > hp_lo) ? fmin(1.0, fmax(0.0, (hp_hi - r) / (hp_hi - hp_lo))) : (r <= hp_lo ? 1.0 : 0.0);
        hc->mul *= (1.0 + add_lo + (add_hi - add_lo) * t);
    }
    /* S3 crit */
    if (st && st->i[0] == 3 && rt && sh_kit_skill_active(rt, slot)) {
        double pr = sh_kit_bb(u, "attack@demetr_s3[bonus].prob", 0.30);
        double ps = sh_kit_bb(u, "attack@demetr_s3[bonus].prob_atk_scale", 1.80);
        if (pr > 0.0 && ps != 1.0 && sh_rng_next(&b->rng) < pr) hc->amount *= ps;
    }
}

static void demetr_s3_fatal_end_cb(ShBattle *b, uint32_t sid, int32_t cnt, void *ud) {
    (void)sid; (void)cnt;
    int32_t packed = (int32_t)(intptr_t)ud;
    int32_t slot = packed & 0x3FF;
    uint32_t act = (uint32_t)((packed >> 10) & 0xFFFF);
    if (!opa_valid_slot(b, slot)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!rt) return;
    ShSkillRuntime *sk = sh_kit_skill_rt(rt, slot);
    if (sk && sk->active && (sk->activations & 0xFFFFu) == act) {
        sh_kit_force_end_skill(rt, slot, SH_SK_END_MANUAL);
    }
}

static void demetr_on_fatal(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || hc->prevented) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    OpAUnitAux *aux = opa_aux_get(b, u, false);
    if (st && st->i[0] == 3 && rt && sh_kit_skill_active(rt, slot)) {
        hc->prevented = true;
        if (aux && !aux->ai[3]) {
            aux->ai[3] = 1;
            ShKitBuffSpec ub = {0};
            ub.flags = SH_FLAG_UNTARGETABLE | SH_FLAG_NO_BLOCK | SH_FLAG_HEAL_FREE;
            sh_kit_add_buff(b, slot, slot, "skill:demetr:undeadable", &ub);
            ShSkillRuntime *sk = sh_kit_skill_rt(rt, slot);
            if (b->hooks && sk) {
                int32_t packed = (slot & 0x3FF) | ((int32_t)(sk->activations & 0xFFFFu) << 10);
                sh_sched_after(b->hooks, b->time, 0.0, demetr_s3_fatal_end_cb, (void *)(intptr_t)packed, slot, false);
            } else {
                sh_kit_force_end_skill(rt, slot, SH_SK_END_MANUAL);
            }
        }
        return;
    }
    if (aux && b->time < aux->af[1] - 1e-9) hc->prevented = true;
}

static void demetr_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (b && hc && hc->unit_slot == slot) demetr_reset_street(b, &b->units[slot]);
}

static bool kit_char_4037_demetr(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opa_sel_skill(ctx, "skchr_demetr_1", "skchr_demetr_2", "skchr_demetr_3", 3);
    ctx->st->i[0] = sel;
    ctx->st->i[3] = u->stat_attacks;
    ctx->st->i[5] = -1;
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) { p->can_hit_fly = false; p->ground_only = true; }

    demetr_reset_street(b, u);
    double hi_aspd = sh_kit_trait_bb(u, "attack_speed", opa_is_mod(ctx, "equip_1") ? 10.0 : 0.0);
    if (hi_aspd != 0.0) {
        ShTraitModSpec tm = {0};
        tm.kind = SH_TRAIT_MOD_HIGH_HP_ASPD;
        tm.value = hi_aspd;
        tm.secondary = sh_kit_trait_bb(u, "hp_ratio", 0.50);
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }

    opa_hook(ctx, SH_HOOK_TICK, demetr_on_tick, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_HIT, demetr_on_hit, (void *)(intptr_t)u->slot, 10, false);
    opa_hook(ctx, SH_HOOK_DAMAGED, demetr_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_DEATH, demetr_on_death, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_FATAL, demetr_on_fatal, (void *)(intptr_t)u->slot, -50, false);
    opa_hook(ctx, SH_HOOK_DEPLOY, demetr_on_deploy, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            opa_sp_cost(u, 4.0), opa_init_sp(u, 0.0), true, NULL, demetr_s1_atk, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.aspd = sh_kit_bb(u, "attack_speed", 45.0);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            opa_sp_cost(u, 25.0), opa_init_sp(u, 15.0), opa_dur(u, 18.0), &sb,
            demetr_s2_start, demetr_s2_end, NULL, NULL);
        if (sk) {
            sk->manual = true;
            opa_set_trigger_grid(sk, OPA_GRID_DEMETR_S2, 8);
        }
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "attack@demetr_s3[bonus].atk", 0.90);
        sb.aspd = sh_kit_bb(u, "attack@demetr_s3[bonus].attack_speed", 50.0);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_CUSTOM_RANGE, SH_SP_TIME,
            opa_sp_cost(u, 45.0), opa_init_sp(u, 30.0), opa_dur(u, 30.0), &sb,
            demetr_s3_start, demetr_s3_end, demetr_s3_tick, NULL);
        if (sk) {
            sk->manual = true;
            sk->no_range_extend = true;
            opa_set_trigger_grid(sk, OPA_GRID_X2, 21);
        }
    }
    return true;
}

/* =========================================================================
 * 18. char_4246_dminon — Dominion (op-dminon.js)
 *     Stalker Specialist: 50% dodge, AMB-X slow aura, shared Field ("国度")
 *     over range tiles, T1 ground enemies on field get ASPD cut + 1s arts dmg,
 *     T2 on death/retreat deals cached arts + stun to ground enemies on field,
 *     S1 ASPD + first-step sluggish mark, S2 y-3 ATK + anti-dodge (2nd+ cast
 *     infinite + ASPD), S3 y-10 ATK/ASPD + spreads x-5 on ally hit dealing phys.
 * ========================================================================= */

static bool dminon_on_field(const ShBattle *b, const ShUnit *x) {
    for (int32_t i = 0; i < OPA_DOM_CAP; i++) {
        if (!g_opa_doms[i].active || g_opa_doms[i].battle != b) continue;
        int32_t dslot = g_opa_doms[i].unit_slot;
        if (!opa_valid_slot(b, dslot)) continue;
        const ShUnit *du = &b->units[dslot];
        if (du->id != g_opa_doms[i].unit_id || !sh_kit_unit_up(du)) continue;
        if (du->ally_idx >= 0 && b->ally_ranges &&
            opa_unit_on_range_bits(x, b->ally_ranges[du->ally_idx].range_key_bits)) return true;
    }
    return false;
}

static void dminon_s1_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)dt; (void)ud;
    double dur = sh_kit_bb(u, "sluggish", 3.0);
    char mkey[40];
    snprintf(mkey, sizeof(mkey), "dminon:halt#%d", u->id);
    for (int32_t i = 0; i < b->enemy_count; i++) {
        ShUnit *e = &b->units[b->enemy_slots[i]];
        if (!sh_kit_can_target_enemy(b, u, e, true, false, false)) continue;
        if (!dminon_on_field(b, e) || sh_kit_has_buff(b, e->slot, mkey)) continue;
        ShKitBuffSpec mb = {0};
        sh_kit_add_buff(b, e->slot, u->slot, mkey, &mb);
        if (dur > 0.0) sh_kit_apply_status(b, e->slot, u->slot, SH_STATUS_SLUGGISH, dur, 0.0);
    }
}

static void dminon_cache_leave(const ShBattle *b, ShUnit *u) {
    if (!b || !u) return;
    int32_t di = u->slot % OPA_DOM_CAP;
    OpADomEntry *de = &g_opa_doms[di];
    if (!de->active || de->battle != b || de->unit_slot != u->slot || de->unit_id != u->id) return;
    de->cached_seq = u->deploy_seq;
    de->cached_atk = sh_unit_stats_fast(b, u)->atk;
    memset(de->cached_bits, 0, sizeof(de->cached_bits));
    if (u->ally_idx >= 0 && b->ally_ranges) {
        const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
        for (int32_t w = 0; w < (SH_TILES + 63) / 64; w++) de->cached_bits[w] = ar->range_key_bits[w];
    }
}

static void dminon_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)ud;
    if (reason == SH_SK_END_DEATH) dminon_cache_leave(b, u);
    char mkey[40];
    snprintf(mkey, sizeof(mkey), "dminon:halt#%d", u->id);
    for (int32_t i = 0; i < b->enemy_count; i++) sh_kit_remove_buff_tag(b, b->enemy_slots[i], mkey);
}

static void dminon_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    opa_apply_range(b, u, OPA_GRID_Y3, 13);
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) {
        st->i[1]++;
        bool later = (st->i[1] > 1);
        if (sk) sk->time_left = later ? INFINITY : opa_dur(u, 20.0);
        if (later) {
            double as = sh_kit_bb(u, "attack_speed", 30.0);
            if (as != 0.0) {
                ShKitBuffSpec ab = {0}; ab.aspd = as;
                sh_kit_add_buff(b, u->slot, u->slot, "dminon:s2:aspd", &ab);
            }
        }
    }
}

static void dminon_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)ud;
    if (b && u && sh_kit_unit_up(u)) {
        for (int32_t i = 0; i < b->enemy_count; i++) {
            ShUnit *e = &b->units[b->enemy_slots[i]];
            if (!e->alive || e->hidden || !e->deployed || !dminon_on_field(b, e)) continue;
            ShKitBuffSpec nd = {0};
            nd.dodge_phys = -10.0;
            nd.dodge_arts = -10.0;
            sh_kit_add_timed_buff(b, e->slot, u->slot, "dminon:s2:nododge", SH_KIT_PROTECT_TICK_HOLD, &nd);
        }
    }
    if (!sk || !isfinite(sk->time_left)) return;
    sk->time_left -= dt;
    if (sk->time_left <= 1e-9) sh_skill_rt_end(sk, b, u, SH_SK_END_DURATION);
}

static void dminon_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)ud;
    if (reason == SH_SK_END_DEATH) dminon_cache_leave(b, u);
    sh_kit_remove_buff_tag(b, u->slot, "dminon:s2:aspd");
    opa_restore_range(b, u);
}

static void dminon_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_apply_range(b, u, OPA_GRID_Y10, 18);
    OpAUnitAux *aux = opa_aux_get(b, u, true);
    if (aux) { aux->af[0] = -1e9; aux->extra_count = 0; }
}

static void dminon_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)ud;
    if (reason == SH_SK_END_DEATH) dminon_cache_leave(b, u);
    opa_restore_range(b, u);
}

static void dminon_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opa_valid_slot(b, slot)) return;
    ShOpKitState *st = sh_kit_state_unit(&b->units[slot]);
    if (st) { st->i[1] = 0; st->f[0] = 0.0; }
}

static void dminon_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || !sh_kit_unit_up(u)) return;
    double dt = hc ? hc->dt : SH_TICK;
    st->f[1] = sh_unit_stats_fast(b, u)->atk; /* cache ATK for T2 */
    dminon_cache_leave(b, u);

    /* T1 ASPD cut on ground enemies on field */
    double cut = fabs(sh_kit_talent_bb(u, 0, "attack_speed", -15.0));
    if (cut > 0.0) {
        for (int32_t i = 0; i < b->enemy_count; i++) {
            ShUnit *e = &b->units[b->enemy_slots[i]];
            if (!sh_kit_can_target_enemy(b, u, e, false, true, false) || !dminon_on_field(b, e)) continue;
            ShKitBuffSpec cb = {0}; cb.aspd = -cut; cb.value = cut;
            ShBuff bf;
            sh_kit_buff_spec_to_buff(&cb, "dminon:collapse", SH_KIT_PROTECT_TICK_HOLD, slot, &bf);
            bf.value = cut;
            sh_unit_apply_strongest(b, e, &bf);
        }
    }

    /* T1 1s arts damage on ground enemies on field */
    double sc = sh_kit_talent_bb(u, 0, "atk_scale", 0.13);
    if (sc > 0.0) {
        st->f[0] += dt;
        if (st->f[0] >= 1.0 - 1e-9) {
            st->f[0] -= 1.0;
            for (int32_t i = 0; i < b->enemy_count; i++) {
                ShUnit *e = &b->units[b->enemy_slots[i]];
                if (!sh_kit_can_target_enemy(b, u, e, false, true, false) || !dminon_on_field(b, e)) continue;
                ShKitDmgOpts o;
                sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
                o.is_talent = true;
                sh_kit_deal_damage(b, slot, e->slot, &o);
            }
        }
    }
}

static void dminon_on_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!st || !rt || st->i[0] != 3 || !sh_kit_skill_active(rt, slot) || !sh_kit_unit_up(u)) return;
    if (u->ally_idx < 0 || !b->ally_ranges) return;
    const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    for (int32_t i = 0; i < b->enemy_count; i++) {
        ShUnit *e = &b->units[b->enemy_slots[i]];
        if (!sh_kit_can_target_enemy(b, u, e, false, true, false)) continue;
        if (opa_unit_on_range_bits(e, ar->range_key_bits)) continue; /* already hit by own attack */
        if (!dminon_on_field(b, e)) continue;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 1.0);
        o.is_attack = true;
        sh_kit_deal_damage(b, slot, e->slot, &o);
    }
}

static void dminon_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opa_valid_slot(b, slot) || !opa_valid_slot(b, hc->source_slot) || !opa_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    /* S3 spread when ally on field takes damage from visible ground enemy */
    if (!st || st->i[0] != 3 || !rt || !sh_kit_skill_active(rt, slot) || !sh_kit_unit_up(u)) return;
    ShUnit *ally = &b->units[hc->target_slot];
    ShUnit *src = &b->units[hc->source_slot];
    if (ally->side != SH_SIDE_ALLY || ally->kind == SH_KIND_DEVICE || !ally->deployed || ally->hidden ||
        (sh_unit_stats_fast(b, ally)->flags & SH_FLAG_UNTARGETABLE)) return;
    if (src->side != SH_SIDE_ENEMY || !src->alive || src->hidden || sh_unit_is_flying_fast(b, src)) return;
    if (!dminon_on_field(b, ally)) return;
    OpAUnitAux *aux = opa_aux_get(b, u, true);
    if (!aux) return;
    double cd = sh_kit_bb(u, "attack@cd", 0.5);
    if (b->time < aux->af[0] - 1e-9) return;
    aux->af[0] = b->time + cd;
    int32_t cr = sh_round_half_even(src->y), cc = sh_round_half_even(src->x);
    static const int32_t x5[5][2] = {{0,0},{1,0},{-1,0},{0,1},{0,-1}};
    uint64_t spread_bits[4] = {0, 0, 0, 0};
    ShAllyRange *ar = (u->ally_idx >= 0 && b->ally_ranges) ? &b->ally_ranges[u->ally_idx] : NULL;
    for (int32_t k = 0; k < 5; k++) {
        int32_t rr = cr + x5[k][0], cc2 = cc + x5[k][1];
        if (rr < 0 || rr >= SH_ROWS || cc2 < 0 || cc2 >= SH_COLS) continue;
        int32_t key = rr * SH_COLS + cc2;
        if (key >= 0 && key < 256) spread_bits[key >> 6] |= (1ULL << (key & 63));
        if (ar) closur_add_range_key(ar, key);
    }
    double aoe = sh_kit_bb(u, "attack@aoe_atk_scale", 1.80);
    if (aoe > 0.0) {
        for (int32_t i = 0; i < b->enemy_count; i++) {
            ShUnit *e = &b->units[b->enemy_slots[i]];
            if (!sh_kit_can_target_enemy(b, u, e, true, false, false)) continue;
            if (!opa_unit_on_range_bits(e, spread_bits)) continue;
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, aoe);
            o.is_skill = true;
            sh_kit_deal_damage(b, slot, e->slot, &o);
        }
    }
}

static void dminon_burst_fire(ShBattle *b, int32_t bidx) {
    if (bidx < 0 || bidx >= OPA_DMINON_BURST_CAP) return;
    OpADminonBurst *db = &g_opa_dm_bursts[bidx];
    if (!db->active || db->battle != b) return;
    db->active = false;
    if (!opa_valid_slot(b, db->src_slot)) return;
    ShUnit *u = &b->units[db->src_slot];
    for (int32_t i = 0; i < b->enemy_count; i++) {
        ShUnit *e = &b->units[b->enemy_slots[i]];
        if (!sh_kit_can_target_enemy(b, u, e, false, true, false)) continue;
        if (!opa_unit_on_range_bits(e, db->field_bits)) continue;
        if (db->scale > 0.0) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 0.0);
            o.flat_amount = db->cached_atk * db->scale;
            o.is_talent = true;
            sh_kit_deal_damage(b, db->src_slot, e->slot, &o);
        }
        if (db->stun > 0.0 && e->alive) sh_kit_apply_status(b, e->slot, db->src_slot, SH_STATUS_STUN, db->stun, 0.0);
    }
}

static void dminon_burst_sched_cb(ShBattle *b, uint32_t sid, int32_t cnt, void *ud) {
    (void)sid; (void)cnt;
    dminon_burst_fire(b, (int32_t)(intptr_t)ud);
}

static void dminon_on_death(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    int32_t di_self = slot % OPA_DOM_CAP;
    const OpADomEntry *de_self = &g_opa_doms[di_self];
    bool fresh = (de_self->active && de_self->battle == b && de_self->unit_slot == slot &&
                  de_self->unit_id == u->id && de_self->cached_seq == u->deploy_seq);
    double cached_atk = (fresh && de_self->cached_atk > 0.0) ? de_self->cached_atk :
                        ((st && st->f[1] > 0.0) ? st->f[1] : sh_unit_stats_fast(b, u)->atk);
    double sc = sh_kit_talent_bb(u, 1, "atk_scale", 5.00);
    double stun = sh_kit_talent_bb(u, 1, "stun", 4.0);
    int32_t bidx = -1;
    for (int32_t i = 0; i < OPA_DMINON_BURST_CAP; i++) {
        if (!g_opa_dm_bursts[i].active) { bidx = i; break; }
    }
    if (bidx < 0) return;
    OpADminonBurst *db = &g_opa_dm_bursts[bidx];
    memset(db, 0, sizeof(*db));
    db->active = true;
    db->battle = b;
    db->src_slot = slot;
    db->src_id = u->id;
    db->cached_atk = cached_atk;
    db->scale = sc;
    db->stun = stun;
    if (fresh) {
        for (int32_t w = 0; w < (SH_TILES + 63) / 64; w++) db->field_bits[w] |= de_self->cached_bits[w];
    } else if (u->ally_idx >= 0 && b->ally_ranges) {
        const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
        for (int32_t w = 0; w < (SH_TILES + 63) / 64; w++) db->field_bits[w] |= ar->range_key_bits[w];
    }
    for (int32_t i = 0; i < OPA_DOM_CAP; i++) {
        if (!g_opa_doms[i].active || g_opa_doms[i].battle != b) continue;
        int32_t dslot = g_opa_doms[i].unit_slot;
        if (!opa_valid_slot(b, dslot)) continue;
        const ShUnit *du = &b->units[dslot];
        if (du->id != g_opa_doms[i].unit_id || !sh_kit_unit_up(du)) continue;
        if (du->ally_idx >= 0 && b->ally_ranges) {
            const ShAllyRange *dar = &b->ally_ranges[du->ally_idx];
            for (int32_t w = 0; w < (SH_TILES + 63) / 64; w++) db->field_bits[w] |= dar->range_key_bits[w];
        }
    }
    if (b->hooks) {
        /* KO delay 0.7s (not owner-bound so it still fires after death) */
        sh_sched_after(b->hooks, b->time, 0.7, dminon_burst_sched_cb, (void *)(intptr_t)bidx, -1, false);
    } else {
        dminon_burst_fire(b, bidx);
    }
}

static bool kit_char_4246_dminon(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opa_sel_skill(ctx, "skchr_dminon_1", "skchr_dminon_2", "skchr_dminon_3", 3);
    ctx->st->i[0] = sel;
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) { p->all_in_range = true; p->ground_only = true; p->can_hit_fly = false; }

    double dodge = sh_kit_trait_bb(u, "prob", 0.50);
    if (dodge > 0.0) {
        ShKitBuffSpec sp = {0}; sp.dodge_phys = dodge; sp.dodge_arts = dodge; sp.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "trait:stalker", &sp);
    }

    /* Register in shared field table */
    int32_t di = u->slot % OPA_DOM_CAP;
    memset(&g_opa_doms[di], 0, sizeof(OpADomEntry));
    g_opa_doms[di].active = true;
    g_opa_doms[di].battle = b;
    g_opa_doms[di].unit_slot = u->slot;
    g_opa_doms[di].unit_id = u->id;
    g_opa_doms[di].aspd_cut = fabs(sh_kit_talent_bb(u, 0, "attack_speed", -15.0));
    g_opa_doms[di].cached_seq = -1;

    /* AMB-X slow aura (stacks per source) */
    double mx = opa_hidden_bb(ctx->rt, u, "move_speed", opa_is_mod(ctx, "equip_1") ? -0.20 : 0.0);
    if (mx < 0.0) {
        char akey[40];
        snprintf(akey, sizeof(akey), "dminon:ambx#%d", u->id);
        ShKitAuraCfg ac = {0};
        ac.key = akey;
        ac.target_side = SH_SIDE_ENEMY;
        ac.area = SH_AURA_AREA_RANGE;
        ac.interval = 0.25;
        ac.buff_duration = 0.45;
        ac.spec.move_mul = fmax(0.0, 1.0 + mx);
        sh_kit_register_aura(ctx->rt, u->slot, &ac);
    }

    opa_hook(ctx, SH_HOOK_DEPLOY, dminon_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_TICK, dminon_on_tick, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_ATTACK, dminon_on_attack, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_DAMAGED, dminon_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_DEATH, dminon_on_death, (void *)(intptr_t)u->slot, 20, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.aspd = sh_kit_bb(u, "attack_speed", 40.0);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opa_sp_cost(u, 25.0), opa_init_sp(u, 10.0), opa_dur(u, 20.0), &sb,
            NULL, dminon_s1_end, dminon_s1_tick, NULL);
        if (sk) sk->manual = true;
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.85);
        ShSkillRuntime *sk = sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            opa_sp_cost(u, 25.0), opa_init_sp(u, 10.0), 0.0, &sb,
            dminon_s2_start, dminon_s2_end, dminon_s2_tick, NULL);
        if (sk) sk->manual = true;
        opa_set_trigger_grid(sk, OPA_GRID_Y3, 13);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.10);
        sb.aspd = sh_kit_bb(u, "attack_speed", 45.0);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            opa_sp_cost(u, 45.0), opa_init_sp(u, 30.0), opa_dur(u, 36.0), &sb,
            dminon_s3_start, dminon_s3_end, NULL, NULL);
        if (sk) sk->manual = true;
        opa_set_trigger_grid(sk, OPA_GRID_Y10, 18);
    }
    return true;
}

/* =========================================================================
 * 19. char_4048_doroth — Dorothy (op-doroth.js)
 *     Trapmaster Specialist: Resonator mines (stock 8/10/13, deploys 2/3 on
 *     entry, noSp while full, TRP-Y 20% 2x trap dmg, T2 Dreamer ATK stack on
 *     each trap trigger up to 10/12), S1/S2/S3 SP_FULL +1 trap + trap behavior
 *     (S1 phys+defDown, S2 1.2 phys+bind, S3 x-6 arts+sluggish+chain).
 * ========================================================================= */

static bool doroth_tile_has_trap(const ShBattle *b, int32_t r, int32_t c) {
    for (int32_t i = 0; i < OPA_DOROTH_TRAP_CAP; i++) {
        if (g_opa_dtraps[i].active && g_opa_dtraps[i].battle == b &&
            g_opa_dtraps[i].r == r && g_opa_dtraps[i].c == c) {
            return true;
        }
    }
    return false;
}

static void doroth_dream_stack(ShBattle *b, ShUnit *u) {
    if (!b || !sh_kit_unit_up(u)) return;
    double d_atk = sh_kit_talent_bb(u, 1, "atk", 0.02);
    int32_t d_max = (int32_t)fmax(1.0, floor(sh_kit_talent_bb(u, 1, "max_stack_cnt", 12.0)));
    if (d_atk > 0.0) {
        ShKitBuffSpec db = {0};
        db.atk_pct = d_atk;
        db.refresh = SH_REFRESH_STACK;
        db.stacks = 1;
        db.max_stacks = d_max;
        sh_kit_add_buff(b, u->slot, u->slot, "talent:doroth:dream", &db);
    }
}

static void doroth_fire_trap(ShKitRuntime *rt, ShBattle *b, ShUnit *u, OpADorothTrap *tr, int32_t trig_slot) {
    if (!tr->active) return;
    tr->active = false;
    int32_t tok_slot = tr->tok_slot;
    int32_t src_slot = (opa_valid_slot(b, tok_slot) && b->units[tok_slot].id == tr->tok_id) ? tok_slot : u->slot;
    ShOpKitState *st = sh_kit_state_unit(u);
    int32_t sel = st ? st->i[0] : 3;
    bool elite = (st && st->i[4] != 0);

    if (sel != 3) doroth_dream_stack(b, u);

    double atk = sh_unit_stats_fast(b, u)->atk * tr->mul;
    double tx = (double)tr->c, ty = (double)tr->r;

    if (sel == 1) {
        /* Single-target physical + DEF down (-25% / -30%) for 5s */
        if (opa_valid_slot(b, trig_slot) && b->units[trig_slot].alive) {
            double sc1 = elite ? 3.7 : 3.3;
            double def1 = elite ? -0.30 : -0.25;
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 0.0);
            o.flat_amount = atk * sc1;
            o.is_skill = true;
            sh_kit_deal_damage(b, src_slot, trig_slot, &o);
            if (b->units[trig_slot].alive) {
                ShKitBuffSpec db = {0};
                db.def_mul = 1.0 + def1;
                sh_kit_add_timed_buff(b, trig_slot, src_slot, "defDown", 5.0, &db);
            }
        }
    } else if (sel == 2) {
        /* 1.2 center-radius ground-only physical + bind (duration_2 if hitting 1) */
        double sc2 = elite ? 2.6 : 2.3;
        double bnd_n = elite ? 2.5 : 2.0;
        double bnd_1 = elite ? 5.0 : 3.5;
        int32_t victims[64];
        int32_t vn = 0;
        for (int32_t i = 0; i < b->enemy_count && vn < 64; i++) {
            int32_t es = b->enemy_slots[i];
            ShUnit *e = &b->units[es];
            if (!sh_kit_can_target_enemy(b, u, e, false, true, false)) continue;
            if (sh_hypot_fast(e->x - tx, e->y - ty) <= 1.2 + 1e-9) victims[vn++] = es;
        }
        double dur = (vn == 1) ? bnd_1 : bnd_n;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 0.0);
        o.flat_amount = atk * sc2;
        o.is_skill = true;
        for (int32_t i = 0; i < vn; i++) {
            if (!b->units[victims[i]].alive) continue;
            sh_kit_deal_damage(b, src_slot, victims[i], &o);
            if (b->units[victims[i]].alive && dur > 0.0) {
                sh_kit_apply_status(b, victims[i], src_slot, SH_STATUS_BIND, dur, 0.0);
            }
        }
    } else {
        /* S3: X6 cross (9 tiles) ground-only arts + sluggish + 2s delayed chain of other traps */
        static const int32_t x6[9][2] = {
            {2,0},{1,0},{0,-2},{0,-1},{0,0},{0,1},{0,2},{-1,0},{-2,0}
        };
        double sc3 = elite ? 2.8 : 2.5;
        double slg = elite ? 3.5 : 3.0;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 0.0);
        o.flat_amount = atk * sc3;
        o.is_skill = true;
        for (int32_t i = 0; i < b->enemy_count; i++) {
            int32_t es = b->enemy_slots[i];
            ShUnit *e = &b->units[es];
            if (!sh_kit_can_target_enemy(b, u, e, false, true, false)) continue;
            int32_t er = sh_js_round_i32_fast(e->y), ec = sh_js_round_i32_fast(e->x);
            bool in_x6 = false;
            for (int32_t d = 0; d < 9; d++) {
                if (er == tr->r + x6[d][0] && ec == tr->c + x6[d][1]) { in_x6 = true; break; }
            }
            if (!in_x6) continue;
            sh_kit_deal_damage(b, src_slot, es, &o);
            if (e->alive && slg > 0.0) sh_kit_apply_status(b, es, src_slot, SH_STATUS_SLUGGISH, slg, 0.0);
        }
        /* Schedule 2.0s delayed trigger for other traps of this Dorothy on X6 */
        for (int32_t i = 0; i < OPA_DOROTH_TRAP_CAP; i++) {
            OpADorothTrap *ot = &g_opa_dtraps[i];
            if (!ot->active || ot->battle != b || ot->owner_slot != tr->owner_slot || ot->chain_at > 0.0) continue;
            for (int32_t d = 0; d < 9; d++) {
                if (ot->r == tr->r + x6[d][0] && ot->c == tr->c + x6[d][1]) {
                    ot->chain_at = b->time + 2.0;
                    break;
                }
            }
        }
        doroth_dream_stack(b, u);
    }

    if (rt && opa_valid_slot(b, tok_slot) && b->units[tok_slot].id == tr->tok_id && b->units[tok_slot].alive) {
        sh_token_retreat(&rt->tokens, b, tok_slot, true);
    }
}

static void doroth_mark_path_tiles(const ShBattle *b, bool on_path[SH_TILES]) {
    memset(on_path, 0, SH_TILES * sizeof(bool));
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g) return;
    const ShSpawnEntry *ents = b->shared_wave ? b->shared_wave->entries : b->spawns;
    int32_t cnt = b->shared_wave ? b->shared_wave->count : b->spawn_count;
    if (!ents || cnt <= 0) return;
    int32_t wp[SH_TILES * 2];
    for (int32_t i = 0; i < cnt; i++) {
        const ShSpawnEntry *se = &ents[i];
        if (se->motion == SH_MOTION_FLY) continue;
        int32_t cr = sh_js_round_i32_fast(se->y), cc = sh_js_round_i32_fast(se->x);
        if (sh_grid_in_rect(g, cr, cc)) on_path[cr * SH_COLS + cc] = true;
        for (int32_t l = 0; l < se->route.leg_count; l++) {
            const ShRouteLeg *lg = &se->route.legs[l];
            if (lg->type == SH_LEG_APPEAR) {
                cr = lg->r; cc = lg->c;
                if (sh_grid_in_rect(g, cr, cc)) on_path[cr * SH_COLS + cc] = true;
            } else if (lg->type == SH_LEG_MOVE) {
                bool ch = false;
                int32_t nwp = sh_grid_waypoints_ro(g, cr, cc, lg->r, lg->c, se->route.allow_diagonal, false, wp, SH_TILES, &ch);
                for (int32_t p = 0; p < nwp; p++) {
                    int32_t pr = wp[p * 2], pc = wp[p * 2 + 1];
                    if (sh_grid_in_rect(g, pr, pc)) on_path[pr * SH_COLS + pc] = true;
                }
                cr = lg->r; cc = lg->c;
                if (sh_grid_in_rect(g, cr, cc)) on_path[cr * SH_COLS + cc] = true;
            }
        }
    }
}

static void doroth_spawn_traps(ShKitRuntime *rt, ShBattle *b, ShUnit *u, int32_t count) {
    if (!rt || !b || !sh_kit_unit_up(u) || count <= 0 || u->ally_idx < 0 || !b->ally_ranges) return;
    const ShGrid *g = sh_battle_grid_ro(b);
    const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    double dbl_p = sh_kit_trait_bb(u, "prob", 0.0);
    double dbl_s = sh_kit_trait_bb(u, "atk_scale", 2.0);

    bool on_path[SH_TILES];
    doroth_mark_path_tiles(b, on_path);

    int32_t cand_r[SH_MAX_RANGE_CELLS], cand_c[SH_MAX_RANGE_CELLS];
    uint8_t cand_p[SH_MAX_RANGE_CELLS];
    int32_t cn = 0;
    for (int32_t i = 0; i < ar->range_key_count && cn < SH_MAX_RANGE_CELLS; i++) {
        int32_t k = ar->range_keys[i];
        int32_t r = k / SH_COLS, c = k % SH_COLS;
        if (!g || !sh_grid_in_rect(g, r, c) || !sh_grid_can_stand(g, r, c, false)) continue;
        if (b->occ[k] >= 0 && b->units[b->occ[k]].alive) continue;
        if (doroth_tile_has_trap(b, r, c)) continue;
        if (opa_ground_enemy_on(b, r, c)) continue;
        cand_r[cn] = r; cand_c[cn] = c; cand_p[cn] = on_path[k] ? 0u : 1u; cn++;
    }
    /* Fisher-Yates shuffle with battle RNG, then stable-partition ground-path tiles first */
    for (int32_t i = cn - 1; i > 0; i--) {
        int32_t j = sh_rng_int(&b->rng, i + 1);
        int32_t tr = cand_r[i]; cand_r[i] = cand_r[j]; cand_r[j] = tr;
        int32_t tc = cand_c[i]; cand_c[i] = cand_c[j]; cand_c[j] = tc;
        uint8_t tp = cand_p[i]; cand_p[i] = cand_p[j]; cand_p[j] = tp;
    }
    int32_t ord_r[SH_MAX_RANGE_CELLS], ord_c[SH_MAX_RANGE_CELLS];
    int32_t on = 0;
    for (int32_t pass = 0; pass < 2; pass++) {
        for (int32_t i = 0; i < cn; i++) {
            if (cand_p[i] == (uint8_t)pass) { ord_r[on] = cand_r[i]; ord_c[on] = cand_c[i]; on++; }
        }
    }

    int32_t placed = 0;
    for (int32_t i = 0; i < on && placed < count; i++) {
        int32_t r = ord_r[i], c = ord_c[i];
        double mul = (dbl_p > 0.0 && sh_rng_next(&b->rng) < dbl_p) ? dbl_s : 1.0;
        /* Spawn mine token with 0 passive damage; doroth_on_tick (priority -50) handles exact S1/S2/S3 blast */
        ShTokenSpec spec;
        sh_token_spec_init(&spec, SH_TOK_MINE_TRAP);
        spec.trap_atk_scale = 0.0;
        spec.trap_status = SH_STATUS_NONE;
        spec.trap_fragile_val = 0.0;
        spec.leaves_with_owner = true;
        int32_t tslot = sh_kit_spawn_token(rt, u->slot, "token_10025_doroth_recttp", r, c, (ShDir)u->dir, &spec);
        if (tslot < 0) continue;
        for (int32_t slot_i = 0; slot_i < OPA_DOROTH_TRAP_CAP; slot_i++) {
            if (!g_opa_dtraps[slot_i].active) {
                OpADorothTrap *tr = &g_opa_dtraps[slot_i];
                tr->active = true;
                tr->battle = b;
                tr->owner_slot = u->slot;
                tr->owner_id = u->id;
                tr->tok_slot = tslot;
                tr->tok_id = b->units[tslot].id;
                tr->r = r;
                tr->c = c;
                tr->mul = mul;
                tr->chain_at = 0.0;
                break;
            }
        }
        placed++;
    }
}

static void doroth_s_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return;
    int32_t lim = st->i[2] > 0 ? st->i[2] : 10;
    int32_t gain = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "cnt", 1.0)));
    st->i[1] += gain;
    if (st->i[1] > lim) st->i[1] = lim;
}

static void doroth_clear_traps(const ShBattle *b, int32_t owner_slot) {
    for (int32_t i = 0; i < OPA_DOROTH_TRAP_CAP; i++) {
        if (g_opa_dtraps[i].active && g_opa_dtraps[i].battle == b && g_opa_dtraps[i].owner_slot == owner_slot) {
            g_opa_dtraps[i].active = false;
        }
    }
}

static void doroth_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!st || !rt) return;

    if (!sh_kit_unit_up(u)) {
        doroth_clear_traps(b, slot);
        return;
    }

    int32_t lim = st->i[2] > 0 ? st->i[2] : 10;
    if (st->i[5] != u->deploy_seq) {
        st->i[5] = u->deploy_seq;
        int32_t refill = (int32_t)fmax(0.0, floor(sh_kit_talent_bb(u, 0, "cnt", 10.0)));
        int32_t on_dep = (int32_t)fmax(0.0, floor(sh_kit_talent_bb(u, 0, "attack@max_cnt", 2.0)));
        st->i[1] = refill < lim ? refill : lim;
        if (on_dep > 0 && sh_kit_count_tokens(rt, slot, SH_TOK_MINE_TRAP) == 0) {
            doroth_spawn_traps(rt, b, u, on_dep);
        }
    }
    ShKitBuffSpec full_b = {0}; full_b.flags = SH_FLAG_NO_SP;
    sh_kit_hold_buff(b, slot, slot, "talent:doroth:full", st->i[1] >= lim, &full_b);

    /* Check active traps before tick_mine_trap runs (priority -50) */
    for (int32_t i = 0; i < OPA_DOROTH_TRAP_CAP; i++) {
        OpADorothTrap *tr = &g_opa_dtraps[i];
        if (!tr->active || tr->battle != b || tr->owner_slot != slot) continue;
        if (!opa_valid_slot(b, tr->tok_slot) || b->units[tr->tok_slot].id != tr->tok_id || !b->units[tr->tok_slot].alive) {
            tr->active = false;
            continue;
        }
        if (tr->chain_at > 0.0 && b->time + 1e-9 >= tr->chain_at) {
            doroth_fire_trap(rt, b, u, tr, -1);
            continue;
        }
        int32_t best_e = -1;
        int32_t best_seq = INT32_MAX;
        for (int32_t j = 0; j < b->enemy_count; j++) {
            int32_t es = b->enemy_slots[j];
            ShUnit *e = &b->units[es];
            if (!sh_kit_can_target_enemy(b, u, e, false, true, false)) continue;
            bool on_tile = e->hit_area.active
                ? sh_body_on_tile(e, tr->r, tr->c)
                : (fabs(e->x - (double)tr->c) <= 0.5 + 1e-9 && fabs(e->y - (double)tr->r) <= 0.5 + 1e-9);
            if (on_tile && e->spawn_seq < best_seq) {
                best_seq = e->spawn_seq;
                best_e = es;
            }
        }
        if (best_e >= 0) {
            doroth_fire_trap(rt, b, u, tr, best_e);
        }
    }
}

static void doroth_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || hc->value > 0.5) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!st || !rt) return;
    if (st->i[5] == u->deploy_seq) return;
    st->i[5] = u->deploy_seq;
    int32_t refill = (int32_t)fmax(0.0, floor(sh_kit_talent_bb(u, 0, "cnt", 10.0)));
    int32_t on_dep = (int32_t)fmax(0.0, floor(sh_kit_talent_bb(u, 0, "attack@max_cnt", 2.0)));
    st->i[1] = refill < st->i[2] ? refill : st->i[2];
    if (on_dep > 0 && sh_kit_count_tokens(rt, slot, SH_TOK_MINE_TRAP) == 0) {
        doroth_spawn_traps(rt, b, u, on_dep);
    }
}

static void doroth_on_death(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot) return;
    doroth_clear_traps(b, slot);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) sh_kit_despawn_tokens(rt, slot, SH_TOK_MINE_TRAP);
}

static bool kit_char_4048_doroth(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opa_sel_skill(ctx, "skchr_doroth_1", "skchr_doroth_2", "skchr_doroth_3", 3);
    ctx->st->i[0] = sel;
    ctx->st->i[4] = ctx->golden ? 1 : 0;
    ctx->st->i[2] = opa_is_mod(ctx, "equip_2") ? 13 : 10; /* deploy/stock limit */
    ctx->st->i[1] = (int32_t)fmin((double)ctx->st->i[2], floor(sh_kit_talent_bb(u, 0, "cnt", 10.0)));
    ctx->st->i[5] = -1;
    if (opa_is_synthetic_arena(ctx->rt, u->slot)) {
        doroth_spawn_traps(ctx->rt, b, u, (int32_t)fmax(0.0, floor(sh_kit_talent_bb(u, 0, "attack@max_cnt", 2.0))));
    }

    opa_hook(ctx, SH_HOOK_TICK, doroth_on_tick, (void *)(intptr_t)u->slot, -50, false);
    opa_hook(ctx, SH_HOOK_DEPLOY, doroth_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_DEATH, doroth_on_death, (void *)(intptr_t)u->slot, 0, false);

    sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
        opa_sp_cost(u, 16.0), opa_init_sp(u, 0.0), false, doroth_s_start, NULL, NULL);
    return true;
}

/* =========================================================================
 * 20. char_4046_ebnhlz — Ebenholz (op-ebnhlz.js)
 *     Mystic Caster: stores 3 (MSC-X 4) normal + 1 elite energy when idle,
 *     T1 energy scale 1.35/1.43x, T2 isolated bonus arts (MSC-Y splash,
 *     MSC-D apoptosis elemental vs burst), MSC-Y stored ASPD, MSC-D 8% arts
 *     as apoptosis, S1 4-1 rapid fire, S2 spends energies to summon Remnants,
 *     S3 elite-only targeting + boosted elite energy volley.
 * ========================================================================= */

static void ebnhlz_yiyin(ShBattle *b, ShUnit *u, ShUnit *tgt) {
    if (!b || !u || !tgt || !tgt->alive) return;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return;
    double sc = sh_kit_talent_bb(u, 1, "atk_scale", 0.17);
    double spl = sh_kit_talent_bb(u, 1, "atk_scale_2", 0.0);
    double elem = sh_kit_talent_bb(u, 1, "element_atk_scale", 0.0);
    double rad = sh_kit_talent_bb(u, 1, "range_radius", 1.1);
    int32_t cnt = (int32_t)floor(sh_kit_talent_bb(u, 1, "cnt", 0.0));
    int32_t foes[128];
    int32_t fn = opa_enemies_in_body_radius(b, u->slot, tgt->x, tgt->y, rad, true, false, foes, 128);
    int32_t others = 0;
    for (int32_t i = 0; i < fn; i++) if (foes[i] != tgt->slot) others++;
    st->flags |= (SH_KIT_ST_FLAG_USER_BASE << 2);
    if (others <= cnt) {
        if (sc > 0.0) {
            ShKitDmgOpts o; sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
            o.is_talent = true;
            sh_kit_deal_damage(b, u->slot, tgt->slot, &o);
        }
    } else if (spl > 0.0) {
        for (int32_t i = 0; i < fn; i++) {
            if (foes[i] == tgt->slot || !b->units[foes[i]].alive) continue;
            ShKitDmgOpts o; sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, spl);
            o.is_talent = true; o.is_splash = true;
            sh_kit_deal_damage(b, u->slot, foes[i], &o);
        }
    }
    if (elem > 0.0 && tgt->alive && opa_has_status(b, tgt, SH_STATUS_APOPTOSIS_BURST)) {
        ShKitDmgOpts oe; sh_kit_dmg_opts_default(&oe, SH_DMG_ELEMENTAL, elem);
        oe.elem_id = SH_ELEM_APOPTOSIS;
        oe.is_talent = true;
        sh_kit_deal_damage(b, u->slot, tgt->slot, &oe);
    }
    st->flags &= ~(SH_KIT_ST_FLAG_USER_BASE << 2);
}

static void ebnhlz_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) p->dmg_mul = sh_kit_bb(u, "attack@atk_scale", 1.40);
    opa_apply_range(b, u, OPA_GRID_R4_1, 13);
}

static void ebnhlz_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    opa_restore_profile(b, u);
    opa_restore_range(b, u);
}

static void ebnhlz_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!st || !rt || u->ally_idx < 0 || !b->ally_ranges) return;
    int32_t want = st->i[1] + st->i[2] + 1;
    double sc = sh_kit_bb(u, "atk_scale", 1.70);
    const ShGrid *g = sh_battle_grid_ro(b);
    const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    int32_t spawned = 0;
    for (int32_t i = 0; i < ar->range_key_count && spawned < want; i++) {
        int32_t k = ar->range_keys[i];
        int32_t r = k / SH_COLS, c = k % SH_COLS;
        if (!g || !sh_grid_in_rect(g, r, c) || !sh_grid_can_stand(g, r, c, true)) continue;
        if (b->occ[k] >= 0 && b->units[b->occ[k]].alive) continue;
        ShTokenSpec msp;
        sh_token_spec_init(&msp, SH_TOK_MINE_TRAP);
        msp.trap_atk_scale = sc > 0.0 ? sc : 1.70;
        msp.trap_dmg_type = SH_DMG_ARTS;
        msp.trap_blast_radius = 1.35;
        msp.life_sec = 30.0;
        msp.leaves_with_owner = true;
        msp.deploy_limit = 8;
        if (sh_kit_spawn_token(rt, u->slot, "token_10024_ebnhlz_rcube", r, c, (ShDir)u->dir, &msp) >= 0) {
            spawned++;
        }
    }
    if (spawned > 0) {
        int32_t spend = spawned - 1;
        int32_t from_e = st->i[2] < spend ? st->i[2] : spend;
        st->i[2] -= from_e; spend -= from_e;
        int32_t from_n = st->i[1] < spend ? st->i[1] : spend;
        st->i[1] -= from_n;
    }
}

static void ebnhlz_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) p->priority = SH_PRIO_ELITE;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) { st->i[2] += st->i[1]; st->i[1] = 0; }
}

static void ebnhlz_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    opa_restore_profile(b, u);
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return;
    int32_t N = (int32_t)fmax(1.0, floor(sh_kit_trait_bb(u, "times", 3.0)));
    int32_t E = (int32_t)fmax(0.0, floor(sh_kit_talent_bb(u, 0, "times_2", 1.0)));
    int32_t keep = st->i[2] < E ? st->i[2] : E;
    st->i[1] += (st->i[2] - keep);
    if (st->i[1] > N) st->i[1] = N;
    st->i[2] = keep;
}

static void ebnhlz_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!st || !rt || !sh_kit_unit_up(u)) return;
    double dt = hc ? hc->dt : SH_TICK;

    int32_t N = (int32_t)fmax(1.0, floor(sh_kit_trait_bb(u, "times", 3.0)));
    int32_t E = (int32_t)fmax(0.0, floor(sh_kit_talent_bb(u, 0, "times_2", 1.0)));
    bool s3_on = (st->i[0] == 3 && sh_kit_skill_active(rt, slot));
    bool s1_on = (st->i[0] == 1 && sh_kit_skill_active(rt, slot));

    /* S2 gate: only cast when at least one free deployable tile exists in attack range */
    if (st->i[0] == 2) {
        ShSkillRuntime *sk = sh_kit_skill_rt(rt, slot);
        if (sk && !sk->active && u->ally_idx >= 0 && b->ally_ranges) {
            const ShGrid *g = sh_battle_grid_ro(b);
            const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
            bool has_tile = false;
            for (int32_t i = 0; i < ar->range_key_count; i++) {
                int32_t k = ar->range_keys[i];
                int32_t r = k / SH_COLS, c = k % SH_COLS;
                if (g && sh_grid_in_rect(g, r, c) && sh_grid_can_stand(g, r, c, true) &&
                    !(b->occ[k] >= 0 && b->units[b->occ[k]].alive)) {
                    has_tile = true;
                    break;
                }
            }
            sk->trigger = has_tile ? SH_TRIG_SP_FULL : SH_TRIG_NEVER;
        }
    }

    /* S3: attacks ONLY elite or boss enemies; hold fire & store energy when none in range */
    bool s3_idle = false;
    if (s3_on) {
        int32_t foes[32];
        int32_t fn = sh_kit_enemies_in_range(b, slot, NULL, 0, true, false, false, foes, 32);
        bool has_elite = false;
        for (int32_t i = 0; i < fn; i++) {
            if (sh_kit_is_elite_or_boss(b, &b->units[foes[i]])) { has_elite = true; break; }
        }
        ShAttackProfile *p = opa_profile_mut(b, u);
        if (p) p->no_attack = !has_elite;
        s3_idle = !has_elite;
    }

    if (st->i[5] != u->deploy_seq) {
        st->i[5] = u->deploy_seq;
        st->i[1] = 0;
        st->i[2] = 0;
        st->i[3] = u->stat_attacks;
    }

    /* Store energy when idle with no valid target in range (or S3 with no elite/boss) and attack CD ready */
    bool no_target = s3_idle;
    if (!no_target && u->atk_cd <= 1e-9) {
        int32_t probe[2];
        no_target = (sh_kit_enemies_in_range(b, slot, NULL, 0, true, false, false, probe, 2) == 0);
    }
    if (no_target && u->atk_cd <= 1e-9 && opa_unit_can_act(b, u)) {
        bool stored = false;
        if (s3_on) { if (st->i[1] + st->i[2] < N + E) { st->i[2]++; stored = true; } }
        else if (st->i[1] < N) { st->i[1]++; stored = true; }
        else if (st->i[2] < E) { st->i[2]++; stored = true; }
        if (stored) {
            double iv = sh_unit_stats_fast(b, u)->interval;
            u->atk_cd = (iv > 0.1) ? iv : 3.0;
        }
    }
    (void)dt;

    /* MSC-Y ASPD while any energy stored */
    double m_aspd = opa_hidden_bb(sh_kit_runtime_for_battle(b), u, "attack_speed", 0.0);
    if (m_aspd != 0.0) {
        ShKitBuffSpec mb = {0}; mb.aspd = m_aspd;
        sh_kit_hold_buff(b, slot, slot, "trait:ebnhlz:stored", (st->i[1] + st->i[2]) > 0, &mb);
    }

    /* Release stored volley + T2 on attack */
    if (u->stat_attacks > st->i[3]) {
        st->i[3] = u->stat_attacks;
        int32_t tgts[2];
        if (sh_kit_pick_n_targets(b, slot, NULL, 0, s3_on ? SH_SORT_ELITE_FIRST : SH_SORT_NEAREST_GOAL, 1, true, false, tgts) > 0) {
            ShUnit *tgt = &b->units[tgts[0]];
            ebnhlz_yiyin(b, u, tgt);
            int32_t rel_n = st->i[1]; st->i[1] = 0;
            int32_t rel_e = sh_kit_is_elite_or_boss(b, tgt) ? st->i[2] : 0;
            if (rel_e > 0) st->i[2] = 0;
            double per = (s1_on ? sh_kit_bb(u, "attack@atk_scale", 1.40) : 1.0) *
                         sh_kit_talent_bb(u, 0, "atk_scale", 1.35) *
                         (s3_on ? sh_kit_bb(u, "talent_scale_multiplier", 1.40) : 1.0);
            for (int32_t k = 0; k < rel_n + rel_e && tgt->alive; k++) {
                ShKitDmgOpts o;
                sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, per);
                o.is_attack = true;
                sh_kit_deal_damage(b, slot, tgt->slot, &o);
                if (tgt->alive) ebnhlz_yiyin(b, u, tgt);
            }
        }
    }
}

static void ebnhlz_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->dmg_type != SH_DMG_ARTS || !(hc->amount > 0.0) || !opa_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    double ep_ratio = opa_hidden_bb(sh_kit_runtime_for_battle(b), u, "ep_damage_ratio", 0.0);
    if (!(ep_ratio > 0.0)) return;
    bool ok = (hc->source_slot == slot) ||
              (opa_valid_slot(b, hc->source_slot) && b->units[hc->source_slot].kind == SH_KIND_TOKEN &&
               b->units[hc->source_slot].owner_slot == slot);
    if (ok && b->units[hc->target_slot].side == SH_SIDE_ENEMY && b->units[hc->target_slot].alive) {
        sh_kit_deal_elem(b, hc->source_slot, hc->target_slot, SH_ELEM_APOPTOSIS, hc->amount * ep_ratio, 0.0, SH_DMG_ELEMENTAL, NULL);
    }
}

static void ebnhlz_on_death(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) sh_kit_despawn_tokens(rt, slot, SH_TOK_MINE_TRAP);
}

static bool kit_char_4046_ebnhlz(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opa_sel_skill(ctx, "skchr_ebnhlz_1", "skchr_ebnhlz_2", "skchr_ebnhlz_3", 3);
    ctx->st->i[0] = sel;
    ctx->st->i[3] = u->stat_attacks;
    ctx->st->i[5] = -1;

    opa_hook(ctx, SH_HOOK_TICK, ebnhlz_on_tick, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_DAMAGED, ebnhlz_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_DEATH, ebnhlz_on_death, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", 0.2), opa_base_bat(b, u, 3.0), true);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opa_sp_cost(u, 20.0), opa_init_sp(u, 10.0), opa_dur(u, 5.0), &sb,
            ebnhlz_s1_start, ebnhlz_s1_end, NULL, NULL);
    } else if (sel == 2) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            opa_sp_cost(u, 15.0), opa_init_sp(u, 5.0), false, ebnhlz_s2_start, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.80);
        sb.aspd = sh_kit_bb(u, "attack_speed", 40.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opa_sp_cost(u, 35.0), opa_init_sp(u, 20.0), opa_dur(u, 30.0), &sb,
            ebnhlz_s3_start, ebnhlz_s3_end, NULL, NULL);
    }
    return true;
}

/* =========================================================================
 * 21. char_4123_ela — Ela (op-ela.js)
 *     Trapmaster Specialist: Grzmot mines (stock 4, 1.35 trigger, 1.7 effect:
 *     S1 sluggish+hit-rate cut, S2 stun, S3 sluggish+fragile; triggers at Ela's
 *     position on death/retreat), T2 Bullseye 30%/50% (100% vs influenced)
 *     for 1.6/1.8x ATK scale, S1 SP_FULL +1 trap + noSp full, S2 DEF+DEF ignore
 *     +1.1 splash +1 trap on end, S3 ammo(40) ATK+batMod +2 traps on end.
 * ========================================================================= */

static void ela_add_influence(ShBattle *b, ShUnit *u, ShUnit *e, double dur, double phys, double arts) {
    if (!b || !u || !e || !e->alive || !(dur > 0.0)) return;
    int32_t idx = -1, free_idx = -1;
    for (int32_t i = 0; i < OPA_INFL_CAP; i++) {
        if (g_opa_infl[i].active) {
            if (g_opa_infl[i].battle == b && g_opa_infl[i].src_slot == u->slot &&
                g_opa_infl[i].enemy_slot == e->slot && g_opa_infl[i].enemy_id == e->id) { idx = i; break; }
        } else if (free_idx < 0) free_idx = i;
    }
    if (idx < 0) idx = free_idx >= 0 ? free_idx : ((u->slot * 7 + e->slot) % OPA_INFL_CAP);
    g_opa_infl[idx] = (OpAInfluence){
        true, b, u->slot, u->id, e->slot, e->id, b->time + dur,
        fmax(0.0, -phys), fmax(0.0, -arts)
    };
}

static bool ela_is_influenced(const ShBattle *b, int32_t u_slot, int32_t u_id, const ShUnit *e) {
    for (int32_t i = 0; i < OPA_INFL_CAP; i++) {
        const OpAInfluence *inf = &g_opa_infl[i];
        if (inf->active && inf->battle == b && inf->src_slot == u_slot && inf->src_id == u_id &&
            inf->enemy_slot == e->slot && inf->enemy_id == e->id && inf->until > b->time + 1e-9) {
            return true;
        }
    }
    return false;
}

static void ela_mine_effect(ShBattle *b, ShUnit *u, double cx, double cy, int32_t kind) {
    int32_t foes[32];
    int32_t fn = sh_kit_enemies_in_radius(b, u->slot, cx, cy, 1.7, false, true, false, foes, 32);
    for (int32_t i = 0; i < fn; i++) {
        ShUnit *e = &b->units[foes[i]];
        if (kind == 2) {
            double stn = sh_kit_bb(u, "stun", 3.5);
            if (stn > 0.0) sh_kit_apply_status(b, e->slot, u->slot, SH_STATUS_STUN, stn, 0.0);
            ela_add_influence(b, u, e, stn, 0.0, 0.0);
        } else if (kind == 3) {
            double sl = sh_kit_bb(u, "sluggish", 6.0);
            if (sl > 0.0) sh_kit_apply_status(b, e->slot, u->slot, SH_STATUS_SLUGGISH, sl, 0.0);
            ela_add_influence(b, u, e, sl, 0.0, 0.0);
            double fv = sh_kit_bb(u, "damage_scale", 1.35) - 1.0;
            double fd = sh_kit_bb(u, "weak[limit]", 6.0);
            if (fv > 0.0 && fd > 0.0 && e->alive) sh_kit_apply_status(b, e->slot, u->slot, SH_STATUS_FRAGILE, fd, fv);
        } else {
            double sl = sh_kit_bb(u, "sluggish", 4.0);
            double dur = sh_kit_bb(u, "duration", 8.0);
            if (sl > 0.0) sh_kit_apply_status(b, e->slot, u->slot, SH_STATUS_SLUGGISH, sl, 0.0);
            ela_add_influence(b, u, e, dur,
                sh_kit_bb(u, "damage_hitrate_physical", -0.35),
                sh_kit_bb(u, "damage_hitrate_magical", -0.35));
        }
    }
}

static void ela_gain_traps(ShOpKitState *st, int32_t n) {
    if (!st || n <= 0) return;
    int32_t lim = st->i[2] > 0 ? st->i[2] : 4;
    st->i[1] += n;
    if (st->i[1] > lim) st->i[1] = lim;
}

static void ela_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)b; (void)ud;
    ela_gain_traps(sh_kit_state_unit(u), 1);
}

static void ela_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) p->splash_radius = sh_kit_bb(u, "attack@projectile_range", 1.1);
}

static void ela_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    opa_restore_profile(b, u);
    ela_gain_traps(sh_kit_state_unit(u), (int32_t)fmax(1.0, floor(sh_kit_bb(u, "cnt", 1.0))));
}

static void ela_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)b; (void)reason; (void)ud;
    ela_gain_traps(sh_kit_state_unit(u), (int32_t)fmax(1.0, floor(sh_kit_bb(u, "cnt", 2.0))));
}

static void ela_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || !sh_kit_unit_up(u)) return;
    if (st->i[0] == 1) {
        ShKitBuffSpec fb = {0}; fb.flags = SH_FLAG_NO_SP;
        sh_kit_hold_buff(b, slot, slot, "talent:ela:full", st->i[1] >= st->i[2], &fb);
    }
    /* Periodic deployment of held trap onto ground enemy approach if none active */
    if (st->i[1] > 0 && b->time >= st->f[0] + 5.0) {
        int32_t foes[8];
        if (sh_kit_enemies_in_range(b, slot, NULL, 0, false, true, false, foes, 8) > 0) {
            ShUnit *e = &b->units[foes[0]];
            ela_mine_effect(b, u, e->x, e->y, st->i[0]);
            st->i[1]--;
            st->f[0] = b->time;
        }
    }
}

static void ela_on_dmg_calc(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opa_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY) return;
    double sc = sh_kit_talent_bb(u, 1, "atk_scale", 1.60);
    double pr = sh_kit_talent_bb(u, 1, "prob", 0.30);
    if (sc > 1.0 && (ela_is_influenced(b, slot, u->id, e) || (pr > 0.0 && sh_rng_next(&b->rng) < pr))) {
        hc->amount *= sc;
    }
}

static void ela_on_death(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || b->finished) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    ela_mine_effect(b, u, u->x, u->y, st ? st->i[0] : 3);
}

static bool kit_char_4123_ela(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opa_sel_skill(ctx, "skchr_ela_1", "skchr_ela_2", "skchr_ela_3", 3);
    ctx->st->i[0] = sel;
    ctx->st->i[2] = 4;
    ctx->st->i[1] = (int32_t)fmin(4.0, floor(sh_kit_talent_bb(u, 0, "cnt", 4.0)));
    ctx->st->f[0] = -10.0;

    if (sh_kit_once(ctx->rt, "opa:miss_hook")) {
        opa_hook(ctx, SH_HOOK_HIT, opa_miss_on_hit, NULL, 280, false);
    }
    opa_hook(ctx, SH_HOOK_DAMAGE_CALCULATE, ela_on_dmg_calc, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_TICK, ela_on_tick, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_DEATH, ela_on_death, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            opa_sp_cost(u, 21.0), opa_init_sp(u, 0.0), false, ela_s1_start, NULL, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.def_pct = sh_kit_bb(u, "def", 1.20);
        sb.def_ignore_flat = sh_kit_bb(u, "def_penetrate_fixed", 300.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            opa_sp_cost(u, 19.0), opa_init_sp(u, 0.0), opa_dur(u, 20.0), &sb,
            ela_s2_start, ela_s2_end, NULL, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.70);
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", -0.25), opa_base_bat(b, u, 0.85), false);
        int32_t ammo = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "attack@trigger_time", 40.0)));
        sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opa_sp_cost(u, 40.0), opa_init_sp(u, 20.0), ammo, &sb,
            NULL, ela_s3_end, NULL, NULL);
    }
    return true;
}

/* =========================================================================
 * 22. char_377_gdglow — Goldenglow (op-gdglow.js)
 *     Mech-Accord Caster: FUN-X/Y funnel ramp, T1 skill drone self-destruct
 *     (pity stacks 1..40, 1.1 radius arts blast), T2 RES ignore 18/23,
 *     S1 2 drones ATK+ASPD, S2 SP_FULL toggle 2 drones ATK, S3 global 3 drones
 *     ATK + sluggish on drone hits & blasts.
 * ========================================================================= */

static int32_t gdglow_pick_target(ShBattle *b, ShUnit *u, bool global) {
    if (global) {
        int32_t cands[SH_MAX_ENEMIES];
        int32_t cn = 0;
        for (int32_t i = 0; i < b->enemy_count && cn < SH_MAX_ENEMIES; i++) {
            ShUnit *e = &b->units[b->enemy_slots[i]];
            if (!sh_kit_can_target_enemy(b, u, e, true, false, false)) continue;
            cands[cn++] = e->slot;
        }
        if (cn <= 0) return -1;
        sh_kit_sort_targets(b, u->slot, cands, cn, SH_SORT_NEAREST_GOAL);
        return cands[0];
    }
    int32_t tgts[2];
    return sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, tgts) > 0 ? tgts[0] : -1;
}

static void gdglow_drones_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st && st->i[0] == 2) opa_apply_range(b, u, OPA_GRID_GDGLOW_S2, 14);
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) p->no_attack = true;
    int32_t n = 1 + (int32_t)fmax(0.0, floor(sh_kit_bb(u, "attack@cnt", 1.0)));
    if (n > 4) n = 4;
    if (st) st->i[1] = n;
    OpAUnitAux *aux = opa_aux_get(b, u, true);
    if (aux) {
        for (int32_t i = 0; i < n; i++) {
            aux->ai[i] = -1;       /* lock slot */
            aux->ai[4 + i] = -1;   /* lock id */
            aux->ai[8 + i] = -1;   /* ramp target id */
            aux->af[i] = 0.0;      /* cd */
            aux->af[4 + i] = 0.0;  /* ramp scale */
            if (aux->ai[12 + i] <= 0) aux->ai[12 + i] = 1; /* pity stack */
        }
    }
}

static void gdglow_drones_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    OpAUnitAux *aux = opa_aux_get(b, u, false);
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!aux || !st || !sh_kit_unit_up(u)) return;
    bool global = (st->i[0] == 3);
    double sluggish = global ? sh_kit_bb(u, "attack@sluggish", 0.5) : 0.0;
    double f_init = sh_kit_trait_bb(u, "init_atk_scale", 0.20);
    double f_delta = sh_kit_trait_bb(u, "delta_atk_scale", 0.15);
    double f_max = sh_kit_trait_bb(u, "max_atk_scale", 1.10);
    double prob = sh_kit_talent_bb(u, 0, "attack@prob", 0.10);
    double bsc = sh_kit_talent_bb(u, 0, "attack@atk_scale_2", 3.15);
    int32_t max_st = (int32_t)fmax(1.0, floor(sh_kit_talent_bb(u, 0, "attack@max_stack_cnt", 40.0)));
    double iv = sh_unit_stats_fast(b, u)->interval;
    if (iv < 0.1) iv = 1.3;

    int32_t n = st->i[1];
    if (n > 4) n = 4;
    for (int32_t i = 0; i < n && u->alive; i++) {
        aux->af[i] = fmax(0.0, aux->af[i] - dt);
        int32_t lslot = aux->ai[i];
        if (lslot >= 0) {
            if (!opa_valid_slot(b, lslot) || b->units[lslot].id != aux->ai[4 + i] ||
                !sh_kit_can_target_enemy(b, u, &b->units[lslot], true, false, false)) {
                aux->ai[i] = -1;
            }
        }
        if (aux->ai[i] < 0) {
            int32_t pick = gdglow_pick_target(b, u, global);
            if (pick < 0) continue;
            aux->ai[i] = pick;
            aux->ai[4 + i] = b->units[pick].id;
            aux->ai[8 + i] = -1;
        }
        if (aux->af[i] > 1e-9) continue;
        aux->af[i] = iv;
        ShUnit *tgt = &b->units[aux->ai[i]];
        double ramp = (aux->ai[8 + i] == tgt->id) ? fmin(f_max, aux->af[4 + i] + f_delta) : f_init;
        aux->ai[8 + i] = tgt->id;
        aux->af[4 + i] = ramp;

        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, ramp);
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, tgt->slot, &o);
        if (sluggish > 0.0 && tgt->alive) sh_kit_apply_status(b, tgt->slot, u->slot, SH_STATUS_SLUGGISH, sluggish, 0.0);

        /* T1 self-destruct roll */
        if (prob > 0.0 && bsc > 0.0 && u->alive) {
            int32_t k = aux->ai[12 + i] > 0 ? aux->ai[12 + i] : 1;
            if (k > max_st || sh_rng_next(&b->rng) < fmin(1.0, prob * (double)k)) {
                aux->ai[12 + i] = 1;
                double bx = tgt->x, by = tgt->y;
                aux->ai[i] = -1;
                int32_t foes[128];
                int32_t fn = sh_kit_enemies_in_radius(b, u->slot, bx, by, 1.1, true, false, false, foes, 128);
                for (int32_t f = 0; f < fn; f++) {
                    ShKitDmgOpts bo;
                    sh_kit_dmg_opts_default(&bo, SH_DMG_ARTS, bsc);
                    bo.is_skill = true;
                    bo.is_splash = true;
                    sh_kit_deal_damage(b, u->slot, foes[f], &bo);
                    if (sluggish > 0.0 && b->units[foes[f]].alive) {
                        sh_kit_apply_status(b, foes[f], u->slot, SH_STATUS_SLUGGISH, sluggish, 0.0);
                    }
                }
            } else {
                aux->ai[12 + i] = (k < max_st + 1) ? (k + 1) : (max_st + 1);
            }
        }
    }
}

static void gdglow_drones_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st && st->i[0] == 2) opa_restore_range(b, u);
    opa_restore_profile(b, u);
}

static void gdglow_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opa_valid_slot(b, slot) || !opa_valid_slot(b, hc->target_slot)) return;
    if (hc->dmg_type == SH_DMG_ELEMENTAL) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY || !sh_kit_unit_up(u)) return;
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!st || (st->flags & (SH_KIT_ST_FLAG_USER_BASE << 0))) return;
    /* Normal attacks only: Mech-Accord Caster attached funnel drone addition */
    if (rt && sh_kit_skill_active(rt, slot)) return;
    double f_init = sh_kit_trait_bb(u, "init_atk_scale", 0.20);
    double f_delta = sh_kit_trait_bb(u, "delta_atk_scale", 0.15);
    double f_max = sh_kit_trait_bb(u, "max_atk_scale", 1.10);
    double ramp = (st->i[2] == e->id) ? fmin(f_max, st->f[0] + f_delta) : f_init;
    st->i[2] = e->id;
    st->f[0] = ramp;
    if (e->alive && e->hp > 0.0 && ramp > 0.0) {
        st->flags |= (SH_KIT_ST_FLAG_USER_BASE << 0);
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, ramp);
        o.is_talent = true;
        sh_kit_deal_damage(b, slot, e->slot, &o);
        st->flags &= ~(SH_KIT_ST_FLAG_USER_BASE << 0);
    }
}

static void gdglow_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) { st->i[2] = -1; st->f[0] = 0.0; }
    OpAUnitAux *aux = opa_aux_get(b, u, true);
    if (aux) {
        for (int32_t i = 0; i < 4; i++) aux->ai[12 + i] = 1;
    }
}

static bool kit_char_377_gdglow(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opa_sel_skill(ctx, "skchr_gdglow_1", "skchr_gdglow_2", "skchr_gdglow_3", 3);
    ctx->st->i[0] = sel;
    ctx->st->i[2] = -1;
    ctx->st->f[0] = 0.0;

    /* T2 RES ignore */
    double pen = sh_kit_talent_bb(u, 1, "magic_resist_penetrate_fixed", 18.0);
    if (pen > 0.0) {
        ShKitBuffSpec ps = {0}; ps.res_ignore_flat = pen; ps.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "talent:gdglow:pen", &ps);
    }
    opa_hook(ctx, SH_HOOK_DEPLOY, gdglow_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_DAMAGED, gdglow_on_damaged, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.55);
        sb.aspd = sh_kit_bb(u, "attack_speed", 40.0);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opa_sp_cost(u, 30.0), opa_init_sp(u, 15.0), opa_dur(u, 25.0), &sb,
            gdglow_drones_start, gdglow_drones_end, gdglow_drones_tick, NULL);
        if (sk) sk->manual = true;
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.65);
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            opa_sp_cost(u, 60.0), opa_init_sp(u, 0.0), 0.0, &sb,
            gdglow_drones_start, gdglow_drones_end, gdglow_drones_tick, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.75);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_GDGLOW_SKILL_2, SH_SP_TIME,
            opa_sp_cost(u, 35.0), opa_init_sp(u, 20.0), opa_dur(u, 30.0), &sb,
            gdglow_drones_start, gdglow_drones_end, gdglow_drones_tick, NULL);
        if (sk) sk->manual = true;
    }
    return true;
}

/* =========================================================================
 * 23. char_225_haak — Aak (op-haak.js)
 *     Geek Specialist: 1% max HP/s non-lethal drain, GEE-X HP>=80% +0.25 SP/s,
 *     T1 random 1 of 4 (heal/atk_scale/sluggish/stun; GEE-X stg2+ prob all 4),
 *     T2 healingTakenMul + GEE-Y stg2+ deploy heal front ally,
 *     S1 ASPD, S2/S3 15x500 phys shots on front ally then HP+DEF / ATK+ASPD buff.
 * ========================================================================= */

static void haak_stimulant(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool is_s3) {
    int32_t tslot = opa_pick_front_ally(b, u, false);
    if (tslot < 0) return;
    ShUnit *t = &b->units[tslot];
    double dmg = sh_kit_bb(u, "damage", 500.0);
    double dur = (sk && sk->duration > 0.0) ? sk->duration : opa_dur(u, is_s3 ? 20.0 : 30.0);
    for (int32_t i = 0; i < 15 && t->alive && u->alive; i++) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 0.0);
        o.flat_amount = dmg;
        o.is_skill = true;
        o.ignore_select = true;
        sh_kit_deal_damage(b, u->slot, t->slot, &o);
    }
    if (!(dur > 0.0)) return;
    ShKitBuffSpec mb = {0};
    if (is_s3) {
        mb.atk_pct = sh_kit_bb(u, "atk", 0.50);
        mb.aspd = sh_kit_bb(u, "attack_speed", 50.0);
    } else {
        mb.hp_pct = sh_kit_bb(u, "max_hp", 0.50);
        mb.def_pct = sh_kit_bb(u, "def", 0.50);
    }
    if (u->alive) sh_kit_add_timed_buff(b, u->slot, u->slot, is_s3 ? "haak:s3:self" : "haak:s2:self", dur, &mb);
    if (t->alive && t != u) {
        char key[40];
        snprintf(key, sizeof(key), "haak:%s:%d", is_s3 ? "s3" : "s2", u->id);
        sh_kit_add_timed_buff(b, t->slot, u->slot, key, dur, &mb);
    }
}

static void haak_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    haak_stimulant(sk, b, u, false);
}

static void haak_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    haak_stimulant(sk, b, u, true);
}

static void haak_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opa_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY) return;
    double hr = sh_kit_talent_bb(u, 0, "hp_ratio", 0.15);
    double sc = sh_kit_talent_bb(u, 0, "atk_scale", 1.50);
    double sl = sh_kit_talent_bb(u, 0, "sluggish", 1.4);
    double st = sh_kit_talent_bb(u, 0, "stun", 1.0);
    double all_p = sh_kit_talent_bb(u, 0, "prob", 0.0);
    bool all = (all_p > 0.0 && sh_rng_next(&b->rng) < all_p);
    int32_t pick = all ? -1 : sh_rng_int(&b->rng, 4);
    if (all || pick == 0) hc->amount *= sc;
    if ((all || pick == 1) && sl > 0.0) sh_kit_apply_status(b, e->slot, slot, SH_STATUS_SLUGGISH, sl, 0.0);
    if ((all || pick == 2) && st > 0.0) sh_kit_apply_status(b, e->slot, slot, SH_STATUS_STUN, st, 0.0);
    if ((all || pick == 3) && hr > 0.0) sh_kit_heal(b, slot, slot, sh_unit_stats_fast(b, u)->max_hp * hr, false, 0.0, false);
}

static void haak_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!st || !sh_kit_unit_up(u)) return;
    double dt = hc ? hc->dt : SH_TICK;

    /* Geek trait drain: in real battles kits_shared.c already drains 3% maxHP/s (matching profession default);
     * in synthetic unit-test arenas without profession drain, apply trait.hp_ratio non-lethally. */
    if (opa_is_synthetic_arena(rt, slot)) {
        st->f[0] += dt;
        if (st->f[0] >= 1.0 - 1e-9) {
            st->f[0] -= 1.0;
            double mhp = sh_unit_stats_fast(b, u)->max_hp;
            double loss = mhp * sh_kit_trait_bb(u, "hp_ratio", 0.01);
            if (u->hp - loss < 1.0) loss = fmax(0.0, u->hp - 1.0);
            if (loss > 0.0) sh_deal_hp_lose(b, slot, slot, loss);
        }
    }

    /* GEE-X HP >= 80% +0.25 SP/s (hidden module talent[2]) */
    double sp = opa_hidden_bb(rt, u, "sp_recovery_per_sec", 0.0);
    if (sp > 0.0) {
        ShKitBuffSpec sb = {0}; sb.sp_recovery_flat = sp;
        sh_kit_hold_buff(b, slot, slot, "module:haak:sp", opa_hp_ratio(b, u) >= 0.80 - 1e-9, &sb);
    }
}

static void haak_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || hc->value > 0.5) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) st->f[0] = 0.0;
    double hs = sh_kit_talent_bb(u, 1, "healinrange.heal_scale", 0.0);
    if (hs > 0.0) {
        int32_t tslot = opa_pick_front_ally(b, u, true);
        if (tslot >= 0) sh_kit_heal(b, slot, tslot, sh_unit_stats_fast(b, u)->atk * hs, false, 0.0, false);
    }
}

static bool kit_char_225_haak(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opa_sel_skill(ctx, "skchr_haak_1", "skchr_haak_2", "skchr_haak_3", 3);
    ctx->st->i[0] = sel;

    /* T2 healingTakenMul */
    double hmul = sh_kit_talent_bb(u, 1, "heal_scale", 1.25);
    if (hmul != 1.0) {
        ShKitBuffSpec hb = {0}; hb.healing_taken_mul = hmul; hb.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "talent:haak:heal", &hb);
    }

    opa_hook(ctx, SH_HOOK_HIT, haak_on_hit, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_TICK, haak_on_tick, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_DEPLOY, haak_on_deploy, (void *)(intptr_t)u->slot, -10, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.aspd = sh_kit_bb(u, "attack_speed", 60.0);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opa_sp_cost(u, 25.0), opa_init_sp(u, 10.0), opa_dur(u, 20.0), &sb, NULL, NULL, NULL, NULL);
        if (sk) sk->manual = true;
    } else if (sel == 2) {
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opa_sp_cost(u, 32.0), opa_init_sp(u, 15.0), opa_dur(u, 30.0), NULL,
            haak_s2_start, NULL, NULL, NULL);
        if (sk) sk->manual = true;
    } else {
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opa_sp_cost(u, 32.0), opa_init_sp(u, 15.0), opa_dur(u, 20.0), NULL,
            haak_s3_start, NULL, NULL, NULL);
        if (sk) sk->manual = true;
    }
    return true;
}

/* =========================================================================
 * 24. char_4202_haruka — Haruka (op-haruka.js)
 *     Abjurer Supporter: heals during skill (75% ATK, BLS-Y 2 targets),
 *     T1 Bubble (30% shelter on lowest-HP unbubbled ally each attack/idle,
 *     breaks 0.5s after enemy HP dmg), T2 bubble break heals cached ATK*scale
 *     (+ BLS-Y stg2+ 20% 1 SP), S1 ASPD + breaking bubble passes to 8-neighbor,
 *     S2 2nd+ cast infinite + heal splash arts, S3 y-8 ATK+batMod + rescaled
 *     bubbles + enemy triggering bubble levitated + arts DoT.
 * ========================================================================= */

static bool haruka_has_bubble(const ShBattle *b, int32_t ally_slot) {
    return sh_kit_has_buff(b, ally_slot, "haruka:bubble");
}

static void haruka_give_bubble(ShBattle *b, ShUnit *u, ShUnit *ally) {
    if (!b || !u || !ally || !sh_kit_unit_up(ally) || haruka_has_bubble(b, ally->slot)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShOpKitState *st = sh_kit_state_unit(u);
    double sh = sh_kit_talent_bb(u, 0, "damage_resistance", 0.30);
    if (st && st->i[0] == 3 && rt && sh_kit_skill_active(rt, u->slot)) {
        sh *= sh_kit_bb(u, "damage_resistance_scale", 1.50);
    }
    int32_t idx = -1;
    for (int32_t i = 0; i < OPA_BUBBLE_CAP; i++) {
        if (!g_opa_bubbles[i].active || g_opa_bubbles[i].battle != b) { idx = i; break; }
    }
    if (idx < 0) idx = ally->slot % OPA_BUBBLE_CAP;
    g_opa_bubbles[idx] = (OpABubble){
        true, b, u->slot, u->id, ally->slot, ally->id,
        sh, sh_unit_stats_fast(b, u)->atk,
        sh_kit_talent_bb(u, 1, "heal_scale", 0.28),
        sh_kit_talent_bb(u, 1, "prob", 0.0),
        sh_kit_talent_bb(u, 1, "sp", 0.0),
        false, 0.0
    };
    ShKitBuffSpec bb = {0};
    bb.phys_taken_mul = fmax(0.0, 1.0 - sh);
    bb.arts_taken_mul = fmax(0.0, 1.0 - sh);
    sh_kit_add_buff(b, ally->slot, u->slot, "haruka:bubble", &bb);
}

static int32_t haruka_grant(ShBattle *b, ShUnit *u) {
    if (!b || !sh_kit_unit_up(u)) return 0;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShOpKitState *st = sh_kit_state_unit(u);
    int32_t cnt = (int32_t)fmax(1.0, floor(sh_kit_talent_bb(u, 0, "max_target_shield", 1.0)));
    if (st && st->i[0] == 2 && rt && sh_kit_skill_active(rt, u->slot)) {
        cnt += (int32_t)fmax(0.0, floor(sh_kit_bb(u, "max_target_shield_add", 1.0)));
    }
    int32_t allies[32];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, false, allies, 32);
    sh_kit_sort_targets(b, u->slot, allies, an, SH_SORT_LOWEST_HP_RATIO);
    int32_t given = 0;
    for (int32_t i = 0; i < an && given < cnt; i++) {
        if (!haruka_has_bubble(b, allies[i])) {
            haruka_give_bubble(b, u, &b->units[allies[i]]);
            given++;
        }
    }
    return given;
}

static void haruka_rescale_bubbles(ShBattle *b, ShUnit *u, bool s3_active) {
    double sh = sh_kit_talent_bb(u, 0, "damage_resistance", 0.30);
    if (s3_active) {
        sh *= sh_kit_bb(u, "damage_resistance_scale", 1.50);
    }
    for (int32_t i = 0; i < OPA_BUBBLE_CAP; i++) {
        OpABubble *bu = &g_opa_bubbles[i];
        if (!bu->active || bu->battle != b || bu->src_slot != u->slot) continue;
        bu->shelter = sh;
        if (opa_valid_slot(b, bu->ally_slot) && b->units[bu->ally_slot].alive) {
            ShKitBuffSpec bb = {0};
            bb.phys_taken_mul = fmax(0.0, 1.0 - sh);
            bb.arts_taken_mul = fmax(0.0, 1.0 - sh);
            sh_kit_add_buff(b, bu->ally_slot, u->slot, "haruka:bubble", &bb);
        }
    }
}

static void haruka_set_heal_mode(ShBattle *b, ShUnit *u, int32_t targets) {
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) {
        p->is_heal = true;
        p->dmg_type = SH_DMG_HEAL;
        p->max_targets = targets > 0 ? targets : 1;
        p->dmg_mul = sh_kit_trait_bb(u, "heal_scale", 0.75);
    }
}

static void haruka_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    haruka_set_heal_mode(b, u, (int32_t)fmax(1.0, floor(sh_kit_trait_bb(u, "attack@max_target_heal", 1.0))));
}

static void haruka_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    opa_restore_profile(b, u);
}

static void haruka_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    int32_t ht = (int32_t)fmax(1.0, floor(sh_kit_trait_bb(u, "attack@max_target_heal", 1.0))) +
                 (int32_t)fmax(0.0, floor(sh_kit_bb(u, "attack@max_target_heal_add", 1.0)));
    haruka_set_heal_mode(b, u, ht);
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) {
        st->i[1]++;
        bool endless = (st->i[1] >= 2);
        double atk = endless ? sh_kit_bb(u, "atk", 0.25) : sh_kit_bb(u, "haruka_s_2[first].atk", 0.0);
        if (atk != 0.0) {
            ShKitBuffSpec ab = {0}; ab.atk_pct = atk;
            sh_kit_add_buff(b, u->slot, u->slot, "haruka:s2:atk", &ab);
        }
        if (endless) {
            st->flags |= SH_KIT_ST_FLAG_TOGGLED;
            if (sk) sk->time_left = INFINITY;
        }
    }
}

static void haruka_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)b; (void)dt; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st && (st->flags & SH_KIT_ST_FLAG_TOGGLED) && sk) sk->time_left = fmax(sk->time_left, sk->duration);
}

static void haruka_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sh_kit_remove_buff_tag(b, u->slot, "haruka:s2:atk");
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) st->flags &= ~SH_KIT_ST_FLAG_TOGGLED;
    opa_restore_profile(b, u);
}

static void haruka_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    haruka_set_heal_mode(b, u, (int32_t)fmax(1.0, floor(sh_kit_trait_bb(u, "attack@max_target_heal", 1.0))));
    opa_apply_range(b, u, OPA_GRID_HARUKA_S3, 23);
    haruka_rescale_bubbles(b, u, true);
}

static void haruka_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    opa_restore_profile(b, u);
    opa_restore_range(b, u);
    haruka_rescale_bubbles(b, u, false);
}

static void haruka_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opa_valid_slot(b, slot)) return;
    ShOpKitState *st = sh_kit_state_unit(&b->units[slot]);
    if (st) {
        st->i[1] = 0;
        st->flags &= ~SH_KIT_ST_FLAG_TOGGLED;
    }
}

static void haruka_on_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (sh_kit_unit_up(u)) {
        if (st) st->i[3] = u->stat_attacks;
        haruka_grant(b, u);
    }
}

static void haruka_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!st) return;

    /* Grant bubble on attack/heal or idle interval */
    if (sh_kit_unit_up(u)) {
        if (u->stat_attacks > st->i[3]) {
            st->i[3] = u->stat_attacks;
            haruka_grant(b, u);
        } else if (!u->had_target && u->atk_cd <= 1e-9 && opa_unit_can_act(b, u)) {
            if (haruka_grant(b, u) > 0) u->atk_cd = sh_unit_stats_fast(b, u)->interval;
        }
    }

    /* Break due bubbles */
    for (int32_t i = 0; i < OPA_BUBBLE_CAP; i++) {
        OpABubble *bu = &g_opa_bubbles[i];
        if (!bu->active || bu->battle != b || bu->src_slot != slot) continue;
        if (!opa_valid_slot(b, bu->ally_slot) || !b->units[bu->ally_slot].alive ||
            b->units[bu->ally_slot].id != bu->ally_id) {
            bu->active = false;
            continue;
        }
        if (bu->breaking && b->time >= bu->break_at - 1e-9) {
            bu->active = false;
            ShUnit *a = &b->units[bu->ally_slot];
            sh_kit_remove_buff_tag(b, a->slot, "haruka:bubble");
            if (bu->heal_scale > 0.0) {
                sh_kit_heal(b, slot, a->slot, bu->cached_atk * bu->heal_scale, false, 0.0, false);
                if (bu->sp_prob > 0.0 && bu->sp_amt > 0.0 && rt && sh_rng_next(&b->rng) < bu->sp_prob) {
                    sh_kit_grant_sp(rt, a->slot, bu->sp_amt, SH_SP_REASON_GRANT);
                }
            }
            /* S1 pass bubble to 8-neighbor */
            if (st->i[0] == 1 && rt && sh_kit_skill_active(rt, slot) && sh_kit_unit_up(u)) {
                int32_t nb[16];
                int32_t nn = sh_kit_allies_in_radius(b, a->slot, a->x, a->y, 1.5, true, false, nb, 16);
                sh_kit_sort_targets(b, slot, nb, nn, SH_SORT_LOWEST_HP_RATIO);
                for (int32_t k = 0; k < nn; k++) {
                    if (!haruka_has_bubble(b, nb[k])) { haruka_give_bubble(b, u, &b->units[nb[k]]); break; }
                }
            }
        }
    }

    /* S3 levitation DoT */
    for (int32_t i = 0; i < OPA_FLOAT_CAP; i++) {
        OpAFloatDot *fd = &g_opa_floats[i];
        if (!fd->active || fd->battle != b || fd->src_slot != slot) continue;
        if (!opa_valid_slot(b, fd->enemy_slot) || !b->units[fd->enemy_slot].alive ||
            b->units[fd->enemy_slot].id != fd->enemy_id || b->time >= fd->until ||
            !(sh_unit_stats_fast(b, &b->units[fd->enemy_slot])->flags & SH_FLAG_LEVITATE)) {
            fd->active = false;
            continue;
        }
        if (b->time >= fd->next_at - 1e-9) {
            fd->next_at += fd->iv;
            if (sh_kit_unit_up(u)) fd->last_atk = sh_unit_stats_fast(b, u)->atk;
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 0.0);
            o.flat_amount = fd->last_atk * fd->scale;
            o.is_skill = true; o.is_dot = true; o.bypass_dodge = true;
            sh_kit_deal_damage(b, slot, fd->enemy_slot, &o);
        }
    }
}

static void haruka_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !(hc->amount > 0.0) || hc->dmg_type == SH_DMG_ELEMENTAL ||
        !opa_valid_slot(b, hc->target_slot) || !opa_valid_slot(b, hc->source_slot)) return;
    ShUnit *a = &b->units[hc->target_slot];
    ShUnit *src = &b->units[hc->source_slot];
    if (a->side != SH_SIDE_ALLY || src->side != SH_SIDE_ENEMY) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);

    for (int32_t i = 0; i < OPA_BUBBLE_CAP; i++) {
        OpABubble *bu = &g_opa_bubbles[i];
        if (!bu->active || bu->battle != b || bu->src_slot != slot || bu->ally_slot != a->slot) continue;
        /* S3 levitate attacker (skip invulnerable / untargetable) */
        if (st && st->i[0] == 3 && rt && sh_kit_skill_active(rt, slot) && sh_kit_unit_up(u) && src->alive) {
            uint64_t sf = sh_unit_stats_fast(b, src)->flags;
            double ldur = sh_kit_bb(u, "levitate_duration", 3.0);
            if (!(sf & (SH_FLAG_INVULNERABLE | SH_FLAG_UNTARGETABLE)) && ldur > 0.0 &&
                sh_kit_apply_status(b, src->slot, slot, SH_STATUS_LEVITATE, ldur, 0.0)) {
                int32_t fi = -1;
                for (int32_t k = 0; k < OPA_FLOAT_CAP; k++) {
                    if (g_opa_floats[k].active && g_opa_floats[k].battle == b &&
                        g_opa_floats[k].src_slot == slot && g_opa_floats[k].enemy_slot == src->slot) {
                        fi = k; break;
                    }
                    if (fi < 0 && (!g_opa_floats[k].active || g_opa_floats[k].battle != b)) fi = k;
                }
                if (fi < 0) fi = (slot * 3 + src->slot) % OPA_FLOAT_CAP;
                g_opa_floats[fi] = (OpAFloatDot){
                    true, b, slot, u->id, src->slot, src->id,
                    sh_unit_stats_fast(b, u)->atk,
                    sh_kit_bb(u, "atk_scale", 0.80),
                    fmax(0.1, sh_kit_bb(u, "interval", 1.0)),
                    b->time + 0.5, b->time + ldur + 0.05
                };
            }
        }
        if (!bu->breaking) {
            bu->breaking = true;
            bu->break_at = b->time + sh_kit_talent_bb(u, 0, "interval", 0.5);
        }
    }
}

static void haruka_on_heal(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !(hc->amount > 0.0) || !opa_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!st || st->i[0] != 2 || !rt || !sh_kit_skill_active(rt, slot)) return;
    double sc = sh_kit_bb(u, "atk_scale_extra", 1.20);
    int32_t max_e = (int32_t)floor(sh_kit_bb(u, "max_target_extra", 3.0));
    double rad = sh_kit_bb(u, "ability_range_radius", 1.7);
    if (!(sc > 0.0) || max_e <= 0) return;
    ShUnit *t = &b->units[hc->target_slot];
    const ShUnitStats *ts = sh_unit_stats_fast(b, t);
    if (ts->flags & (SH_FLAG_NO_HEAL | SH_FLAG_HEAL_FREE)) return;
    double eff_heal = hc->amount * sh_unit_stats_fast(b, u)->healing_dealt_mul * ts->healing_taken_mul;
    if (!(eff_heal > 0.0)) return;
    int32_t foes[128];
    int32_t fn = sh_kit_enemies_in_radius(b, slot, t->x, t->y, rad, true, false, false, foes, 128);
    sh_kit_sort_targets(b, t->slot, foes, fn, SH_SORT_NEAREST_SRC);
    int32_t take = fn < max_e ? fn : max_e;
    for (int32_t i = 0; i < take; i++) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 0.0);
        o.flat_amount = eff_heal * sc;
        o.is_skill = true;
        sh_kit_deal_damage(b, slot, foes[i], &o);
    }
}

static bool kit_char_4202_haruka(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opa_sel_skill(ctx, "skchr_haruka_1", "skchr_haruka_2", "skchr_haruka_3", 3);
    ctx->st->i[0] = sel;
    ctx->st->i[3] = u->stat_attacks;
    ctx->st->i[5] = -1;

    int32_t at = (int32_t)fmax(1.0, floor(sh_kit_trait_bb(u, "attack@max_target", opa_is_mod(ctx, "equip_1") ? 2.0 : 1.0)));
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) { p->dmg_type = SH_DMG_ARTS; p->max_targets = at; p->can_hit_fly = true; }

    opa_hook(ctx, SH_HOOK_ATTACK, haruka_on_attack, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_TICK, haruka_on_tick, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_DAMAGED, haruka_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_DEPLOY, haruka_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    if (sel == 2) opa_hook(ctx, SH_HOOK_HEAL, haruka_on_heal, (void *)(intptr_t)u->slot, -100, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.aspd = sh_kit_bb(u, "attack_speed", 50.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opa_sp_cost(u, 25.0), opa_init_sp(u, 10.0), opa_dur(u, 20.0), &sb,
            haruka_s1_start, haruka_s1_end, NULL, NULL);
    } else if (sel == 2) {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opa_sp_cost(u, 30.0), opa_init_sp(u, 15.0), opa_dur(u, 23.0), NULL,
            haruka_s2_start, haruka_s2_end, haruka_s2_tick, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.60);
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", -0.6), opa_base_bat(b, u, 1.6), false);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            opa_sp_cost(u, 50.0), opa_init_sp(u, 30.0), opa_dur(u, 40.0), &sb,
            haruka_s3_start, haruka_s3_end, NULL, NULL);
        opa_set_trigger_grid(sk, OPA_GRID_HARUKA_S3, 23);
    }
    return true;
}

/* =========================================================================
 * 25. char_1051_headb2 — Zima Alter (op-headb2.js)
 *     Earthshaker Guard: 1.0 splash 0.5x, HAM-X >=3 targets 1.15x,
 *     T1 splash dmg mul + highland tile x-5 phys+sluggish splash (S2 passive SP),
 *     T2 during skill global ops ATK+DEF aura (Ursus students 2x),
 *     S1 ATK+ASPD, S2 SP_FULL toggle (2nd+ cast infinite 2x + range 2-5),
 *     S3 9.233s 5-hammer combo w/ escalating ATK & spreading highland bind.
 * ========================================================================= */

static const double HEADB2_HAMMER_AT[5] = {
    33.0 / 30.0, 84.0 / 30.0, 133.0 / 30.0, 182.0 / 30.0, 233.0 / 30.0
};

static bool headb2_t2_mods(const ShBattle *b, const ShUnit *src, const ShUnit *tgt,
                           ShKitBuffSpec *out, void *uctx) {
    (void)b; (void)uctx;
    double a = sh_kit_talent_bb(src, 1, "atk", 0.18);
    double d = sh_kit_talent_bb(src, 1, "def", 0.18);
    double x = opa_is_student_op(tgt) ? sh_kit_talent_bb(src, 1, "scale_bonus", 2.0) : 1.0;
    out->atk_pct = a * x;
    out->def_pct = d * x;
    out->value = a * x;
    return a > 0.0 || d > 0.0;
}

static inline bool headb2_seen_get(const uint64_t *bits, int32_t k) {
    return (k >= 0 && k < SH_TILES) && ((bits[k >> 6] & (UINT64_C(1) << (k & 63))) != 0u);
}
static inline void headb2_seen_set(uint64_t *bits, int32_t k) {
    if (k >= 0 && k < SH_TILES) bits[k >> 6] |= (UINT64_C(1) << (k & 63));
}

static void headb2_highland_strike(ShBattle *b, ShUnit *u, int32_t k, double atk, bool s3) {
    const ShGrid *g = sh_battle_grid_ro(b);
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!g || !st) return;
    static const int32_t x5[5][2] = {{0,0},{1,0},{-1,0},{0,1},{0,-1}};
    int32_t kr = k / SH_COLS, kc = k % SH_COLS;
    int32_t foes[128];
    int32_t fn = 0;
    for (int32_t ei = 0; ei < b->enemy_count && fn < 128; ei++) {
        ShUnit *e = &b->units[b->enemy_slots[ei]];
        if (!sh_kit_can_target_enemy(b, u, e, false, true, false)) continue;
        bool in_x5 = false;
        for (int32_t d = 0; d < 5; d++) {
            int32_t tr = kr + x5[d][0], tc = kc + x5[d][1];
            if (sh_grid_in_rect(g, tr, tc) && sh_body_on_tile(e, tr, tc)) { in_x5 = true; break; }
        }
        if (in_x5) foes[fn++] = e->slot;
    }
    if (fn == 0) return;
    double sc = sh_kit_talent_bb(u, 0, "attack@splash_atk_scale", 0.27) *
                (s3 ? sh_kit_bb(u, "splash_atk_scale_bonus", 1.0) : 1.0);
    double slug = sh_kit_talent_bb(u, 0, "attack@sluggish", 0.5);
    double bind_dur = sh_kit_bb(u, "unmovable", 1.0);
    double hx_sc = sh_kit_trait_bb(u, "atk_scale_e", 1.0);
    int32_t hx_cnt = (int32_t)floor(sh_kit_trait_bb(u, "cnt", 999.0));
    double hx = (hx_sc != 1.0 && fn >= hx_cnt) ? hx_sc : 1.0;
    double amount = atk * sc * hx;
    if (!(amount > 0.0)) return;
    st->flags |= (SH_KIT_ST_FLAG_USER_BASE << 2);
    for (int32_t i = 0; i < fn; i++) {
        if (!b->units[foes[i]].alive) continue;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 0.0);
        o.flat_amount = amount;
        o.is_splash = true;
        o.bypass_dodge = true;
        sh_kit_deal_damage(b, u->slot, foes[i], &o);
        if (b->units[foes[i]].alive) {
            if (s3) sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_BIND, bind_dur, 0.0);
            else if (slug > 0.0) sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_SLUGGISH, slug, 0.0);
        }
    }
    st->flags &= ~(SH_KIT_ST_FLAG_USER_BASE << 2);
}

static void headb2_highland_trigger(ShBattle *b, int32_t ridx, int32_t k, int32_t step);

static void headb2_highland_sched_cb(ShBattle *b, uint32_t sched_id, int32_t fire_count, void *user_ctx) {
    (void)sched_id; (void)fire_count;
    int32_t sidx = (int32_t)(intptr_t)user_ctx;
    if (sidx < 0 || sidx >= OPA_HL_STRIKE_CAP) return;
    OpAHighlandStrike *hs = &g_opa_hl_strikes[sidx];
    if (!hs->active || hs->battle != b) return;
    int32_t ridx = hs->round_idx;
    int32_t k = hs->tile_k;
    int32_t step = hs->step;
    hs->active = false;

    if (ridx < 0 || ridx >= OPA_HL_ROUND_CAP) return;
    OpAHighlandRound *rd = &g_opa_hl_rounds[ridx];
    if (!rd->active || rd->battle != b) return;
    rd->pending_count--;

    if (opa_valid_slot(b, rd->src_slot)) {
        ShUnit *u = &b->units[rd->src_slot];
        if (u->alive && u->deployed && u->id == rd->src_id && u->deploy_seq == rd->deploy_seq) {
            headb2_highland_strike(b, u, k, rd->atk, rd->s3);
            if (step < rd->depth) {
                const ShGrid *g = sh_battle_grid_ro(b);
                static const int32_t d4[4][2] = {{1,0},{-1,0},{0,1},{0,-1}};
                int32_t kr = k / SH_COLS, kc = k % SH_COLS;
                for (int32_t d = 0; d < 4; d++) {
                    int32_t nr = kr + d4[d][0], nc = kc + d4[d][1];
                    if (!g || !sh_grid_in_rect(g, nr, nc)) continue;
                    int32_t nk = nr * SH_COLS + nc;
                    if (g->tiles[nk].height == SH_HEIGHT_HIGH && !headb2_seen_get(rd->seen, nk)) {
                        headb2_seen_set(rd->seen, nk);
                        headb2_highland_trigger(b, ridx, nk, step + 1);
                    }
                }
            }
        }
    }
    if (rd->pending_count <= 0) rd->active = false;
}

static void headb2_highland_trigger(ShBattle *b, int32_t ridx, int32_t k, int32_t step) {
    OpAHighlandRound *rd = &g_opa_hl_rounds[ridx];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rd->sp > 0.0 && rt && !sh_kit_skill_active(rt, rd->src_slot)) {
        sh_kit_grant_sp(rt, rd->src_slot, rd->sp, SH_SP_REASON_GRANT);
    }
    if (!b->hooks) {
        if (opa_valid_slot(b, rd->src_slot)) {
            ShUnit *u = &b->units[rd->src_slot];
            if (u->alive && u->deployed && u->id == rd->src_id && u->deploy_seq == rd->deploy_seq) {
                headb2_highland_strike(b, u, k, rd->atk, rd->s3);
            }
        }
        return;
    }
    int32_t sidx = -1;
    for (int32_t i = 0; i < OPA_HL_STRIKE_CAP; i++) {
        if (!g_opa_hl_strikes[i].active) { sidx = i; break; }
    }
    if (sidx < 0) return;
    g_opa_hl_strikes[sidx] = (OpAHighlandStrike){ true, b, ridx, k, step };
    rd->pending_count++;
    double delay = (step > 0 && rd->s3) ? 0.125 : 0.1;
    sh_sched_after(b->hooks, b->time, delay, headb2_highland_sched_cb,
                   (void *)(intptr_t)sidx, rd->src_slot, false);
}

static void headb2_highland_round(ShBattle *b, ShUnit *u, double cx, double cy, int32_t depth) {
    const ShGrid *g = sh_battle_grid_ro(b);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!g || !st) return;

    int32_t tiles[32];
    int32_t tn = 0;
    int32_t r0 = (int32_t)floor(cy - 1.0), r1 = (int32_t)ceil(cy + 1.0);
    int32_t c0 = (int32_t)floor(cx - 1.0), c1 = (int32_t)ceil(cx + 1.0);
    for (int32_t r = r0; r <= r1; r++) {
        for (int32_t c = c0; c <= c1; c++) {
            if (!sh_grid_in_rect(g, r, c)) continue;
            int32_t k = r * SH_COLS + c;
            if (g->tiles[k].height != SH_HEIGHT_HIGH) continue;
            double dx = fmax(fabs(cx - (double)c) - 0.5, 0.0);
            double dy = fmax(fabs(cy - (double)r) - 0.5, 0.0);
            if (dx * dx + dy * dy <= 1.0 + 1e-9 && tn < 32) {
                tiles[tn++] = k;
            }
        }
    }
    if (tn == 0) return;

    int32_t ridx = -1;
    for (int32_t i = 0; i < OPA_HL_ROUND_CAP; i++) {
        if (!g_opa_hl_rounds[i].active) { ridx = i; break; }
    }
    if (ridx < 0) return;
    OpAHighlandRound *rd = &g_opa_hl_rounds[ridx];
    memset(rd, 0, sizeof(*rd));
    rd->active = true;
    rd->battle = b;
    rd->src_slot = u->slot;
    rd->src_id = u->id;
    rd->deploy_seq = u->deploy_seq;
    rd->depth = depth;
    rd->pending_count = 0;
    rd->s3 = (st->i[0] == 3 && rt && sh_kit_skill_active(rt, u->slot));
    rd->atk = sh_unit_stats_fast(b, u)->atk;
    rd->sp = (st->i[0] == 2) ? sh_kit_bb(u, "sp_per_highland", 1.0) : 0.0;
    for (int32_t i = 0; i < tn; i++) headb2_seen_set(rd->seen, tiles[i]);
    for (int32_t i = 0; i < tn; i++) headb2_highland_trigger(b, ridx, tiles[i], 0);
    if (rd->pending_count <= 0) rd->active = false;
}

static void headb2_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)ud;
    opa_apply_range(b, u, OPA_GRID_R2_5, 7);
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return;
    bool later = (st->i[1] >= 1);
    st->i[1]++;
    ShKitBuffSpec sb = {0};
    sb.atk_pct = later ? sh_kit_bb(u, "headb2_s_2[second].atk", 1.20) : sh_kit_bb(u, "atk", 0.60);
    sb.def_pct = later ? sh_kit_bb(u, "headb2_s_2[second].def", 0.80) : sh_kit_bb(u, "def", 0.40);
    sh_kit_add_buff(b, u->slot, u->slot, "skill:headb2:s2", &sb);
    if (sk) sk->time_left = later ? INFINITY : fmax(0.01, opa_dur(u, 16.0));
}

static void headb2_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)ud;
    if (!sk || !isfinite(sk->time_left)) return;
    sk->time_left -= dt;
    if (sk->time_left <= 1e-9) sh_skill_rt_end(sk, b, u, SH_SK_END_DURATION);
}

static void headb2_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sh_kit_remove_buff_tag(b, u->slot, "skill:headb2:s2");
    opa_restore_range(b, u);
}

static void headb2_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) p->no_attack = true;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) { st->f[0] = 0.0; st->i[2] = 0; st->i[4] = 0; }
}

static void headb2_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || !sh_kit_unit_up(u)) return;
    st->f[0] += dt;
    while (st->i[2] < 5 && st->f[0] + 1e-9 >= HEADB2_HAMMER_AT[st->i[2]]) {
        st->i[2]++;
        if (!opa_unit_can_act(b, u)) continue;
        int32_t k = st->i[4] + 1;
        int32_t fr = 0, fc = 0;
        sh_dir_vec((ShDir)u->dir, &fr, &fc);
        double cx = u->x + (double)fc, cy = u->y + (double)fr;
        int32_t tr = u->tile_r + fr, tc = u->tile_c + fc;
        /* Main target: an enemy overlapping the single tile directly ahead (tr, tc) */
        int32_t main_slot = -1;
        const ShGrid *g = sh_battle_grid_ro(b);
        if (g && sh_grid_in_rect(g, tr, tc)) {
            int32_t ahead[64];
            int32_t an = 0;
            for (int32_t ei = 0; ei < b->enemy_count && an < 64; ei++) {
                ShUnit *e = &b->units[b->enemy_slots[ei]];
                if (!sh_kit_can_target_enemy(b, u, e, false, true, false)) continue;
                if (sh_body_on_tile(e, tr, tc)) ahead[an++] = e->slot;
            }
            if (an > 0) {
                opa_sort_default(b, u->slot, ahead, an);
                main_slot = ahead[0];
            }
        }
        int32_t foes[128];
        int32_t fn = opa_enemies_in_body_radius(b, u->slot, cx, cy, 1.5, false, true, foes, 128);
        int32_t total_hit = (main_slot >= 0 ? 1 : 0);
        for (int32_t i = 0; i < fn; i++) if (foes[i] != main_slot) total_hit++;
        double sc = sh_kit_bb(u, "atk_scale", 2.00);
        double spl_mul = sh_kit_talent_bb(u, 0, "damage_scale", 1.24);
        double share = sh_kit_trait_bb(u, "attack@atk_scale_2", 0.50);
        double hx_sc = sh_kit_trait_bb(u, "atk_scale_e", 1.0);
        double hx = (hx_sc != 1.0 && total_hit >= (int32_t)floor(sh_kit_trait_bb(u, "cnt", 999.0))) ? hx_sc : 1.0;
        double atk = sh_unit_stats_fast(b, u)->atk;
        st->flags |= (SH_KIT_ST_FLAG_USER_BASE << 2);
        if (main_slot >= 0 && b->units[main_slot].alive) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 0.0);
            o.flat_amount = atk * sc * hx;
            o.is_skill = true;
            sh_kit_deal_damage(b, u->slot, main_slot, &o);
        }
        for (int32_t i = 0; i < fn; i++) {
            if (foes[i] == main_slot || !b->units[foes[i]].alive) continue;
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 0.0);
            o.flat_amount = atk * sc * hx * share;
            o.mul = spl_mul;
            o.is_skill = true;
            o.is_splash = true;
            sh_kit_deal_damage(b, u->slot, foes[i], &o);
        }
        st->flags &= ~(SH_KIT_ST_FLAG_USER_BASE << 2);
        headb2_highland_round(b, u, cx, cy, k - 1);
        st->i[4]++;
        double step = sh_kit_bb(u, "atk_step", 0.25);
        if (step != 0.0) {
            ShKitBuffSpec sb = {0}; sb.atk_pct = step * (double)st->i[4];
            sh_kit_add_buff(b, u->slot, u->slot, "skill:headb2:step", &sb);
        }
    }
}

static void headb2_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    sh_kit_remove_buff_tag(b, u->slot, "skill:headb2:step");
    opa_restore_profile(b, u);
}

static void headb2_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) { st->i[1] = 0; st->i[3] = u->stat_attacks; }
    OpAUnitAux *aux = opa_aux_get(b, u, true);
    if (aux) { aux->ai[0] = -1; aux->ai[2] = 0; }
}

static void headb2_on_skill_start(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!sh_kit_unit_up(u)) return;
    double a = sh_kit_talent_bb(u, 1, "atk", 0.18);
    double d = sh_kit_talent_bb(u, 1, "def", 0.18);
    if (a <= 0.0 && d <= 0.0) return;
    double sb_val = sh_kit_talent_bb(u, 1, "scale_bonus", 2.0);
    for (int32_t i = 0; i < b->ally_count; i++) {
        ShUnit *o = &b->units[b->ally_slots[i]];
        if (!sh_kit_unit_up(o) || o->kind != SH_KIND_OP) continue;
        double x = opa_is_student_op(o) ? sb_val : 1.0;
        ShKitBuffSpec spec = {0};
        spec.atk_pct = a * x;
        spec.def_pct = d * x;
        spec.value = a * x;
        ShBuff bf;
        sh_kit_buff_spec_to_buff(&spec, "talent:headb2:tide", 0.35, slot, &bf);
        bf.value = a * x;
        sh_unit_apply_strongest(b, o, &bf);
    }
}

static void headb2_on_skill_end(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opa_valid_slot(b, slot)) return;
    uint32_t kh = sh_key_hash("talent:headb2:tide");
    for (int32_t i = 0; i < b->ally_count; i++) {
        ShUnit *o = &b->units[b->ally_slots[i]];
        int32_t bi = sh_unit_find_buff(b, o, kh);
        if (bi >= 0 && bi < o->buff_count) {
            int16_t bid = o->buff_ids[bi];
            if (bid >= 0 && bid < b->buff_pool_cap && b->buff_pool[bid].source_uid == slot) {
                sh_unit_remove_buff_idx(b, o, bi);
            }
        }
    }
    /* Immediately re-sync from any other headb2 still in skill so there is no aura gap */
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!rt) return;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t aslot = b->ally_slots[i];
        if (aslot == slot) continue;
        ShUnit *au = &b->units[aslot];
        if (!sh_kit_unit_up(au) || !sh_kit_skill_active(rt, aslot)) continue;
        const ShOpKitState *ast = sh_kit_state_unit(au);
        if (!ast || strcmp(ast->char_id, "char_1051_headb2") != 0) continue;
        ShHookCtx tmp = {0};
        tmp.unit_slot = aslot;
        headb2_on_skill_start(b, &tmp, (void *)(intptr_t)aslot);
    }
}

static void headb2_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opa_valid_slot(b, slot) || !opa_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st && (st->flags & (SH_KIT_ST_FLAG_USER_BASE << 2))) return; /* S3 hammer / splash / highland */
    ShUnit *t = &b->units[hc->target_slot];
    double hx_sc = sh_kit_trait_bb(u, "atk_scale_e", 1.0);
    int32_t hx_cnt = (int32_t)floor(sh_kit_trait_bb(u, "cnt", 999.0));
    double hx = 1.0;
    if (hx_sc != 1.0) {
        int32_t foes[128];
        int32_t fn = opa_enemies_in_body_radius(b, slot, t->x, t->y, 1.0, false, true, foes, 128);
        bool has_t = false;
        for (int32_t i = 0; i < fn; i++) if (foes[i] == t->slot) { has_t = true; break; }
        int32_t cnt = fn + (has_t ? 0 : 1);
        if (cnt >= hx_cnt) hx = hx_sc;
    }
    OpAUnitAux *aux = opa_aux_get(b, u, true);
    if (aux) {
        aux->af[0] = hx;
        aux->af[1] = t->x;
        aux->af[2] = t->y;
        aux->af[3] = hc->amount; /* base attack amount before HAM-X */
        aux->ai[1] = t->slot;
        aux->ai[2] = 1;
    }
    if (hx > 1.0) hc->amount *= hx;
}

static void headb2_on_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    OpAUnitAux *aux = opa_aux_get(b, u, false);
    if (!st || !aux || aux->ai[2] != 1) return;
    aux->ai[2] = 0;
    double hx = aux->af[0];
    double tx = aux->af[1];
    double ty = aux->af[2];
    double base_amt = aux->af[3];
    int32_t main_slot = aux->ai[1];
    double share = sh_kit_trait_bb(u, "attack@atk_scale_2", 0.50);
    double spl_mul = sh_kit_talent_bb(u, 0, "damage_scale", 1.0);
    int32_t foes[128];
    int32_t fn = opa_enemies_in_body_radius(b, slot, tx, ty, 1.0, false, true, foes, 128);
    st->flags |= (SH_KIT_ST_FLAG_USER_BASE << 2);
    for (int32_t i = 0; i < fn; i++) {
        if (foes[i] == main_slot || !b->units[foes[i]].alive) continue;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 0.0);
        o.flat_amount = base_amt * share * hx;
        o.mul = spl_mul;
        o.is_attack = true;
        o.is_splash = true;
        sh_kit_deal_damage(b, slot, foes[i], &o);
    }
    st->flags &= ~(SH_KIT_ST_FLAG_USER_BASE << 2);
    if (u->alive && u->deployed) {
        headb2_highland_round(b, u, tx, ty, 0);
    }
}

static bool kit_char_1051_headb2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opa_sel_skill(ctx, "skchr_headb2_1", "skchr_headb2_2", "skchr_headb2_3", 3);
    ctx->st->i[0] = sel;
    ctx->st->i[3] = u->stat_attacks;
    ctx->st->i[5] = -1;
    OpAUnitAux *aux = opa_aux_get(b, u, true);
    if (aux) { aux->ai[0] = -1; aux->ai[2] = 0; }
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) {
        /* Handle Earthshaker pre-DEF 0.5x splash + T1 post-DEF damage_scale in headb2_on_attack */
        p->splash_radius = 0.0;
        p->splash_mul = sh_kit_trait_bb(u, "attack@atk_scale_2", 0.50);
        p->can_hit_fly = false;
        p->ground_only = true;
    }

    /* T2 global ops aura during skill */
    ShKitAuraCfg ac = {0};
    ac.key = "talent:headb2:tide";
    ac.target_side = SH_SIDE_ALLY;
    ac.area = SH_AURA_AREA_GLOBAL;
    ac.include_self = true;
    ac.ops_only = true;
    ac.only_while_skill = true;
    ac.interval = 0.25;
    ac.buff_duration = 0.35;
    ac.strongest_only = true;
    ac.mods_fn = headb2_t2_mods;
    sh_kit_register_aura(ctx->rt, u->slot, &ac);

    opa_hook(ctx, SH_HOOK_DEPLOY, headb2_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_SKILL_START, headb2_on_skill_start, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_SKILL_END, headb2_on_skill_end, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_HIT, headb2_on_hit, (void *)(intptr_t)u->slot, 5, false);
    opa_hook(ctx, SH_HOOK_ATTACK, headb2_on_attack, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.70);
        sb.aspd = sh_kit_bb(u, "attack_speed", 35.0);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opa_sp_cost(u, 25.0), opa_init_sp(u, 10.0), opa_dur(u, 30.0), &sb, NULL, NULL, NULL, NULL);
        if (sk) sk->manual = true;
    } else if (sel == 2) {
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
            opa_sp_cost(u, 20.0), opa_init_sp(u, 0.0), 0.0, NULL,
            headb2_s2_start, headb2_s2_end, headb2_s2_tick, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk_base", 0.60);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_CUSTOM_RANGE, SH_SP_TIME,
            opa_sp_cost(u, 40.0), opa_init_sp(u, 25.0), 277.0 / 30.0, &sb,
            headb2_s3_start, headb2_s3_end, headb2_s3_tick, NULL);
        if (sk) {
            sk->manual = true;
            sk->no_range_extend = true;
            opa_set_trigger_grid(sk, OPA_GRID_HEADB2_S3, 5);
        }
    }
    return true;
}

/* =========================================================================
 * 26. char_188_helage — Hellagur (op-helage.js)
 *     Soloblade Guard: no external heal, heals 70 HP on each hit dealt,
 *     T1 Berserk ASPD up to 100/130 as HP drops, T2 unblocked HP regen 70/90
 *     (SBL-Y stg3 also while blocked & HP < 30%), SBL-X shelter below 50% HP,
 *     SBL-Y once/deploy fatal revive to 30% HP, S1 2-hit attack, S2 ATK+dodge
 *     +2-hit, S3 ATK + rangeExtend +1 + 3 targets.
 * ========================================================================= */

static void helage_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *no_ammo, void *ud) {
    (void)sk; (void)no_ammo; (void)ud;
    int32_t tgts[2];
    if (opa_pick_default_targets(b, u->slot, NULL, 0, 1, false, true, tgts) <= 0) return;
    double sc = sh_kit_bb(u, "atk_scale", 1.45);
    for (int32_t h = 0; h < 2 && b->units[tgts[0]].alive; h++) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
        o.is_attack = true; o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, tgts[0], &o);
    }
}

static void helage_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) p->multi_hit = 2;
}

static void helage_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    opa_restore_profile(b, u);
}

static void helage_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) p->max_targets = (int32_t)fmax(1.0, floor(sh_kit_bb(u, "attack@max_target", 3.0)));
}

static void helage_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    opa_restore_profile(b, u);
}

static void helage_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    /* Complete SBL-Y fatal revive after battle.c clamps prevented fatal HP to 1.0 */
    if (hc->target_slot == slot && st && st->f[3] > 0.0 && sh_kit_unit_up(u)) {
        u->hp = st->f[3];
        st->f[3] = 0.0;
        return;
    }
    if (hc->source_slot != slot || hc->dmg_type == SH_DMG_ELEMENTAL || !opa_valid_slot(b, hc->target_slot)) return;
    if (b->units[hc->target_slot].side != SH_SIDE_ENEMY) return;
    if (!sh_kit_unit_up(u)) return;
    double hv = sh_kit_trait_bb(u, "value", 70.0);
    if (hv > 0.0) sh_kit_heal(b, slot, slot, hv, false, 0.0, true);
}

static void helage_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || !sh_kit_unit_up(u)) return;

    if (st->f[3] > 0.0) {
        u->hp = st->f[3];
        st->f[3] = 0.0;
    }

    double hr = opa_hp_ratio(b, u);
    /* T1 Berserk ASPD */
    double max_as = sh_kit_talent_bb(u, 0, "min_attack_speed", 100.0);
    double min_hp = sh_kit_talent_bb(u, 0, "min_hp_ratio", 0.30);
    if (max_as > 0.0 && min_hp < 1.0) {
        double v = max_as * fmax(0.0, fmin(1.0, (1.0 - hr) / (1.0 - min_hp)));
        ShKitBuffSpec bs = {0}; bs.aspd = v;
        sh_kit_hold_buff(b, slot, slot, "talent:helage:berserk", v >= 0.05, &bs);
    }
    /* T2 unblocked HP regen (and SBL-Y stage 3 low-HP regen) */
    double regen = sh_kit_talent_bb(u, 1, "hp_recovery_per_sec", 70.0);
    if (regen > 0.0) {
        ShKitBuffSpec rg = {0}; rg.hp_regen = regen;
        sh_kit_hold_buff(b, slot, slot, "talent:helage:regen", u->blocking_count == 0, &rg);
    }
    double lhp = sh_kit_talent_bb(u, 2, "hp_ratio", 0.0);
    double lrg = sh_kit_talent_bb(u, 2, "hp_recovery_per_sec", 0.0);
    if (lhp > 0.0 && lrg > 0.0) {
        ShKitBuffSpec lb = {0}; lb.hp_regen = lrg;
        sh_kit_hold_buff(b, slot, slot, "talent:helage:regenLow", u->blocking_count > 0 && hr < lhp, &lb);
    }
    /* SBL-X shelter below 50% HP */
    double dr = sh_kit_talent_bb(u, 0, "damage_resistance", 0.0);
    double dr_hp = sh_kit_talent_bb(u, 0, "hp_ratio", 0.50);
    if (dr > 0.0 && hr < dr_hp) opa_hold_protect(b, slot, slot, dr, SH_KIT_PROTECT_TICK_HOLD);
}

static void helage_on_fatal(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || hc->prevented) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    double rise = sh_kit_trait_bb(u, "hp_ratio", 0.0);
    if (rise > 0.0 && st && st->i[2] != u->deploy_seq) {
        st->i[2] = u->deploy_seq;
        hc->prevented = true;
        double target_hp = fmax(1.0, sh_unit_stats_fast(b, u)->max_hp * rise);
        u->hp = target_hp;
        st->f[3] = target_hp;
    }
}

static void helage_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->target_slot != slot || !opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!sh_kit_unit_up(u)) return;
    double dr = sh_kit_talent_bb(u, 0, "damage_resistance", 0.0);
    double dr_hp = sh_kit_talent_bb(u, 0, "hp_ratio", 0.50);
    if (dr > 0.0 && opa_hp_ratio(b, u) < dr_hp) opa_hold_protect(b, slot, slot, dr, SH_KIT_PROTECT_TICK_HOLD);
}

static bool kit_char_188_helage(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opa_sel_skill(ctx, "skchr_helage_1", "skchr_helage_2", "skchr_helage_3", 2);
    ctx->st->i[0] = sel;
    ctx->st->i[2] = -1;
    ctx->st->i[3] = u->stat_attacks;

    ShKitBuffSpec nh = {0}; nh.flags = SH_FLAG_NO_HEAL; nh.persist = true;
    sh_kit_add_buff(b, u->slot, u->slot, "trait:musha:noHeal", &nh);

    opa_hook(ctx, SH_HOOK_TICK, helage_on_tick, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_HIT, helage_on_hit, (void *)(intptr_t)u->slot, 10, false);
    opa_hook(ctx, SH_HOOK_DAMAGED, helage_on_damaged, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_FATAL, helage_on_fatal, (void *)(intptr_t)u->slot, -50, false);

    if (sel == 1) {
        opa_setup_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            opa_sp_cost(u, 3.0), opa_init_sp(u, 0.0), opa_max_charges(u, 1), true,
            NULL, NULL, helage_s1_atk, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 0.50);
        sb.dodge_phys = sh_kit_bb(u, "prob", 0.75);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opa_sp_cost(u, 22.0), opa_init_sp(u, 10.0), opa_dur(u, 13.0), &sb,
            helage_s2_start, helage_s2_end, NULL, NULL);
        if (sk) sk->manual = true;
    } else {
        ShKitBuffSpec sb = {0};
        sb.atk_pct = sh_kit_bb(u, "atk", 1.00);
        sb.range_extend = sh_kit_bb(u, "ability_range_forward_extend", 1.0);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            opa_sp_cost(u, 32.0), opa_init_sp(u, 15.0), opa_dur(u, 15.0), &sb,
            helage_s3_start, helage_s3_end, NULL, NULL);
        if (sk) sk->manual = true;
        opa_set_trigger_grid(sk, OPA_GRID_HELAGE_S3, 3);
    }
    return true;
}

/* =========================================================================
 * 27. char_4027_heyak — Ho'olheyak (op-heyak.js)
 *     Core Caster: CCR-X RES ignore 10, CCR-Y SP on elite hit,
 *     T1 airborne ATK scale 1.23/1.38/1.48 + silence 3/5s,
 *     T2 HP > 80%/50% weightless + CCR-Y stg3 HP < 50% artsFragile 20%,
 *     S1 charges(2) 2-target (levitates if only 1 target),
 *     S2 9 random shots w/ levitate chance, S3 3-10 range 3 whirlwinds flying
 *     5 tiles ramping min..max scale + levitate (survive her death).
 * ========================================================================= */

static void heyak_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *no_ammo, void *ud) {
    (void)sk; (void)no_ammo; (void)ud;
    int32_t tgts[2];
    int32_t tn = sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 2, true, false, tgts);
    double sc = sh_kit_bb(u, "atk_scale", 1.80);
    double lev = sh_kit_bb(u, "levitate", 3.5);
    for (int32_t i = 0; i < tn; i++) {
        if (tn == 1 && lev > 0.0) sh_kit_apply_status(b, tgts[i], u->slot, SH_STATUS_LEVITATE, lev, 0.0);
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
        o.is_attack = true; o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, tgts[i], &o);
    }
}

static void heyak_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) p->no_attack = true;
}

static void heyak_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)dt; (void)ud;
    if (!opa_unit_can_act(b, u) || u->atk_cd > 1e-9) return;
    int32_t foes[32];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, 32);
    if (fn <= 0) return;
    u->atk_cd = sh_unit_stats_fast(b, u)->interval;
    double sc = sh_kit_bb(u, "attack@atk_scale", 0.45);
    double prob = sh_kit_bb(u, "attack@prob", 0.25);
    double lev = sh_kit_bb(u, "attack@levitate", 2.0);
    for (int32_t s = 0; s < 9; s++) {
        int32_t pick = sh_kit_pick_random_target(b, foes, fn);
        if (pick < 0 || !b->units[pick].alive) continue;
        if (prob > 0.0 && lev > 0.0 && sh_rng_next(&b->rng) < prob) {
            sh_kit_apply_status(b, pick, u->slot, SH_STATUS_LEVITATE, lev, 0.0);
        }
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
        o.is_attack = true; o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, pick, &o);
    }
}

static void heyak_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    opa_restore_profile(b, u);
}

static void heyak_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    opa_save_profile(b, u);
    ShAttackProfile *p = opa_profile_mut(b, u);
    if (p) p->no_attack = true;
    opa_apply_range(b, u, OPA_GRID_R3_10, 15);
}

static void heyak_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)dt; (void)ud;
    if (!opa_unit_can_act(b, u) || u->atk_cd > 1e-9) return;
    int32_t foes[32];
    if (sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, 32) <= 0) return;
    u->atk_cd = sh_unit_stats_fast(b, u)->interval;
    u->stat_attacks++;
    int32_t fr = 0, fc = 0;
    sh_dir_vec((ShDir)u->dir, &fr, &fc);
    static const int32_t lanes[3] = { 0, 1, -1 };
    double lo = sh_kit_bb(u, "attack@min_atk_scale", 1.20);
    double hi = sh_kit_bb(u, "attack@max_atk_scale", 2.40);
    double lev = sh_kit_bb(u, "attack@levitate", 3.0);
    double pen = sh_kit_trait_bb(u, "magic_resist_penetrate_fixed", 0.0);
    double atk = sh_unit_stats_fast(b, u)->atk;
    for (int32_t l = 0; l < 3; l++) {
        int32_t lr = 0, lc = 0;
        sh_rotate_offset(lanes[l], 0, (ShDir)u->dir, &lr, &lc);
        int32_t idx = -1;
        for (int32_t j = 0; j < OPA_WIND_CAP; j++) if (!g_opa_winds[j].active) { idx = j; break; }
        if (idx < 0) idx = (u->slot * 3 + l) % OPA_WIND_CAP;
        g_opa_winds[idx] = (OpAWind){
            true, b, u->slot, u->id, u->deploy_seq,
            (double)(u->tile_c + lc), (double)(u->tile_r + lr),
            (double)fc, (double)fr, 5.0, 0.0,
            sh_rng_next(&b->rng) * 0.3,
            lo, hi, lev, pen, atk
        };
    }
}

static void heyak_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    opa_restore_profile(b, u);
    opa_restore_range(b, u);
}

static void heyak_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    double dt = hc ? hc->dt : SH_TICK;

    /* T2 weightless > hp_ratio & CCR-Y stage 3 artsFragile < 50% */
    bool up = sh_kit_unit_up(u);
    double hi_r = sh_kit_talent_bb(u, 1, "hp_ratio", 0.80);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    double frag = opa_hidden_bb(rt, u, "damage_scale", 1.0) - 1.0;
    double lo_r = opa_hidden_bb(rt, u, "hp_ratio", 0.50);
    for (int32_t i = 0; i < b->enemy_count; i++) {
        ShUnit *e = &b->units[b->enemy_slots[i]];
        bool in_r = up && e->alive && sh_kit_can_target_enemy(b, u, e, true, false, false) && opa_enemy_in_unit_range(b, u, e);
        double er = opa_hp_ratio(b, e);
        ShKitBuffSpec wb = {0}; wb.mass_flat = -1.0;
        sh_kit_hold_buff(b, e->slot, slot, "heyak:weightless", in_r && er > hi_r + 1e-9, &wb);
        if (in_r && frag > 0.0 && er < lo_r - 1e-9) {
            sh_kit_apply_status(b, e->slot, slot, SH_STATUS_ARTS_FRAGILE, 0.3, frag);
        }
    }

    /* Advance S3 whirlwinds (survive her death) */
    for (int32_t i = 0; i < OPA_WIND_CAP; i++) {
        OpAWind *w = &g_opa_winds[i];
        if (!w->active || w->battle != b || w->src_slot != slot) continue;
        if (w->delay > 0.0) {
            w->delay -= dt;
            if (w->delay > 0.0) continue;
            if (!sh_kit_unit_up(u) || u->deploy_seq != w->deploy_seq) { w->active = false; continue; }
        }
        double step = fmin(1.0 * dt, w->left);
        w->x += w->dx * step;
        w->y += w->dy * step;
        w->left -= step;
        w->age += dt;
        int32_t best = -1;
        double bd = 1e9;
        for (int32_t ei = 0; ei < b->enemy_count; ei++) {
            ShUnit *e = &b->units[b->enemy_slots[ei]];
            if (!sh_kit_can_target_enemy(b, u, e, true, false, false)) continue;
            if (fabs(e->x - w->x) <= 0.5 + 1e-9 && fabs(e->y - w->y) <= 0.5 + 1e-9) {
                double d = sh_body_dist(e, w->x, w->y);
                if (d < bd) { bd = d; best = e->slot; }
            }
        }
        if (best >= 0) {
            w->active = false;
            bool away = !(sh_kit_unit_up(u) && u->deploy_seq == w->deploy_seq);
            if (w->lev_dur > 0.0) sh_kit_apply_status(b, best, slot, SH_STATUS_LEVITATE, w->lev_dur, 0.0);
            double sc = w->lo_scale + (w->hi_scale - w->lo_scale) * fmin(1.0, w->age / 1.77);
            double atk = away ? w->cached_atk : sh_unit_stats_fast(b, u)->atk;
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 0.0);
            o.flat_amount = atk * sc;
            o.is_attack = !away;
            o.is_skill = true;
            if (away) o.res_ignore_flat = -w->pen_val;
            sh_kit_deal_damage(b, slot, best, &o);
        } else if (w->left <= 1e-9) {
            w->active = false;
        }
    }
}

static void heyak_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opa_valid_slot(b, hc->target_slot)) return;
    ShUnit *u = &b->units[slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY || !sh_unit_is_flying_fast(b, e)) return;
    double sc = sh_kit_talent_bb(u, 0, "atk_scale", 1.23);
    double sil = sh_kit_talent_bb(u, 0, "silence", 3.0);
    if (sc != 1.0) hc->amount *= sc;
    if (sil > 0.0 && e->alive) sh_kit_apply_status(b, e->slot, slot, SH_STATUS_SILENCE, sil, 0.0);
}

static bool kit_char_4027_heyak(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opa_sel_skill(ctx, "skchr_heyak_1", "skchr_heyak_2", "skchr_heyak_3", 3);
    ctx->st->i[0] = sel;

    double pen = sh_kit_trait_bb(u, "magic_resist_penetrate_fixed", opa_is_mod(ctx, "equip_1") ? 10.0 : 0.0);
    if (pen > 0.0) {
        ShKitBuffSpec ps = {0}; ps.res_ignore_flat = pen; ps.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "trait:heyak:resIgnore", &ps);
    }

    opa_hook(ctx, SH_HOOK_TICK, heyak_on_tick, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_HIT, heyak_on_hit, (void *)(intptr_t)u->slot, 0, false);

    if (sel == 1) {
        int32_t ch = opa_is_synthetic_arena(ctx->rt, u->slot) ? opa_max_charges(u, 2) : (ctx->golden ? 2 : 1);
        opa_setup_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opa_sp_cost(u, 7.0), opa_init_sp(u, 0.0), ch, true,
            NULL, NULL, heyak_s1_atk, NULL);
    } else if (sel == 2) {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opa_sp_cost(u, 25.0), opa_init_sp(u, 10.0), opa_dur(u, 16.0), NULL,
            heyak_s2_start, heyak_s2_end, heyak_s2_tick, NULL);
    } else {
        ShKitBuffSpec sb = {0};
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", 1.4), opa_base_bat(b, u, 1.6), false);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            opa_sp_cost(u, 55.0), opa_init_sp(u, 35.0), opa_dur(u, 45.0), &sb,
            heyak_s3_start, heyak_s3_end, heyak_s3_tick, NULL);
        opa_set_trigger_grid(sk, OPA_GRID_R3_10, 15);
    }
    return true;
}

/* =========================================================================
 * 28. char_4088_hodrer — Hoederer (op-hodrer.js)
 *     Crusher Guard: block 2, CRU-X +20% healingTakenMul, CRU-Y 1.1x dmg vs
 *     blocked enemies, T1 1.1/1.3x (1.4/1.6x vs stunned/bound) + CRU-Y stg3
 *     first-block stun, T2 self + tile behind shelter 21%/31% (+ CRU-X stg3
 *     +10% physDealt), S1 attack-SP scale + self-heal, S2 passive ATK + toggle
 *     batMod/block/stun, S3 HP+ATK+rangeExtend + self-heal/stun + HP drain +
 *     1s true burn DoT on enemies interacting with him.
 * ========================================================================= */

static void hodrer_mark_burn(ShBattle *b, ShUnit *u, ShUnit *e) {
    if (!b || !u || !e || !e->alive || e->side != SH_SIDE_ENEMY) return;
    if (sh_unit_stats_fast(b, e)->flags & SH_FLAG_INVULNERABLE) return;
    for (int32_t i = 0; i < OPA_HOD_MARK_CAP; i++) {
        if (g_opa_hmarks[i].active && g_opa_hmarks[i].battle == b &&
            g_opa_hmarks[i].src_slot == u->slot && g_opa_hmarks[i].enemy_slot == e->slot &&
            g_opa_hmarks[i].enemy_id == e->id) return;
    }
    int32_t idx = -1;
    for (int32_t i = 0; i < OPA_HOD_MARK_CAP; i++) if (!g_opa_hmarks[i].active) { idx = i; break; }
    if (idx < 0) idx = (u->slot * 5 + e->slot) % OPA_HOD_MARK_CAP;
    g_opa_hmarks[idx] = (OpAHodMark){
        true, b, u->slot, u->id, e->slot, e->id, sh_kit_bb(u, "attack@damage", 200.0), 0.0
    };
}

static void hodrer_s1_atk(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *no_ammo, void *ud) {
    (void)sk; (void)no_ammo; (void)ud;
    double hr = sh_kit_bb(u, "hp_ratio", 0.20);
    if (hr > 0.0) sh_kit_heal(b, u->slot, u->slot, sh_unit_stats_fast(b, u)->max_hp * hr, false, 0.0, false);
    int32_t bcnt = (int32_t)floor(sh_unit_stats_fast(b, u)->block_cnt);
    if (bcnt < 1) bcnt = 1;
    if (bcnt > 8) bcnt = 8;
    int32_t tgts[8];
    int32_t tn = opa_pick_default_targets(b, u->slot, NULL, 0, bcnt, false, true, tgts);
    double sc = sh_kit_bb(u, "atk_scale", 2.10);
    for (int32_t i = 0; i < tn; i++) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
        o.is_attack = true; o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, tgts[i], &o);
    }
}

static void hodrer_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)b; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) st->f[0] = 0.0;
}

static void hodrer_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || !sh_kit_unit_up(u)) return;
    /* Self HP loss every 1s */
    st->f[0] += dt;
    if (st->f[0] >= 1.0 - 1e-9) {
        st->f[0] -= 1.0;
        double val = sh_kit_bb(u, "attack@value", 100.0);
        if (val > 0.0) sh_deal_hp_lose(b, u->slot, u->slot, val);
    }
    /* Burn marks tick every 1s */
    for (int32_t i = 0; i < OPA_HOD_MARK_CAP; i++) {
        OpAHodMark *hm = &g_opa_hmarks[i];
        if (!hm->active || hm->battle != b || hm->src_slot != u->slot) continue;
        if (!opa_valid_slot(b, hm->enemy_slot) || !b->units[hm->enemy_slot].alive ||
            b->units[hm->enemy_slot].id != hm->enemy_id) {
            hm->active = false;
            continue;
        }
        hm->acc += dt;
        if (hm->acc >= 1.0 - 1e-9) {
            hm->acc -= 1.0;
            if (hm->dmg > 0.0) {
                ShKitDmgOpts o;
                sh_kit_dmg_opts_default(&o, SH_DMG_TRUE, 0.0);
                o.flat_amount = hm->dmg;
                o.is_skill = true; o.is_dot = true; o.bypass_dodge = true;
                sh_kit_deal_damage(b, u->slot, hm->enemy_slot, &o);
            }
        }
    }
}

static void hodrer_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)ud;
    for (int32_t i = 0; i < OPA_HOD_MARK_CAP; i++) {
        if (g_opa_hmarks[i].active && g_opa_hmarks[i].battle == b && g_opa_hmarks[i].src_slot == u->slot) {
            g_opa_hmarks[i].active = false;
        }
    }
}

static void hodrer_on_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->source_slot != slot || !opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!st || !rt || !sh_kit_unit_up(u)) return;
    if (st->i[0] == 3 && sh_kit_skill_active(rt, slot)) {
        double hr = sh_kit_bb(u, "attack@hp_ratio", 0.05);
        if (hr > 0.0) sh_kit_heal(b, slot, slot, sh_unit_stats_fast(b, u)->max_hp * hr, false, 0.0, false);
    }
}

static void hodrer_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || !sh_kit_unit_up(u)) return;
    double dt = hc ? hc->dt : SH_TICK;

    /* T2 Shelter (+ CRU-X stg3 physDealt) on self + behind tile */
    st->f[1] += dt;
    if (st->f[1] >= 0.25 - 1e-9) {
        st->f[1] = 0.0;
        double dr = sh_kit_talent_bb(u, 1, "damage_resistance", 0.21);
        double ds = sh_kit_talent_bb(u, 1, "damage_scale", 1.0);
        int32_t allies[8];
        int32_t an = sh_kit_allies_in_range(b, slot, OPA_GRID_BEHIND, 2, false, false, allies, 8);
        for (int32_t i = 0; i < an; i++) {
            if (dr > 0.0) opa_hold_protect(b, allies[i], slot, dr, 0.35);
            if (ds != 1.0) {
                ShKitBuffSpec pb = {0}; pb.phys_dealt_mul = ds; pb.value = ds;
                ShBuff bf;
                sh_kit_buff_spec_to_buff(&pb, "talent:hodrer:dmgUp", 0.35, slot, &bf);
                bf.value = ds;
                sh_unit_apply_strongest(b, &b->units[allies[i]], &bf);
            }
        }
    }
}

static void hodrer_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || !opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    bool active = (rt && sh_kit_skill_active(rt, slot));

    if (hc->source_slot == slot && opa_valid_slot(b, hc->target_slot) && b->units[hc->target_slot].side == SH_SIDE_ENEMY) {
        ShUnit *e = &b->units[hc->target_slot];
        if (hc->dmg_type == SH_DMG_PHYS) {
            if (active && st && st->i[0] == 2) {
                sh_kit_apply_status(b, e->slot, slot, SH_STATUS_STUN, sh_kit_bb(u, "attack@stun", 1.0), 0.0);
            } else if (active && st && st->i[0] == 3) {
                double pr = sh_kit_bb(u, "attack@buff_prob", 0.25);
                if (pr > 0.0 && sh_rng_next(&b->rng) < pr) {
                    sh_kit_apply_status(b, e->slot, slot, SH_STATUS_STUN, sh_kit_bb(u, "attack@stun", 3.0), 0.0);
                }
                hodrer_mark_burn(b, u, e);
            }
            /* CRU-Y stage 3 first-block stun */
            double fstun = opa_hidden_bb(sh_kit_runtime_for_battle(b), u, "stun", 0.0);
            if (fstun > 0.0 && e->blocked_by == slot) {
                OpAUnitAux *aux = opa_aux_get(b, u, true);
                bool seen = false;
                if (aux) {
                    for (int32_t i = 0; i < aux->id_count; i++) if (aux->ids[i] == e->id) { seen = true; break; }
                    if (!seen && aux->id_count < 32) aux->ids[aux->id_count++] = e->id;
                }
                if (!seen) sh_kit_apply_status(b, e->slot, slot, SH_STATUS_STUN, fstun, 0.0);
            }
            /* T1 scale (physical attacks only — never S3 true-damage burn ticks) */
            bool held = opa_has_status(b, e, SH_STATUS_STUN) || opa_has_status(b, e, SH_STATUS_BIND);
            hc->amount *= held ? sh_kit_talent_bb(u, 0, "atk_scale", 1.40) : sh_kit_talent_bb(u, 0, "atk_scale_2", 1.10);
            /* CRU-Y blocked dmg mul */
            double vs = sh_kit_trait_bb(u, "damage_scale", 1.0);
            if (vs != 1.0 && e->blocked_by == slot) hc->mul *= vs;
        }
    } else if (hc->target_slot == slot && active && st && st->i[0] == 3 &&
               opa_valid_slot(b, hc->source_slot) && b->units[hc->source_slot].side == SH_SIDE_ENEMY) {
        hodrer_mark_burn(b, u, &b->units[hc->source_slot]);
    }
}

static void hodrer_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    int32_t slot = (int32_t)(intptr_t)ud;
    if (!b || !hc || hc->unit_slot != slot || !opa_valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) st->f[1] = 0.25;
    OpAUnitAux *aux = opa_aux_get(b, u, false);
    if (aux) aux->id_count = 0;
}

static bool kit_char_4088_hodrer(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    int32_t sel = opa_sel_skill(ctx, "skchr_hodrer_1", "skchr_hodrer_2", "skchr_hodrer_3", 3);
    ctx->st->i[0] = sel;
    ctx->st->i[3] = u->stat_attacks;
    ctx->st->i[5] = -1;
    ctx->st->f[1] = 0.25;

    double hmul = sh_kit_trait_bb(u, "heal_scale", opa_is_mod(ctx, "equip_1") ? 1.20 : 1.0);
    if (hmul != 1.0) {
        ShKitBuffSpec hb = {0}; hb.healing_taken_mul = hmul; hb.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "trait:hodrer:heal", &hb);
    }

    opa_hook(ctx, SH_HOOK_DEPLOY, hodrer_on_deploy, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_TICK, hodrer_on_tick, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_ATTACK, hodrer_on_attack, (void *)(intptr_t)u->slot, 0, false);
    opa_hook(ctx, SH_HOOK_HIT, hodrer_on_hit, (void *)(intptr_t)u->slot, 10, false);

    if (sel == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
            opa_sp_cost(u, 3.0), opa_init_sp(u, 0.0), true, NULL, hodrer_s1_atk, NULL);
    } else if (sel == 2) {
        ShKitBuffSpec ps = {0}; ps.atk_pct = sh_kit_bb(u, "atk", 0.16); ps.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "skill:hodrer:s2passive", &ps);
        ShKitBuffSpec sb = {0};
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", 0.5), opa_base_bat(b, u, 2.5), false);
        double badd = sh_kit_bb(u, "block_cnt", 1.0);
        sb.block_cnt = badd;
        sb.max_targets = badd; /* Crusher hits all blocked enemies (block_cnt + badd) */
        ShSkillRuntime *sk = sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            opa_sp_cost(u, 5.0), opa_init_sp(u, 0.0), 0.0, &sb, NULL, NULL, NULL, NULL);
        if (sk) sk->manual = true;
    } else {
        ShKitBuffSpec sb = {0};
        sb.hp_pct = sh_kit_bb(u, "max_hp", 0.50);
        sb.atk_pct = sh_kit_bb(u, "atk", 1.20);
        sb.range_extend = sh_kit_bb(u, "ability_range_forward_extend", 1.0);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            opa_sp_cost(u, 45.0), opa_init_sp(u, 30.0), opa_dur(u, 70.0), &sb,
            hodrer_s3_start, hodrer_s3_end, hodrer_s3_tick, NULL);
        if (sk) sk->manual = true;
    }
    return true;
}

/* =========================================================================
 * Section 29: Batch 1 Registration (28 6-Star DIY Operator Kits)
 * ========================================================================= */

static void opa_reset_battle(const ShBattle *b, const ShKitRuntime *rt) {
    (void)rt;
    if (!b) return;
    for (int32_t i = 0; i < OPA_AUX_CAP; i++)       if (g_opa_aux[i].in_use && g_opa_aux[i].battle == b) g_opa_aux[i].in_use = false;
    for (int32_t i = 0; i < OPA_MISS_SRC_CAP; i++)  if (g_opa_miss[i].active && g_opa_miss[i].battle == b) g_opa_miss[i].active = false;
    for (int32_t i = 0; i < OPA_INFL_CAP; i++)      if (g_opa_infl[i].active && g_opa_infl[i].battle == b) g_opa_infl[i].active = false;
    for (int32_t i = 0; i < OPA_DREAD_CAP; i++)     if (g_opa_dread[i].active && g_opa_dread[i].battle == b) g_opa_dread[i].active = false;
    for (int32_t i = 0; i < OPA_SPARE_CAP; i++)     if (g_opa_spare[i].active && g_opa_spare[i].battle == b) g_opa_spare[i].active = false;
    for (int32_t i = 0; i < OPA_WATER_CAP; i++)     if (g_opa_water[i].active && g_opa_water[i].battle == b) g_opa_water[i].active = false;
    for (int32_t i = 0; i < OPA_SLIME_SRC_CAP; i++) if (g_opa_slime[i].active && g_opa_slime[i].battle == b) g_opa_slime[i].active = false;
    for (int32_t i = 0; i < OPA_MEANS_CAP; i++)     if (g_opa_means[i].active && g_opa_means[i].battle == b) g_opa_means[i].active = false;
    for (int32_t i = 0; i < OPA_DOM_CAP; i++)       if (g_opa_doms[i].active && g_opa_doms[i].battle == b) g_opa_doms[i].active = false;
    for (int32_t i = 0; i < OPA_BUBBLE_CAP; i++)    if (g_opa_bubbles[i].active && g_opa_bubbles[i].battle == b) g_opa_bubbles[i].active = false;
    for (int32_t i = 0; i < OPA_FLOAT_CAP; i++)     if (g_opa_floats[i].active && g_opa_floats[i].battle == b) g_opa_floats[i].active = false;
    for (int32_t i = 0; i < OPA_WIND_CAP; i++)      if (g_opa_winds[i].active && g_opa_winds[i].battle == b) g_opa_winds[i].active = false;
    for (int32_t i = 0; i < OPA_SHELL_CAP; i++)     if (g_opa_shells[i].active && g_opa_shells[i].battle == b) g_opa_shells[i].active = false;
    for (int32_t i = 0; i < OPA_BOMB_CAP; i++)      if (g_opa_wbombs[i].active && g_opa_wbombs[i].battle == b) g_opa_wbombs[i].active = false;
    for (int32_t i = 0; i < OPA_HOD_MARK_CAP; i++)  if (g_opa_hmarks[i].active && g_opa_hmarks[i].battle == b) g_opa_hmarks[i].active = false;
    for (int32_t i = 0; i < 64; i++)                if (g_opa_carriages[i].active && g_opa_carriages[i].battle == b) g_opa_carriages[i].active = false;
    for (int32_t i = 0; i < OPA_DOROTH_TRAP_CAP; i++) if (g_opa_dtraps[i].active && g_opa_dtraps[i].battle == b) g_opa_dtraps[i].active = false;
    for (int32_t i = 0; i < OPA_HL_ROUND_CAP; i++)  if (g_opa_hl_rounds[i].active && g_opa_hl_rounds[i].battle == b) g_opa_hl_rounds[i].active = false;
    for (int32_t i = 0; i < OPA_HL_STRIKE_CAP; i++) if (g_opa_hl_strikes[i].active && g_opa_hl_strikes[i].battle == b) g_opa_hl_strikes[i].active = false;
    for (int32_t i = 0; i < OPA_DMINON_BURST_CAP; i++) if (g_opa_dm_bursts[i].active && g_opa_dm_bursts[i].battle == b) g_opa_dm_bursts[i].active = false;
}

SH_API void sh_opkits_register_op_a(ShOpKitRegistry *reg) {
    sh_kit_register_reset_cb(opa_reset_battle);
    if (!reg) return;
    static const ShOpKitEntry k_entries[28] = {
        { "char_1015_aglna2", NULL, 0, kit_char_1015_aglna2, "skchr_aglna2_3" },
        { "char_180_amgoat",  NULL, 0, kit_char_180_amgoat,  "skchr_amgoat_3" },
        { "char_4229_aphris", NULL, 0, kit_char_4229_aphris, "skchr_aphris_3" },
        { "char_4132_ascln",  NULL, 0, kit_char_4132_ascln,  "skchr_ascln_2"  },
        { "char_456_ash",     NULL, 0, kit_char_456_ash,     "skchr_ash_2"    },
        { "char_4055_bgsnow", NULL, 0, kit_char_4055_bgsnow, "skchr_bgsnow_3" },
        { "char_2013_cerber", NULL, 0, kit_char_2013_cerber, "skchr_cerber_2" },
        { "char_179_cgbird",  NULL, 0, kit_char_179_cgbird,  "skchr_cgbird_3" },
        { "char_010_chen",    NULL, 0, kit_char_010_chen,    "skchr_chen_2"   },
        { "char_1013_chen2",  NULL, 0, kit_char_1013_chen2,  "skchr_chen2_3"  },
        { "char_1050_chen3",  NULL, 0, kit_char_1050_chen3,  "skchr_chen3_3"  },
        { "char_2024_chyue",  NULL, 0, kit_char_2024_chyue,  "skchr_chyue_3"  },
        { "char_4231_clemnt", NULL, 0, kit_char_4231_clemnt, "skchr_clemnt_3" },
        { "char_4228_closur", NULL, 0, kit_char_4228_closur, "skchr_closur_3" },
        { "char_113_cqbw",    NULL, 0, kit_char_113_cqbw,    "skchr_cqbw_3"   },
        { "char_1502_crosly", NULL, 0, kit_char_1502_crosly, "skchr_crosly_3" },
        { "char_4037_demetr", NULL, 0, kit_char_4037_demetr, "skchr_demetr_3" },
        { "char_4246_dminon", NULL, 0, kit_char_4246_dminon, "skchr_dminon_3" },
        { "char_4048_doroth", NULL, 0, kit_char_4048_doroth, "skchr_doroth_3" },
        { "char_4046_ebnhlz", NULL, 0, kit_char_4046_ebnhlz, "skchr_ebnhlz_3" },
        { "char_4123_ela",    NULL, 0, kit_char_4123_ela,    "skchr_ela_3"    },
        { "char_377_gdglow",  NULL, 0, kit_char_377_gdglow,  "skchr_gdglow_3" },
        { "char_225_haak",    NULL, 0, kit_char_225_haak,    "skchr_haak_3"   },
        { "char_4202_haruka", NULL, 0, kit_char_4202_haruka, "skchr_haruka_3" },
        { "char_1051_headb2", NULL, 0, kit_char_1051_headb2, "skchr_headb2_3" },
        { "char_188_helage",  NULL, 0, kit_char_188_helage,  "skchr_helage_2" },
        { "char_4027_heyak",  NULL, 0, kit_char_4027_heyak,  "skchr_heyak_3"  },
        { "char_4088_hodrer", NULL, 0, kit_char_4088_hodrer, "skchr_hodrer_3" }
    };
    sh_opkit_register_batch(reg, k_entries, 28);
}
