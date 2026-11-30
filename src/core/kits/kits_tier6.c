/* src/core/kits/kits_tier6.c — Pure-C23 1:1 Port of All 20 Tier 6 Flagship Operator Kits
 *
 * Zero-per-tick-malloc, deterministic IEEE-754 implementation porting all 20
 * chess_char_6_01..20 flagship 6-star operator kits (S1/S2/S3, talents,
 * modules, summons, elemental bursts, chains, virtual drones, inspire auras).
 */

#include "stronghold/sh_kits_shared.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void sh_battle_kill_unit(ShBattle *b, int32_t unit_slot, int32_t killer_slot);
extern bool sh_csys_unit_has_bond(const ShBattle *b, int32_t slot, int32_t bond_id);
#define T6_BOND_LATERANO 4 /* SH_FBOND_LATERANO */

/* =========================================================================
 * Constants & Standard Offset Grids
 * ========================================================================= */

#define T6_UNIT_POOL_CAP       64
#define T6_BATTLE_POOL_CAP     8
#define T6_MAX_LEMUEN_LOCKS    36
#define T6_MAX_TRACKED_FOES    64
#define T6_MAX_DRONES          8
#define T6_MAX_MISTS           32
#define T6_MAX_SOULS           32

#define LEMUEN_SHELL_INTERVAL  0.3
#define LEMUEN_SHELL_WINDOW    10.0
#define LEMUEN_SHELL_FLIGHT    0.3
#define ROSMON_S2_SPLASH       1.5
#define ANGEL2_AIRSTRIKE_RAD   1.0
#define ANGEL2_BOMB_RAD        1.3
#define ANGEL2_BOMB_GAP        0.1

#define WHITW2_SPREAD_V0       0.1
#define WHITW2_SPREAD_ACC      1.9
#define WHITW2_SPREAD_MAX      2.0
#define WHITW2_CHASE_V0        2.0
#define WHITW2_CHASE_ACC       1.0
#define WHITW2_CHASE_MAX       4.0
#define WHITW2_REAPPEAR_SIDE   1.5
#define WHITW2_ORBIT_R         0.9
#define WHITW2_ORBIT_V         1.0

/* Passenger S3 13-tile diamond (range x-1) */
static const int32_t T6_STORM_GRID[26] = {
     2,  0,
     1, -1,  1,  0,  1,  1,
     0, -2,  0, -1,  0,  0,  0,  1,  0,  2,
    -1, -1, -1,  0, -1,  1,
    -2,  0
};
static const int32_t T6_GRID_N4[8] = {
    -1, 0,  1, 0,  0, -1,  0, 1
};
static const int32_t T6_GRID_X_3[50] = {
     3,  0,
     2, -1,  2,  0,  2,  1,
     1, -2,  1, -1,  1,  0,  1,  1,  1,  2,
     0, -3,  0, -2,  0, -1,  0,  0,  0,  1,  0,  2,  0,  3,
    -1, -2, -1, -1, -1,  0, -1,  1, -1,  2,
    -2, -1, -2,  0, -2,  1,
    -3,  0
};
static const int32_t T6_GRID_Y_8[46] = {
     2, -1,  2,  0,  2,  1,  2,  2,
     1, -1,  1,  0,  1,  1,  1,  2,  1,  3,
     0, -1,  0,  0,  0,  1,  0,  2,  0,  3,
    -1, -1, -1,  0, -1,  1, -1,  2, -1,  3,
    -2, -1, -2,  0, -2,  1, -2,  2
};
static const int32_t T6_GRID_2_5[14] = {
     1,  1,  1,  2,
     0,  0,  0,  1,  0,  2,
    -1,  1, -1,  2
};
static const int32_t T6_GRID_3_18[28] = {
     2,  0,  2,  1,
     1,  0,  1,  1,  1,  2,
     0,  0,  0,  1,  0,  2,  0,  3,
    -1,  0, -1,  1, -1,  2,
    -2,  0, -2,  1
};
static const int32_t T6_GRID_1_4[12] = {
     1,  0,  1,  1,
     0,  0,  0,  1,
    -1,  0, -1,  1
};
static const int32_t T6_GRID_X_2[42] = {
     2, -1,  2,  0,  2,  1,
     1, -2,  1, -1,  1,  0,  1,  1,  1,  2,
     0, -2,  0, -1,  0,  0,  0,  1,  0,  2,
    -1, -2, -1, -1, -1,  0, -1,  1, -1,  2,
    -2, -1, -2,  0, -2,  1
};
static const int32_t T6_GRID_2_2[6] = {
     0,  0,  0,  1,  0,  2
};
static const int32_t T6_GRID_3_3[24] = {
     1,  0,  1,  1,  1,  2,  1,  3,
     0,  0,  0,  1,  0,  2,  0,  3,
    -1,  0, -1,  1, -1,  2, -1,  3
};
static const int32_t T6_GRID_4_1[10] = {
     0,  0,  0,  1,  0,  2,  0,  3,  0,  4
};
static const int32_t T6_GRID_3_1[20] = {
     1,  0,  1,  1,  1,  2,
     0,  0,  0,  1,  0,  2,  0,  3,
    -1,  0, -1,  1, -1,  2
};
static const int32_t T6_GRID_Y_4[38] = {
     2, -1,  2,  0,  2,  1,
     1, -1,  1,  0,  1,  1,  1,  2,
     0, -1,  0,  0,  0,  1,  0,  2,  0,  3,
    -1, -1, -1,  0, -1,  1, -1,  2,
    -2, -1, -2,  0, -2,  1
};
static const int32_t T6_GRID_2_1[18] = {
     2,  0,
     1,  0,  1,  1,
     0,  0,  0,  1,  0,  2,
    -1,  0, -1,  1,
    -2,  0
};

/* =========================================================================
 * Zero-Malloc Thread-Local State Pools
 * ========================================================================= */

typedef struct T6LemuenLock {
    int32_t slot;
    int32_t id;
    double x;
    double y;
    bool gone;
} T6LemuenLock;

typedef struct T6LemuenBlast {
    bool active;
    double at;
    double x;
    double y;
    double atk;
} T6LemuenBlast;

typedef struct T6Drone {
    bool active;
    double x;
    double y;
    double hx;
    double hy;
    double v;
    double age;
    int32_t phase; /* 0 = spread, 1 = seek, 2 = chase, 3 = lock */
    int32_t tgt_slot;
    int32_t tgt_id;
    double cd;
    int32_t ramp_id;
    double ramp;
    bool has_orbit;
    double ocx;
    double ocy;
} T6Drone;

typedef struct T6UnitData {
    bool in_use;
    ShKitRuntime *rt;
    ShBattle *b;
    int32_t slot;
    int32_t unit_id;
    int32_t deploy_seq;
    int32_t skill_choice; /* 1, 2, or 3 */
    bool is_default_skill;

    /* Saved attack profile fields for skill restoration */
    bool profile_saved;
    uint8_t saved_dmg_type;
    uint8_t saved_priority;
    bool saved_no_attack;
    int32_t saved_max_targets;
    int32_t saved_multi_hit;
    double saved_splash_r;
    double saved_dmg_mul;

    /* Native attack/kill/taken delta tracking */
    int32_t last_attacks;
    int32_t last_kills;
    double last_taken;

    /* Cached blackboard numeric parameters */
    double p[24];
    int32_t ip[8];

    union {
        struct {
            T6LemuenLock locks[T6_MAX_LEMUEN_LOCKS];
            int32_t lock_cnt;
            double lock_acc;
            int32_t aim_slot;
            int32_t aim_id;
            double aim_t;
            int32_t wanted_ids[T6_MAX_TRACKED_FOES];
            double wanted_t[T6_MAX_TRACKED_FOES];
            bool wanted_marked[T6_MAX_TRACKED_FOES];
            int32_t wanted_cnt;
            double wanted_acc;
            bool extradition_done;
            double extradition_at;
            int32_t shells_left;
            int32_t shell_idx;
            double shell_acc;
            double shell_atk;
            int32_t shell_seq;
            T6LemuenBlast blasts[16];
        } lemuen;

        struct {
            uint8_t snow[SH_TILES];
            int16_t last_tile[T6_MAX_TRACKED_FOES];
            int32_t last_id[T6_MAX_TRACKED_FOES];
            int32_t track_cnt;
            double snow_acc;
            double dot_acc;
            bool s2_on;
            int32_t s2_spread_left;
            double s2_dot;
            double s2_cold;
            bool bless_used;
            double heart_acc;
        } sbell2;

        struct {
            bool wall_on;
            bool wall_axis_y;
            double wall_v;
            uint32_t touched_proj[32];
            int32_t touched_cnt;
            double prot_acc;
            double dot_acc;
            double regen_acc;
        } yu;

        struct {
            double pulse_acc;
            int32_t pulse_n;
            double pred_acc;
            double transfer_share;
            int32_t seaborn_slot;
            int32_t seaborn_id;
            int32_t seaborn_r;
            int32_t seaborn_c;
            double seaborn_expires_at;
            double seaborn_respawn_at;
            bool seaborn_pending;
            bool seaborn_spawned_init;
        } skadi2;

        struct {
            bool storm_on;
            int32_t storm_cx;
            int32_t storm_cy;
            double storm_acc;
            int32_t storm_left;
            double storm_iv;
            double storm_scale;
            int32_t storm_seq;
            double lone_acc;
            int32_t chain_max_targets;
            double chain_falloff;
            double chain_sluggish;
        } pasngr;

        struct {
            int32_t kills;
            int32_t rage_stacks;
            int32_t tremor_stacks;
            double r0;
            bool mod_boost;
            double lotus_acc;
        } pepe;

        struct {
            int32_t vlions[12];
            int32_t vlion_cnt;
            int32_t seen_ids[T6_MAX_TRACKED_FOES];
            int32_t seen_cnt;
            double aura_acc;
        } siege2;

        struct {
            int32_t carriers[4];
            int32_t carrier_ids[4];
            double carrier_acc[4];
            int32_t carrier_cnt;
            double s3_acc;
            double corner_acc;
            bool in_reflect;
            bool in_scorch;
            double burst_x[8];
            double burst_y[8];
            int32_t burst_cnt;
        } reed2;

        struct {
            int32_t partner_slot;
            int32_t partner_id;
            double pick_acc;
            double s3_acc;
            double aura_acc;
            double dot_acc;
            double frag_acc;
            double boost;
            double amp;
            bool field_wide;
        } cello;

        struct {
            int32_t key_stacks;
            int32_t soul_slot[T6_MAX_SOULS];
            int32_t soul_id[T6_MAX_SOULS];
            double soul_scale[T6_MAX_SOULS];
            double soul_left[T6_MAX_SOULS];
            double soul_acc[T6_MAX_SOULS];
            int32_t soul_cnt;
        } nymph;

        struct {
            int32_t wtr_slot;
            int32_t wtr_id;
            int32_t wtr_home_r;
            int32_t wtr_home_c;
            bool wtr_copied;
            bool wtr_ranged;
            int32_t wtr_copied_id;
            double wtr_stolen_atk;
            double wtr_stolen_def;
            int32_t wtr_atks;
            int32_t wtr_last_atks;
            bool first_sp_done;
            bool respawn_pending;
            double respawn_at;
            double pulse_acc;
            double eco_acc;
            double taunt_acc;
            int32_t clone_slots[8];
            int32_t clone_ids[8];
            int32_t clone_cnt;
            bool rhine_cost_done;
            bool in_erosion;
        } mlyss;

        struct {
            double saved_r;
            int32_t shock_times;
            int32_t gears[4];
            int32_t gear_cnt;
            bool stable_done;
        } rosmon;

        struct {
            int32_t victim_slot;
            int32_t victim_id;
            int32_t coord_slot;
            int32_t coord_id;
            bool want_coord;
            int32_t s1_left;
            double cov_acc;
            double calm_acc;
            int32_t tracked_ammo[SH_MAX_ALLIES];
            struct {
                bool active;
                double at;
                int32_t tgt_slot;
                int32_t tgt_id;
                double x;
                double y;
                double amt;
            } bombs[16];
            struct {
                bool active;
                int32_t unit_slot;
                int32_t unit_id;
                double total;
                double dur;
                double left;
                double acc;
            } shields[4];
        } angel2;

        struct {
            bool abn_flag;
            double emerg_ready_at;
            struct {
                bool active;
                int32_t slot;
                int32_t id;
                double left;
                double acc;
                double iv;
                double amt;
            } rains[16];
        } lumen;

        struct {
            int32_t snow_stacks;
            double crowd_acc;
            int32_t first_seen_ids[T6_MAX_TRACKED_FOES];
            int32_t first_seen_cnt;
            struct {
                bool active;
                double at;
                int32_t tgt_slot;
                int32_t tgt_id;
                double x;
                double y;
                double scale;
            } s1_pops[8];
            struct {
                bool active;
                double at;
                int32_t tgt_slot;
                int32_t tgt_id;
            } gap_pend[16];
            bool in_gap;
            bool in_rider;
        } qiubai;

        struct {
            int32_t locks[4];
            int32_t lock_ids[4];
            int32_t lock_cnt;
            bool linking;
            int32_t model_stacks;
            int32_t stay_ids[T6_MAX_TRACKED_FOES];
            double stay_t[T6_MAX_TRACKED_FOES];
            int32_t stay_cnt;
            double aura_acc;
        } halo2;

        struct {
            int32_t sun_slot;
            int32_t sun_id;
            bool stood;
            bool s2_combo;
            int32_t dawn_times;
            bool deploy_burst_done;
        } nearl2;

        struct {
            int32_t wolf_stage;
            double wolf_acc;
            double base_funnel_max;
            int32_t base_hits;
            int32_t lazy_slot;
            int32_t lazy_id;
            int32_t hunt_slots[T6_MAX_DRONES];
            int32_t hunt_ids[T6_MAX_DRONES];
            int32_t hunt_cnt;
            T6Drone drones[T6_MAX_DRONES];
            int32_t drone_cnt;
            double drone_dot_acc;
        } whitw2;

        struct {
            bool dgb_active;
            bool dgb_finale;
            int32_t slash_done;
            int32_t slash_total;
            double slash_acc;
            double pull_acc;
            int32_t seen_ids[T6_MAX_TRACKED_FOES];
            int32_t seen_cnt;
        } blkkgt;

        struct {
            struct {
                bool active;
                int32_t slot;
                int32_t id;
                int32_t stacks;
                double left;
                double acc;
                double cached_atk;
            } mists[T6_MAX_MISTS];
            double veil_pool;
            double veil_until;
            uint64_t veil_bits[(SH_TILES + 63) / 64];
            double s1_acc;
            double ash_acc;
            double linger_acc;
            double cur_ep_cut;
            bool in_hot;
        } agoat2;
    } u;
    bool range_saved;
    int8_t saved_rel_rc[SH_MAX_RANGE_CELLS * 2];
    int16_t saved_rel_cnt;
} T6UnitData;

typedef struct T6BattleData {
    bool in_use;
    ShKitRuntime *rt;
    ShBattle *b;
    int32_t last_tick;
    /* Last deployed operator per player (Nearl2 Kazimierz check) */
    int32_t last_op_slot[SH_MAX_PLAYERS];
    int32_t last_op_id[SH_MAX_PLAYERS];
    /* Global Siracusa honor config per player (Whitw2 Talent 2) */
    double sira_sp[SH_MAX_PLAYERS];
    double sira_aspd[SH_MAX_PLAYERS];
    int32_t sira_honored_seq[SH_MAX_ALLIES];
} T6BattleData;

static _Thread_local T6UnitData g_t6_units[T6_UNIT_POOL_CAP];
static _Thread_local T6BattleData g_t6_battles[T6_BATTLE_POOL_CAP];

/* =========================================================================
 * Common Helpers
 * ========================================================================= */

static inline bool t6_valid_slot(const ShBattle *b, int32_t slot) {
    return b != NULL && slot >= 0 && slot < b->unit_count;
}

static inline double t6_clamp(double v, double lo, double hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static T6UnitData *t6_alloc_unit(ShOpKitCtx *ctx) {
    if (!ctx || !ctx->rt || !ctx->b || !ctx->u) return NULL;
    int32_t free_idx = -1;
    int32_t stale_idx = -1;
    for (int32_t i = 0; i < T6_UNIT_POOL_CAP; i++) {
        T6UnitData *d = &g_t6_units[i];
        if (d->in_use && d->rt == ctx->rt && d->slot == ctx->u->slot) {
            memset(d, 0, sizeof(*d));
            d->in_use = true;
            d->rt = ctx->rt;
            d->b = ctx->b;
            d->slot = ctx->u->slot;
            d->unit_id = ctx->u->id;
            d->deploy_seq = ctx->u->deploy_seq;
            return d;
        }
        if (!d->in_use && free_idx < 0) free_idx = i;
        if (d->in_use && stale_idx < 0) {
            if (!d->rt || sh_kit_runtime_for_battle(d->b) != d->rt) {
                stale_idx = i;
            }
        }
    }
    int32_t pick = free_idx >= 0 ? free_idx : (stale_idx >= 0 ? stale_idx : 0);
    T6UnitData *d = &g_t6_units[pick];
    memset(d, 0, sizeof(*d));
    d->in_use = true;
    d->rt = ctx->rt;
    d->b = ctx->b;
    d->slot = ctx->u->slot;
    d->unit_id = ctx->u->id;
    d->deploy_seq = ctx->u->deploy_seq;
    return d;
}

static T6BattleData *t6_get_battle_data(ShKitRuntime *rt, ShBattle *b) {
    if (!rt || !b) return NULL;
    int32_t free_idx = -1;
    int32_t stale_idx = -1;
    for (int32_t i = 0; i < T6_BATTLE_POOL_CAP; i++) {
        T6BattleData *bd = &g_t6_battles[i];
        if (bd->in_use && bd->rt == rt && bd->b == b) {
            if (b->tick_count < bd->last_tick || (b->tick_count == 0 && bd->last_tick > 0)) {
                memset(bd, 0, sizeof(*bd));
                bd->in_use = true;
                bd->rt = rt;
                bd->b = b;
                bd->last_tick = b->tick_count;
                for (int32_t p = 0; p < SH_MAX_PLAYERS; p++) {
                    bd->last_op_slot[p] = -1;
                    bd->last_op_id[p] = -1;
                }
                return bd;
            }
            bd->last_tick = b->tick_count;
            return bd;
        }
        if (!bd->in_use && free_idx < 0) free_idx = i;
        if (bd->in_use && stale_idx < 0) {
            if (!bd->rt || sh_kit_runtime_for_battle(bd->b) != bd->rt) {
                stale_idx = i;
            }
        }
    }
    int32_t pick = free_idx >= 0 ? free_idx : (stale_idx >= 0 ? stale_idx : 0);
    T6BattleData *bd = &g_t6_battles[pick];
    memset(bd, 0, sizeof(*bd));
    bd->in_use = true;
    bd->rt = rt;
    bd->b = b;
    bd->last_tick = b->tick_count;
    for (int32_t p = 0; p < SH_MAX_PLAYERS; p++) {
        bd->last_op_slot[p] = -1;
        bd->last_op_id[p] = -1;
    }
    return bd;
}

static inline ShUnit *t6_unit_of(const T6UnitData *ud, ShBattle *b) {
    if (!ud || !ud->in_use || !b || ud->b != b) return NULL;
    if (ud->slot < 0 || ud->slot >= b->unit_count) return NULL;
    ShUnit *u = &b->units[ud->slot];
    if (u->id != ud->unit_id) return NULL;
    return u;
}

static void t6_hook_on(ShKitRuntime *rt, int32_t unit_slot, ShHookEvent ev,
                       ShHookFn fn, void *user_ctx, int32_t priority) {
    if (!rt || !rt->bus) return;
    uint32_t h = sh_hooks_on(rt->bus, ev, fn, user_ctx, priority, unit_slot, false);
    ShAllyKitData *ad = sh_kit_ally_data(rt, unit_slot);
    if (ad && h != 0u && ad->hook_count < SH_OPKIT_MAX_HOOKS) {
        ad->hook_handles[ad->hook_count++] = h;
    }
}

static int32_t t6_skill_choice(const ShOpKitCtx *ctx,
                               const char *s1_id, const char *s2_id, const char *s3_id,
                               int32_t default_choice) {
    if (!ctx) return default_choice;
    if (ctx->skill_id && ctx->skill_id[0]) {
        if (s1_id && strcmp(ctx->skill_id, s1_id) == 0) return 1;
        if (s2_id && strcmp(ctx->skill_id, s2_id) == 0) return 2;
        if (s3_id && strcmp(ctx->skill_id, s3_id) == 0) return 3;
    }
    if (ctx->skill_idx == 0) return 1;
    if (ctx->skill_idx == 1) return 2;
    if (ctx->skill_idx == 2) return 3;
    return default_choice;
}

static bool t6_has_status(const ShBattle *b, const ShUnit *u, ShStatusId st) {
    if (!b || !u || !b->buff_pool) return false;
    for (int32_t i = 0; i < u->buff_count; i++) {
        int32_t id = u->buff_ids[i];
        if (id >= 0 && id < b->buff_pool_count && b->buff_pool[id].status == (uint8_t)st) {
            return true;
        }
    }
    return false;
}

static double t6_status_time_left(const ShBattle *b, const ShUnit *u, ShStatusId st) {
    if (!b || !u || !b->buff_pool) return 0.0;
    double best = 0.0;
    for (int32_t i = 0; i < u->buff_count; i++) {
        int32_t id = u->buff_ids[i];
        if (id >= 0 && id < b->buff_pool_count && b->buff_pool[id].status == (uint8_t)st) {
            if (b->buff_pool[id].time_left > best) best = b->buff_pool[id].time_left;
        }
    }
    return best;
}

static bool t6_unit_in_bits(const ShUnit *u, const uint64_t *bits) {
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
    int32_t r = sh_js_round_i32(u->y);
    int32_t c = sh_js_round_i32(u->x);
    if (!sh_grid_in_bounds(r, c)) return false;
    int32_t k = r * SH_COLS + c;
    return (bits[k >> 6] & (UINT64_C(1) << (k & 63))) != 0u;
}

static bool t6_enemy_in_unit_range(const ShBattle *b, const ShUnit *u, const ShUnit *e) {
    if (!b || !u || !e || u->ally_idx < 0 || !b->ally_ranges) return false;
    return t6_unit_in_bits(e, b->ally_ranges[u->ally_idx].range_key_bits);
}

static bool t6_ally_in_unit_range(const ShBattle *b, const ShUnit *u, const ShUnit *a) {
    if (!b || !u || !a || u->ally_idx < 0 || !b->ally_ranges) return false;
    return t6_unit_in_bits(a, b->ally_ranges[u->ally_idx].range_key_bits);
}

static bool t6_can_act(const ShBattle *b, ShUnit *u) {
    if (!sh_kit_unit_up(u)) return false;
    const ShUnitStats *s = sh_unit_stats_fast(b, u);
    return (s->flags & (SH_FLAG_STUN | SH_FLAG_FREEZE | SH_FLAG_SLEEP | SH_FLAG_LEVITATE)) == 0u;
}

static double t6_unit_bat(const ShBattle *b, const ShUnit *u) {
    const ShUnitBase *ub = sh_unit_base_ro(b, u);
    return (ub && ub->bat > 0.0) ? ub->bat : 1.0;
}

static double t6_bat_of(double v, double base_bat, bool is_mul) {
    if (v == 0.0 || !isfinite(v)) return 0.0;
    if (v > 0.0 || is_mul) return v < -0.9 ? -0.9 : v;
    double bat = base_bat > 0.0 ? base_bat : 1.0;
    double r = v / bat;
    return r < -0.9 ? -0.9 : r;
}

static inline double t6_dur(const ShBlackboard *bb, double def_dur) {
    double v = sh_kit_bb_lookup(bb, "duration", def_dur);
    return v > 0.0 ? v : def_dur;
}

static void t6_set_trig_range(ShSkillRuntime *sk, const int32_t *rc, int32_t cnt) {
    if (!sk || !rc || cnt <= 0) return;
    if (cnt > SH_MAX_RANGE_CELLS) cnt = SH_MAX_RANGE_CELLS;
    sk->has_range_override = true;
    sk->range_override_count = (int16_t)cnt;
    for (int32_t i = 0; i < cnt * 2; i++) sk->range_override_rc[i] = (int8_t)rc[i];
}

static void t6_save_range(T6UnitData *ud, const ShBattle *b, const ShUnit *u) {
    if (!ud || !b || !u || u->ally_idx < 0 || !b->ally_ranges || ud->range_saved) return;
    const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    ud->saved_rel_cnt = ar->rel_range_count;
    memcpy(ud->saved_rel_rc, ar->rel_range_rc, sizeof(ud->saved_rel_rc));
    ud->range_saved = true;
}

static void t6_set_range(ShBattle *b, ShUnit *u, const int32_t *rc, int32_t cnt) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges || !rc || cnt <= 0) return;
    ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    if (cnt > SH_MAX_RANGE_CELLS) cnt = SH_MAX_RANGE_CELLS;
    ar->rel_range_count = (int16_t)cnt;
    for (int32_t i = 0; i < cnt * 2; i++) ar->rel_range_rc[i] = (int8_t)rc[i];
    sh_unit_refresh_range(b, u);
}

static void t6_restore_range(T6UnitData *ud, ShBattle *b, ShUnit *u) {
    if (!ud || !ud->range_saved || !b || !u || u->ally_idx < 0 || !b->ally_ranges) return;
    ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    ar->rel_range_count = ud->saved_rel_cnt;
    memcpy(ar->rel_range_rc, ud->saved_rel_rc, sizeof(ar->rel_range_rc));
    ud->range_saved = false;
    sh_unit_refresh_range(b, u);
}

static void t6_save_profile(T6UnitData *ud, const ShBattle *b, const ShUnit *u) {
    if (!ud || !b || !u || u->ally_idx < 0 || !b->ally_ranges) return;
    const ShAttackProfile *p = &b->ally_ranges[u->ally_idx].profile;
    ud->profile_saved = true;
    ud->saved_dmg_type = p->dmg_type;
    ud->saved_priority = p->priority;
    ud->saved_no_attack = p->no_attack;
    ud->saved_max_targets = p->max_targets;
    ud->saved_multi_hit = p->multi_hit;
    ud->saved_splash_r = p->splash_radius;
    ud->saved_dmg_mul = p->dmg_mul;
}

static void t6_restore_profile(T6UnitData *ud, ShBattle *b, ShUnit *u) {
    if (!ud || !ud->profile_saved || !b || !u || u->ally_idx < 0 || !b->ally_ranges) return;
    ShAttackProfile *p = &b->ally_ranges[u->ally_idx].profile;
    p->dmg_type = ud->saved_dmg_type;
    p->priority = ud->saved_priority;
    p->no_attack = ud->saved_no_attack;
    p->max_targets = ud->saved_max_targets;
    p->multi_hit = ud->saved_multi_hit;
    p->splash_radius = ud->saved_splash_r;
    p->dmg_mul = ud->saved_dmg_mul;
}

static void t6_emit_ammo_used(ShBattle *b, ShHookBus *bus, int32_t unit_slot, int32_t left) {
    if (!b || !bus || !sh_hooks_has(bus, SH_HOOK_AMMO_USED)) return;
    ShHookCtx ac;
    sh_hook_ctx_init(&ac);
    ac.unit_slot = unit_slot;
    ac.source_slot = unit_slot;
    ac.n = (double)left;
    sh_hooks_emit(bus, b, SH_HOOK_AMMO_USED, &ac);
}

static bool t6_is_laterano(const ShBattle *b, const ShKitRuntime *rt, int32_t slot) {
    if (b && sh_csys_unit_has_bond(b, slot, T6_BOND_LATERANO)) return true;
    if (!rt || slot < 0 || slot >= SH_MAX_UNITS) return false;
    const char *cid = rt->states[slot].char_id;
    if (!cid[0]) return false;
    static const char *const k_lat[] = {
        "char_103_angel", "char_1041_angel2", "char_279_excu", "char_1032_excu2",
        "char_213_mostma", "char_4036_forcer", "char_4193_lemuen", "char_498_inside",
        "char_4194_rmixer", "char_4032_provs", "char_300_phenxi", "char_4165_ctrail",
        "char_245_cello",
        NULL
    };
    for (int32_t i = 0; k_lat[i]; i++) {
        if (strcmp(cid, k_lat[i]) == 0) return true;
    }
    return false;
}

static bool t6_is_abyssal(const ShKitRuntime *rt, int32_t slot) {
    if (!rt || slot < 0 || slot >= SH_MAX_UNITS) return false;
    const char *cid = rt->states[slot].char_id;
    if (!cid[0]) return false;
    static const char *const k_aby[] = {
        "char_263_skadi", "char_143_ghost", "char_1023_ghost2", "char_474_glady",
        "char_4145_ulpia", "char_218_cuttle", NULL
    };
    for (int32_t i = 0; k_aby[i]; i++) {
        if (strcmp(cid, k_aby[i]) == 0) return true;
    }
    return false;
}

static bool t6_is_rhine(const ShKitRuntime *rt, int32_t slot) {
    if (!rt || slot < 0 || slot >= SH_MAX_UNITS) return false;
    const char *cid = rt->states[slot].char_id;
    if (!cid[0]) return false;
    static const char *const k_rh[] = {
        "char_108_silent", "char_128_plosis", "char_202_demkni", "char_249_mlyss",
        "char_1047_halo2", "char_135_halo", "char_1031_slent2", "char_134_ifrit",
        "char_4048_doroth", "char_241_panda", "char_348_ceylon", NULL
    };
    for (int32_t i = 0; k_rh[i]; i++) {
        if (strcmp(cid, k_rh[i]) == 0) return true;
    }
    return false;
}

static bool t6_is_kazimierz(const ShKitRuntime *rt, int32_t slot) {
    if (!rt || slot < 0 || slot >= SH_MAX_UNITS) return false;
    const char *cid = rt->states[slot].char_id;
    if (!cid[0]) return false;
    static const char *const k_kaz[] = {
        "char_1014_nearl2", "char_148_nearl", "char_423_blemsh", "char_4064_mlynar",
        "char_420_flamtl", "char_430_fartth", "char_496_wildmn", "char_431_ashlok",
        "char_204_platnm", "char_275_breeze", "char_421_crow", "char_4025_aprot2",
        NULL
    };
    for (int32_t i = 0; k_kaz[i]; i++) {
        if (strcmp(cid, k_kaz[i]) == 0) return true;
    }
    return false;
}

static bool t6_is_siracusa(const ShKitRuntime *rt, int32_t slot) {
    if (!rt || slot < 0 || slot >= SH_MAX_UNITS) return false;
    const char *cid = rt->states[slot].char_id;
    if (!cid[0]) return false;
    static const char *const k_sir[] = {
        "char_102_texas", "char_1028_texas2", "char_140_whitew", "char_1038_whitw2",
        "char_427_vigil", "char_4026_vulpis", "char_254_vodfox", "char_4065_judge",
        "char_4117_ray", "char_346_aosta", "char_159_peacok", NULL
    };
    for (int32_t i = 0; k_sir[i]; i++) {
        if (strcmp(cid, k_sir[i]) == 0) return true;
    }
    return false;
}

static bool t6_is_reserved_tile(const ShBattle *b, int32_t r, int32_t c) {
    if (!b || !sh_grid_in_bounds(r, c)) return true;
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

static int32_t t6_free_tiles_in_grid(const ShBattle *b, const ShUnit *u,
                                     const int32_t *rel_rc, int32_t rel_cnt,
                                     bool ranged, bool ground_passable,
                                     int32_t out_r[], int32_t out_c[], int32_t max_out) {
    if (!b || !u || !rel_rc || rel_cnt <= 0 || max_out <= 0) return 0;
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g) return 0;
    int32_t keys[SH_MAX_RANGE_CELLS];
    int32_t kn = sh_absolute_range_keys(rel_rc, rel_cnt, u->tile_r, u->tile_c, (ShDir)u->dir, 0,
                                        keys, SH_MAX_RANGE_CELLS);
    int32_t own = u->tile_r * SH_COLS + u->tile_c;
    int32_t out = 0;
    for (int32_t i = 0; i < kn && out < max_out; i++) {
        int32_t k = keys[i];
        if (k == own || k < 0 || k >= SH_TILES) continue;
        int32_t r = k / SH_COLS, c = k % SH_COLS;
        if (!sh_grid_in_rect(g, r, c) || t6_is_reserved_tile(b, r, c)) continue;
        if (!sh_grid_can_stand(g, r, c, ranged)) continue;
        if (ground_passable && !sh_grid_ground_passable(g, r, c, true)) continue;
        out_r[out] = r;
        out_c[out] = c;
        out++;
    }
    return out;
}

static bool t6_best_tile_near_enemy(const ShBattle *b, const int32_t *rs, const int32_t *cs,
                                    int32_t cnt, int32_t *out_r, int32_t *out_c) {
    if (!b || cnt <= 0 || !rs || !cs || !out_r || !out_c) return false;
    int32_t best_i = 0;
    double best_d = INFINITY;
    bool has_enemy = false;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        const ShUnit *e = &b->units[b->enemy_slots[i]];
        if (e->alive && !e->hidden) { has_enemy = true; break; }
    }
    if (!has_enemy) {
        *out_r = rs[0];
        *out_c = cs[0];
        return true;
    }
    for (int32_t t = 0; t < cnt; t++) {
        double dmin = INFINITY;
        for (int32_t i = 0; i < b->enemy_count; i++) {
            const ShUnit *e = &b->units[b->enemy_slots[i]];
            if (!e->alive || e->hidden) continue;
            double d = sh_hypot_fast(e->x - (double)cs[t], e->y - (double)rs[t]);
            if (d < dmin) dmin = d;
        }
        if (dmin < best_d - 1e-9) {
            best_d = dmin;
            best_i = t;
        }
    }
    *out_r = rs[best_i];
    *out_c = cs[best_i];
    return true;
}

static void t6_unblock_enemy(ShBattle *b, ShUnit *e) {
    if (!b || !e || e->blocked_by < 0 || e->blocked_by >= b->unit_count) return;
    ShUnit *bl = &b->units[e->blocked_by];
    if (bl->ally_idx >= 0 && b->ally_ranges) {
        int16_t *blk = b->ally_ranges[bl->ally_idx].blocking;
        for (int32_t i = 0; i < bl->blocking_count; i++) {
            if (blk[i] == e->slot) {
                for (int32_t j = i; j < bl->blocking_count - 1; j++) blk[j] = blk[j + 1];
                bl->blocking_count--;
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

static bool t6_teleport_enemy(ShBattle *b, const ShUnit *u, ShUnit *e) {
    if (!b || !u || !e || !e->alive || sh_unit_is_flying_fast(b, e)) return false;
    if (sh_unit_stats_fast(b, e)->flags & SH_FLAG_SELF_BOUND) return false;
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g || !sh_grid_ground_passable(g, u->tile_r, u->tile_c, false)) return false;
    int32_t er = sh_js_round_i32(e->y), ec = sh_js_round_i32(e->x);
    if (er != u->tile_r || ec != u->tile_c) {
        int32_t path_rc[64];
        ShGrid *gm = sh_battle_grid_mut(b);
        if (!gm || sh_grid_find_path(gm, er, ec, u->tile_r, u->tile_c, false, path_rc, 32) < 0) {
            return false;
        }
    }
    t6_unblock_enemy(b, e);
    e->x = (double)u->tile_c;
    e->y = (double)u->tile_r;
    e->rem_dist_valid = false;
    b->enemy_index_dirty = true;
    if (e->route_idx >= 0 && b->routes) {
        b->routes[e->route_idx].plan_valid = false;
        e->fast_walk_ready = false;
    }
    return true;
}

static bool t6_is_still_enemy(const ShBattle *b, ShUnit *e) {
    if (!b || !e) return false;
    const ShUnitStats *es = sh_unit_stats_fast(b, e);
    if (e->blocked_by >= 0 || !e->moving || !(es->move_speed > 0.0)) return true;
    return (es->flags & (SH_FLAG_STUN | SH_FLAG_FREEZE | SH_FLAG_BIND | SH_FLAG_SLEEP | SH_FLAG_NO_MOVE)) != 0u;
}

/* =========================================================================
 * 01. Lemuen (chess_char_6_01_a / char_4193_lemuen)
 *     S1: Ammo multi-target (2); S2: Ammo aimed wanted snipe;
 *     S3: Ammo lock-on + post-skill 0.3s bombardment shells;
 *     T1: Wanted (8s in Laterano range -> damage amp + global target);
 *     T2: Extradition (20s -> ATK+ & +ammo for self/Laterano);
 *     Module: +SP on non-lethal hit while skill off.
 * ========================================================================= */

static void lemuen_blast(ShBattle *b, int32_t src_slot, double atk, double x, double y,
                         double d1, double d2, double s1, double s2) {
    if (!b || !t6_valid_slot(b, src_slot)) return;
    double col_r = d2 + SH_ENEMY_COLLIDER_RADIUS;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t eslot = b->enemy_slots[i];
        ShUnit *e = &b->units[eslot];
        if (!e->alive || e->hidden) continue;
        if (sh_unit_stats_fast(b, e)->flags & SH_FLAG_UNTARGETABLE) continue;
        double d = sh_body_dist(e, x, y);
        if (d > col_r + 1e-9) continue;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 0.0);
        o.flat_amount = atk * (d <= d1 + 1e-9 ? s1 : s2);
        o.is_skill = true;
        o.is_splash = true;
        sh_kit_deal_damage(b, src_slot, eslot, &o);
    }
}

static void lemuen_update_lock_pos(const ShBattle *b, T6LemuenLock *L) {
    if (!L || L->gone) return;
    if (!t6_valid_slot(b, L->slot) || b->units[L->slot].id != L->id) {
        L->gone = true;
        return;
    }
    const ShUnit *e = &b->units[L->slot];
    if (!e->alive) {
        L->x = e->x;
        L->y = e->y;
        L->gone = true;
    } else if (!e->hidden) {
        L->x = e->x;
        L->y = e->y;
    }
}

static int32_t lemuen_pick_lock(const ShBattle *b, const ShUnit *u, const T6UnitData *ud) {
    int32_t cands[SH_MAX_ENEMIES];
    int32_t n = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, cands, SH_MAX_ENEMIES);
    /* Include wanted enemies anywhere on field */
    for (int32_t i = 0; i < b->enemy_count && n < SH_MAX_ENEMIES; i++) {
        int32_t eslot = b->enemy_slots[i];
        const ShUnit *e = &b->units[eslot];
        if (!sh_kit_can_target_enemy(b, u, e, true, false, false)) continue;
        if (!sh_kit_has_buff(b, eslot, "lemuen:wanted")) continue;
        bool dup = false;
        for (int32_t j = 0; j < n; j++) if (cands[j] == eslot) { dup = true; break; }
        if (!dup) cands[n++] = eslot;
    }
    if (n <= 0) return -1;
    sh_kit_sort_targets(b, u->slot, cands, n, SH_SORT_LOWEST_DEF);
    int32_t best = cands[0];
    int32_t best_cnt = 1000000;
    for (int32_t i = 0; i < n; i++) {
        int32_t cnt = 0;
        for (int32_t k = 0; k < ud->u.lemuen.lock_cnt; k++) {
            if (ud->u.lemuen.locks[k].slot == cands[i] &&
                ud->u.lemuen.locks[k].id == b->units[cands[i]].id) {
                cnt++;
            }
        }
        if (cnt < best_cnt) {
            best_cnt = cnt;
            best = cands[i];
        }
    }
    return best;
}

static void lemuen_s1_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                                bool *io_no_ammo, void *user_data) {
    (void)io_no_ammo;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    double scale = ud->p[0]; /* attack@atk_scale */
    int32_t foes[SH_MAX_ENEMIES];
    int32_t n = sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_LOWEST_DEF, 2, true, false, foes);
    for (int32_t i = 0; i < n; i++) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, scale);
        o.is_attack = true;
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, foes[i], &o);
    }
    t6_emit_ammo_used(b, ud->rt->bus, u->slot, sk->ammo_left - 1);
}

static void lemuen_s2_end_aim(ShBattle *b, ShUnit *u, T6UnitData *ud) {
    ud->u.lemuen.aim_slot = -1;
    ud->u.lemuen.aim_id = -1;
    ud->u.lemuen.aim_t = 0.0;
    sh_kit_remove_buff_tag(b, u->slot, "lemuen:aim");
}

static void lemuen_s2_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (ud) lemuen_s2_end_aim(b, u, ud);
}

static void lemuen_s2_on_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *user_data) {
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !sk || !b || !u) return;
    if (ud->u.lemuen.aim_slot >= 0) {
        int32_t as = ud->u.lemuen.aim_slot;
        if (!t6_valid_slot(b, as) || b->units[as].id != ud->u.lemuen.aim_id ||
            !b->units[as].alive || b->units[as].hidden || !sh_kit_has_buff(b, as, "lemuen:wanted")) {
            lemuen_s2_end_aim(b, u, ud);
        }
    }
    if (!t6_can_act(b, u)) return;
    if (ud->u.lemuen.aim_slot < 0) {
        if (sk->ammo_left <= 0) return;
        int32_t cands[SH_MAX_ENEMIES];
        int32_t n = 0;
        for (int32_t i = 0; i < b->enemy_count; i++) {
            int32_t eslot = b->enemy_slots[i];
            const ShUnit *e = &b->units[eslot];
            if (!sh_kit_can_target_enemy(b, u, e, true, false, false)) continue;
            if (!sh_kit_has_buff(b, eslot, "lemuen:wanted")) continue;
            cands[n++] = eslot;
        }
        if (n <= 0) return;
        sh_kit_sort_targets(b, u->slot, cands, n, SH_SORT_LOWEST_DEF);
        ud->u.lemuen.aim_slot = cands[0];
        ud->u.lemuen.aim_id = b->units[cands[0]].id;
        ud->u.lemuen.aim_t = 0.0;
        ShKitBuffSpec dis;
        memset(&dis, 0, sizeof(dis));
        dis.flags = SH_FLAG_DISARM;
        dis.duration = INFINITY;
        sh_kit_add_buff(b, u->slot, u->slot, "lemuen:aim", &dis);
        sk->ammo_left--;
        t6_emit_ammo_used(b, ud->rt->bus, u->slot, sk->ammo_left);
    }
    ud->u.lemuen.aim_t += dt;
    double main_s = ud->p[1], ex_s = ud->p[2], fin_s = ud->p[3], iv = ud->p[4], dur = ud->p[5];
    int32_t max_steps = ud->ip[0];
    int32_t step = (int32_t)floor((ud->u.lemuen.aim_t + 1e-9) / iv);
    if (step > max_steps) step = max_steps;
    double scale = main_s + ex_s * (double)step;
    if (scale > fin_s) scale = fin_s;

    int32_t tgt_slot = ud->u.lemuen.aim_slot;
    ShUnit *e = &b->units[tgt_slot];
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    const ShUnitStats *es = sh_unit_stats_fast(b, e);
    if (ud->u.lemuen.aim_t + 1e-9 < dur && !(us->atk * scale > e->hp + es->def)) return;

    lemuen_s2_end_aim(b, u, ud);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, scale);
    o.bypass_dodge = true;
    o.is_skill = true;
    sh_kit_deal_damage(b, u->slot, tgt_slot, &o);
    if (sk->active && sk->ammo_left <= 0) {
        sh_kit_force_end_skill(ud->rt, u->slot, SH_SK_END_AMMO);
    }
}

static void lemuen_s2_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                             ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (ud) lemuen_s2_end_aim(b, u, ud);
}

static void lemuen_s3_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    t6_save_profile(ud, b, u);
    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.no_attack = true;
    }
    ud->u.lemuen.lock_cnt = 0;
    ud->u.lemuen.lock_acc = ud->p[6]; /* aim_interval */
}

static void lemuen_s3_on_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *user_data) {
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !sk || !b || !u) return;
    for (int32_t i = 0; i < ud->u.lemuen.lock_cnt; i++) {
        lemuen_update_lock_pos(b, &ud->u.lemuen.locks[i]);
    }
    if (!t6_can_act(b, u)) return;
    double aim = ud->p[6];
    ud->u.lemuen.lock_acc += dt;
    if (ud->u.lemuen.lock_acc + 1e-9 < aim) return;
    int32_t eslot = lemuen_pick_lock(b, u, ud);
    if (eslot < 0) {
        ud->u.lemuen.lock_acc = aim;
        return;
    }
    ud->u.lemuen.lock_acc -= aim;
    if (ud->u.lemuen.lock_cnt < T6_MAX_LEMUEN_LOCKS) {
        T6LemuenLock *L = &ud->u.lemuen.locks[ud->u.lemuen.lock_cnt++];
        L->slot = eslot;
        L->id = b->units[eslot].id;
        L->x = b->units[eslot].x;
        L->y = b->units[eslot].y;
        L->gone = false;
    }
    sk->ammo_left--;
    t6_emit_ammo_used(b, ud->rt->bus, u->slot, sk->ammo_left);
    if (sk->active && sk->ammo_left <= 0) {
        sh_kit_force_end_skill(ud->rt, u->slot, SH_SK_END_AMMO);
    }
}

static void lemuen_fire_one_shell(ShBattle *b, ShUnit *u, T6UnitData *ud) {
    if (!b || !u || !ud || ud->u.lemuen.shells_left <= 0) return;
    int32_t idx = ud->u.lemuen.shell_idx++;
    ud->u.lemuen.shells_left--;
    if (idx >= 0 && idx < ud->u.lemuen.lock_cnt) {
        T6LemuenLock *L = &ud->u.lemuen.locks[idx];
        lemuen_update_lock_pos(b, L);
        double sp = ud->p[11];
        double r_off = sp > 0.0 ? sh_rng_range(&b->rng, -sp, sp) : 0.0;
        double c_off = sp > 0.0 ? sh_rng_range(&b->rng, -sp, sp) : 0.0;
        int32_t rr = 0, rc = 0;
        sh_dir_vec((ShDir)u->dir, &rr, &rc);
        double ox = (rr == 0) ? (rc >= 0 ? c_off : -c_off) : (rr > 0 ? -r_off : r_off);
        double oy = (rr == 0) ? (rc >= 0 ? r_off : -r_off) : (rr > 0 ? c_off : -c_off);
        for (int32_t s = 0; s < 16; s++) {
            if (!ud->u.lemuen.blasts[s].active) {
                ud->u.lemuen.blasts[s].active = true;
                ud->u.lemuen.blasts[s].at = b->time + LEMUEN_SHELL_FLIGHT;
                ud->u.lemuen.blasts[s].x = L->x + ox;
                ud->u.lemuen.blasts[s].y = L->y + oy;
                ud->u.lemuen.blasts[s].atk = ud->u.lemuen.shell_atk;
                break;
            }
        }
    }
}

static void lemuen_s3_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                             ShSkillEndReason reason, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    t6_restore_profile(ud, b, u);
    if (reason != SH_SK_END_DEATH && u->alive && ud->u.lemuen.lock_cnt > 0) {
        int32_t max_shells = (int32_t)floor(LEMUEN_SHELL_WINDOW / LEMUEN_SHELL_INTERVAL + 1e-9);
        int32_t n = ud->u.lemuen.lock_cnt < max_shells ? ud->u.lemuen.lock_cnt : max_shells;
        ud->u.lemuen.shells_left = n;
        ud->u.lemuen.shell_idx = 0;
        ud->u.lemuen.shell_acc = 0.0;
        ud->u.lemuen.shell_atk = sh_unit_stats_fast(b, u)->atk;
        ud->u.lemuen.shell_seq = u->deploy_seq;
        if (sh_kit_unit_up(u)) {
            lemuen_fire_one_shell(b, u, ud);
        }
    }
}

static void lemuen_on_tick(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u) return;
    double dt = (ctx && ctx->dt > 0.0) ? ctx->dt : SH_TICK;

    /* Pending in-air bombardment shells still land even if Lemuen leaves */
    for (int32_t i = 0; i < 16; i++) {
        T6LemuenBlast *bl = &ud->u.lemuen.blasts[i];
        if (bl->active && b->time + 1e-9 >= bl->at) {
            bl->active = false;
            lemuen_blast(b, u->slot, bl->atk, bl->x, bl->y,
                         ud->p[7], ud->p[8], ud->p[9], ud->p[10]);
        }
    }

    if (!sh_kit_unit_up(u)) {
        ud->u.lemuen.shells_left = 0;
        ud->u.lemuen.wanted_cnt = 0;
        return;
    }

    /* Reset deploy timers if redeployed */
    if (u->deploy_seq != ud->deploy_seq) {
        ud->deploy_seq = u->deploy_seq;
        ud->u.lemuen.extradition_done = false;
        ud->u.lemuen.extradition_at = u->deployed_at + ud->p[14];
    }

    /* Talent 2: Extradition timer (20s after deploy -> permanent ATK%) */
    if (!ud->u.lemuen.extradition_done && b->time + 1e-6 >= ud->u.lemuen.extradition_at) {
        ud->u.lemuen.extradition_done = true;
        if (ud->p[15] != 0.0) {
            ShKitBuffSpec bs;
            memset(&bs, 0, sizeof(bs));
            bs.atk_pct = ud->p[15];
            bs.duration = INFINITY;
            sh_kit_add_buff(b, u->slot, u->slot, "lemuen:extradition", &bs);
        }
    }

    /* Fire queued S3 shells one every 0.3s */
    if (ud->u.lemuen.shells_left > 0) {
        if (u->deploy_seq != ud->u.lemuen.shell_seq) {
            ud->u.lemuen.shells_left = 0;
        } else {
            ud->u.lemuen.shell_acc += dt;
            while (ud->u.lemuen.shells_left > 0 &&
                   ud->u.lemuen.shell_acc + 1e-9 >= LEMUEN_SHELL_INTERVAL) {
                ud->u.lemuen.shell_acc -= LEMUEN_SHELL_INTERVAL;
                lemuen_fire_one_shell(b, u, ud);
            }
        }
    }

    /* Talent 1: Wanted tracker every 0.25s (elite/boss in Laterano range for t0.interval s) */
    ud->u.lemuen.wanted_acc += dt;
    if (ud->u.lemuen.wanted_acc + 1e-9 >= 0.25) {
        ud->u.lemuen.wanted_acc -= 0.25;
        double w_iv = ud->p[12]; /* t0.interval (8s) */
        for (int32_t i = 0; i < b->enemy_count; i++) {
            int32_t eslot = b->enemy_slots[i];
            ShUnit *e = &b->units[eslot];
            if (!e->alive || !sh_kit_is_elite_or_boss(b, e)) continue;
            bool in_lat = false;
            if (!e->hidden) {
                for (int32_t a = 0; a < b->ally_count; a++) {
                    int32_t aslot = b->ally_slots[a];
                    const ShUnit *al = &b->units[aslot];
                    if (!sh_kit_unit_up(al) || al->kind != SH_KIND_OP) continue;
                    if (aslot != u->slot && !t6_is_laterano(b, ud->rt, aslot)) continue;
                    if (t6_enemy_in_unit_range(b, al, e)) { in_lat = true; break; }
                }
            }
            int32_t idx = -1;
            for (int32_t k = 0; k < ud->u.lemuen.wanted_cnt; k++) {
                if (ud->u.lemuen.wanted_ids[k] == e->id) { idx = k; break; }
            }
            if (!in_lat) {
                if (idx >= 0 && !ud->u.lemuen.wanted_marked[idx]) {
                    ud->u.lemuen.wanted_t[idx] = 0.0;
                }
                continue;
            }
            if (idx < 0) {
                if (!sh_kit_can_target_enemy(b, u, e, true, false, false)) continue;
                if (ud->u.lemuen.wanted_cnt < T6_MAX_TRACKED_FOES) {
                    idx = ud->u.lemuen.wanted_cnt++;
                    ud->u.lemuen.wanted_ids[idx] = e->id;
                    ud->u.lemuen.wanted_t[idx] = 0.0;
                    ud->u.lemuen.wanted_marked[idx] = false;
                }
            }
            if (idx >= 0 && !ud->u.lemuen.wanted_marked[idx]) {
                ud->u.lemuen.wanted_t[idx] += 0.25;
                if (ud->u.lemuen.wanted_t[idx] + 1e-9 >= w_iv) {
                    ud->u.lemuen.wanted_marked[idx] = true;
                    ShKitBuffSpec wb;
                    memset(&wb, 0, sizeof(wb));
                    wb.duration = INFINITY;
                    wb.visible = true;
                    sh_kit_add_buff(b, eslot, u->slot, "lemuen:wanted", &wb);
                }
            }
        }
    }

    /* Sync Lemuen extra range with all live, visible Wanted enemies (battle.setExtraRange) */
    if (u->ally_idx >= 0 && b->ally_ranges) {
        sh_unit_refresh_range(b, u);
        ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
        for (int32_t i = 0; i < b->enemy_count; i++) {
            int32_t eslot = b->enemy_slots[i];
            const ShUnit *e = &b->units[eslot];
            if (!e->alive || e->hidden || !sh_kit_has_buff(b, eslot, "lemuen:wanted")) continue;
            int32_t ekeys[32];
            int32_t ekn = 0;
            if (e->hit_area.active) {
                ekn = sh_body_keys(e, ekeys, 32);
            } else {
                int32_t er = sh_js_round_i32(e->y), ec = sh_js_round_i32(e->x);
                if (sh_grid_in_bounds(er, ec)) { ekeys[0] = er * SH_COLS + ec; ekn = 1; }
            }
            for (int32_t ki = 0; ki < ekn; ki++) {
                int32_t k = ekeys[ki];
                if (k >= 0 && k < SH_TILES && !(ar->range_key_bits[k >> 6] & (UINT64_C(1) << (k & 63)))) {
                    ar->range_key_bits[k >> 6] |= (UINT64_C(1) << (k & 63));
                    if (ar->range_key_count < SH_MAX_RANGE_CELLS) {
                        ar->range_keys[ar->range_key_count++] = (uint16_t)k;
                    }
                }
            }
        }
    }

    /* Module trait fallback: native non-lethal hit while skill off grants +tb.sp */
    if (ud->p[16] > 0.0 && u->stat_attacks > ud->last_attacks) {
        int32_t d_atk = u->stat_attacks - ud->last_attacks;
        int32_t d_kill = u->stat_kills - ud->last_kills;
        ud->last_attacks = u->stat_attacks;
        ud->last_kills = u->stat_kills;
        if (!sh_kit_skill_active(ud->rt, u->slot) && d_atk > d_kill) {
            sh_kit_grant_sp(ud->rt, u->slot, ud->p[16] * (double)(d_atk - d_kill), SH_SP_REASON_GRANT);
        }
    }
}

static void lemuen_on_hit(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u) || !ctx) return;
    if (!t6_valid_slot(b, ctx->source_slot) || !t6_valid_slot(b, ctx->target_slot)) return;
    const ShUnit *src = &b->units[ctx->source_slot];
    const ShUnit *tgt = &b->units[ctx->target_slot];
    if (src->side != SH_SIDE_ALLY || tgt->side != SH_SIDE_ENEMY) return;
    if (ctx->source_slot != u->slot && !t6_is_laterano(b, ud->rt, ctx->source_slot)) return;
    if (sh_kit_has_buff(b, ctx->target_slot, "lemuen:wanted") && ud->p[13] > 1.0) {
        ctx->mul *= ud->p[13];
    }
}

static void lemuen_on_skill_start(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u) || !ctx) return;
    bool ext_ready = ud->u.lemuen.extradition_done || (b->time - u->deployed_at >= ud->p[14] - 1e-6);
    if (!ext_ready) return;
    if (!t6_valid_slot(b, ctx->unit_slot)) return;
    ShSkillRuntime *sk = sh_kit_skill_rt(ud->rt, ctx->unit_slot);
    if (!sk || sk->kind != SH_SK_AMMO) return;
    if (ctx->unit_slot == u->slot) {
        if (ud->ip[1] > 0 && sk->active) sk->ammo_left += ud->ip[1];
    } else if (ud->ip[2] > 0 && sk->active && b->units[ctx->unit_slot].kind == SH_KIND_OP &&
               t6_is_laterano(b, ud->rt, ctx->unit_slot)) {
        sk->ammo_left += ud->ip[2];
    }
}

static bool kit_lemuen(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T6UnitData *ud = t6_alloc_unit(ctx);
    if (!ud) return false;
    ud->skill_choice = t6_skill_choice(ctx, "skchr_lemuen_1", "skchr_lemuen_2", "skchr_lemuen_3", 3);
    ud->is_default_skill = (ud->skill_choice == 3);

    ud->p[0]  = sh_kit_bb_lookup(ctx->skill_bb, "attack@atk_scale", 1.8);
    ud->p[1]  = sh_kit_bb_lookup(ctx->skill_bb, "attack@main_atk_scale", 1.8);
    ud->p[2]  = sh_kit_bb_lookup(ctx->skill_bb, "attack@ex_atk_scale", 0.25);
    ud->p[3]  = sh_kit_bb_lookup(ctx->skill_bb, "attack@fin_atk_scale", 4.3);
    ud->p[4]  = fmax(0.05, sh_kit_bb_lookup(ctx->skill_bb, "attack@interval", 0.25));
    ud->p[5]  = sh_kit_bb_lookup(ctx->skill_bb, "attack@aim_duration", 2.5);
    ud->ip[0] = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "attack@trig_cnt", 10.0));
    ud->p[6]  = fmax(0.05, sh_kit_bb_lookup(ctx->skill_bb, "attack@aim_interval", 0.5));
    ud->p[7]  = sh_kit_bb_lookup(ctx->skill_bb, "attack@dist_1", 0.8);
    ud->p[8]  = sh_kit_bb_lookup(ctx->skill_bb, "attack@dist_2",
                                 sh_kit_bb_lookup(ctx->skill_bb, "attack@projectile_range", 1.5));
    ud->p[9]  = sh_kit_bb_lookup(ctx->skill_bb, "attack@proj_atk_scale_1", 3.6);
    ud->p[10] = sh_kit_bb_lookup(ctx->skill_bb, "attack@proj_atk_scale_2", 2.4);
    ud->p[11] = fmax(0.0, sh_kit_bb_lookup(ctx->skill_bb, "attack@emit_offset", 0.2));

    ud->p[12] = sh_kit_talent_bb(u, 0, "interval", 8.0);
    ud->p[13] = sh_kit_talent_bb(u, 0, "damage_scale", 1.15);
    ud->p[14] = sh_kit_talent_bb(u, 1, "interval", 20.0);
    ud->p[15] = sh_kit_talent_bb(u, 1, "atk", 0.15);
    ud->ip[1] = (int32_t)floor(sh_kit_talent_bb(u, 1, "add_count", 2.0));
    ud->ip[2] = (int32_t)floor(sh_kit_talent_bb(u, 1, "ex_add_count", 1.0));
    ud->p[16] = sh_kit_trait_bb(u, "sp", 0.0);

    ud->u.lemuen.aim_slot = -1;
    ud->u.lemuen.aim_id = -1;
    ud->u.lemuen.extradition_at = u->deployed_at + ud->p[14];
    ud->last_attacks = u->stat_attacks;
    ud->last_kills = u->stat_kills;

    if (ud->skill_choice == 1) {
        int32_t ammo = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "attack@trigger_time", 5.0));
        if (ammo < 1) ammo = 5;
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.max_targets = 1.0; /* base 1 + 1 = 2 */
        sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 18.0),
                                sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 10.0),
                                ammo, &sb, NULL, NULL, lemuen_s1_on_attack, ud);
    } else if (ud->skill_choice == 2) {
        int32_t ammo = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "attack@trigger_time", 6.0));
        if (ammo < 1) ammo = 6;
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.aspd = sh_kit_bb_lookup(ctx->skill_bb, "attack_speed", 30.0);
        sb.atk_pct = sh_kit_bb_lookup(ctx->skill_bb, "atk", 0.5);
        ShSkillRuntime *sk = sh_kit_setup_skill_ammo(
            ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 25.0),
            sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 15.0),
            ammo, &sb, lemuen_s2_on_start, lemuen_s2_on_end, NULL, ud);
        if (sk) sk->on_tick = lemuen_s2_on_tick;
    } else {
        int32_t ammo = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "attack@trigger_time", 5.0));
        if (ammo < 1) ammo = 5;
        ShSkillRuntime *sk = sh_kit_setup_skill_ammo(
            ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 30.0),
            sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 20.0),
            ammo, NULL, lemuen_s3_on_start, lemuen_s3_on_end, NULL, ud);
        if (sk) sk->on_tick = lemuen_s3_on_tick;
    }

    t6_hook_on(ctx->rt, u->slot, SH_HOOK_TICK, lemuen_on_tick, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_HIT, lemuen_on_hit, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_SKILL_START, lemuen_on_skill_start, ud, 0);
    return true;
}

/* =========================================================================
 * 02. Pramanix Alter / Sbell2 (chess_char_6_02_a / char_1046_sbell2)
 *     S1: 2-charge frost nova + cold + directional push + forward snow line;
 *     S2: Toggle snow spread + frozen goal icetgt + snow DoT + leave cold;
 *     S3: Duration ATK/ASPD/RES-ignore + attract all non-boss ground foes;
 *     T1: Snow layers (slow + enter arts dmg + leave clear);
 *     T2: Cold attackers + once-per-deploy fatal save + self/foe freeze;
 *     Module: +damage per enemy in range (max 5).
 * ========================================================================= */

static bool sbell2_freeze_tile(ShBattle *b, ShUnit *u, T6UnitData *ud, int32_t k) {
    if (k < 0 || k >= SH_TILES) return false;
    int32_t r = k / SH_COLS, c = k % SH_COLS;
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g || g->tiles[k].special != SH_SPECIAL_END) return false;
    if (sh_kit_count_tokens(ud->rt, u->slot, SH_TOK_INERT_MARKER) > 0) return false;
    if (t6_is_reserved_tile(b, r, c)) return false;
    int32_t tslot = sh_kit_spawn_token(ud->rt, u->slot, "token_10058_sbell2_icetgt", r, c, (ShDir)u->dir, NULL);
    if (tslot < 0) return false;
    ud->u.sbell2.snow[k] = 0;
    return true;
}

static bool sbell2_add_snow(ShBattle *b, ShUnit *u, T6UnitData *ud, int32_t k, int32_t depth) {
    if (depth > 8 || k < 0 || k >= SH_TILES) return false;
    int32_t r = k / SH_COLS, c = k % SH_COLS;
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g || !sh_grid_in_rect(g, r, c) || !sh_grid_ground_passable(g, r, c, true)) return false;
    int32_t max_l = ud->ip[0];
    uint8_t cur = ud->u.sbell2.snow[k];
    if (ud->u.sbell2.s2_on && cur >= (uint8_t)max_l && sbell2_freeze_tile(b, u, ud, k)) return true;
    if (cur >= (uint8_t)max_l) {
        if (!ud->u.sbell2.s2_on || ud->u.sbell2.s2_spread_left <= 0) return false;
        static const int32_t dirs[4][2] = { {0, 1}, {1, 0}, {0, -1}, {-1, 0} };
        int32_t best = -1;
        int32_t bl = 999;
        for (int32_t d = 0; d < 4; d++) {
            int32_t nr = r + dirs[d][0], nc = c + dirs[d][1];
            if (!sh_grid_in_rect(g, nr, nc) || !sh_grid_ground_passable(g, nr, nc, true)) continue;
            int32_t nk = nr * SH_COLS + nc;
            int32_t L = ud->u.sbell2.snow[nk];
            if (L < max_l && L < bl) { bl = L; best = nk; }
        }
        if (best < 0) return false;
        ud->u.sbell2.s2_spread_left--;
        return sbell2_add_snow(b, u, ud, best, depth + 1);
    }
    ud->u.sbell2.snow[k] = (uint8_t)(cur + 1);
    if (ud->u.sbell2.s2_on && cur + 1 >= (uint8_t)max_l) {
        sbell2_freeze_tile(b, u, ud, k);
    }
    return true;
}

static void sbell2_lay_snow(ShBattle *b, ShUnit *u, T6UnitData *ud) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges) return;
    int32_t uslot = ud->slot;
    int16_t rk_cnt = b->ally_ranges[u->ally_idx].range_key_count;
    uint16_t rkeys[SH_MAX_RANGE_CELLS];
    memcpy(rkeys, b->ally_ranges[u->ally_idx].range_keys, (size_t)rk_cnt * sizeof(uint16_t));
    for (int32_t i = 0; i < rk_cnt; i++) {
        sbell2_add_snow(b, &b->units[uslot], ud, rkeys[i], 0);
    }
}

static void sbell2_s1_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    int32_t fr = 0, fc = 0;
    sh_dir_vec((ShDir)u->dir, &fr, &fc);
    int32_t foes[SH_MAX_ENEMIES];
    int32_t n = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
    for (int32_t i = 0; i < n; i++) {
        ShUnit *e = &b->units[foes[i]];
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, ud->p[0]);
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, foes[i], &o);
        if (!e->alive) continue;
        if (ud->p[1] > 0.0) sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_COLD, ud->p[1], 0.0);
        if (!sh_unit_is_flying_fast(b, e) && ud->ip[1] > 0) {
            sh_kit_push_from(b, u->slot, foes[i], u->x - (double)fc, u->y - (double)fr, ud->ip[1], true, true);
        }
    }
    const ShGrid *g = sh_battle_grid_ro(b);
    int32_t line_n = ud->ip[2];
    for (int32_t d = 1; d <= line_n; d++) {
        int32_t r = u->tile_r + fr * d, c = u->tile_c + fc * d;
        if (!g || !sh_grid_in_rect(g, r, c)) break;
        sbell2_add_snow(b, u, ud, r * SH_COLS + c, 0);
    }
}

static void sbell2_s2_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk; (void)b; (void)u;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud) return;
    ud->u.sbell2.s2_on = true;
    ud->u.sbell2.s2_spread_left = ud->ip[3];
    ud->u.sbell2.s2_dot = ud->p[2];
    ud->u.sbell2.s2_cold = ud->p[3];
}

static void sbell2_s2_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                             ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)b; (void)reason;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud) return;
    ud->u.sbell2.s2_on = false;
    sh_kit_despawn_tokens(ud->rt, u->slot, SH_TOK_INERT_MARKER);
}

static void sbell2_s3_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    t6_save_range(ud, b, u);
    t6_set_range(b, u, T6_GRID_X_2, 21);
    double dur = ud->p[4]; /* attract_time */
    if (!(dur > 0.0)) return;
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g) return;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t n = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
    for (int32_t i = 0; i < n; i++) {
        ShUnit *e = &b->units[foes[i]];
        if (!e->alive || e->is_boss || sh_unit_is_flying_fast(b, e)) continue;
        int32_t best_r = -1, best_c = -1;
        double bd = INFINITY;
        for (int32_t a = 0; a < 8; a++) {
            int32_t rr = u->tile_r + SH_KIT_GRID_AROUND8[a * 2];
            int32_t cc = u->tile_c + SH_KIT_GRID_AROUND8[a * 2 + 1];
            if (!sh_grid_ground_passable(g, rr, cc, false)) continue;
            double d = sh_hypot_fast(e->x - (double)cc, e->y - (double)rr);
            if (d < bd - 1e-9) { bd = d; best_r = rr; best_c = cc; }
        }
        if (best_r >= 0) {
            sh_kit_apply_attract(ud->rt, b, u->slot, foes[i], best_r, best_c, dur);
        }
    }
}

static void sbell2_s3_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                             ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (ud) t6_restore_range(ud, b, u);
}

static void sbell2_on_tick(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u)) return;
    double dt = (ctx && ctx->dt > 0.0) ? ctx->dt : SH_TICK;

    if (u->deploy_seq != ud->deploy_seq) {
        ud->deploy_seq = u->deploy_seq;
        memset(ud->u.sbell2.snow, 0, sizeof(ud->u.sbell2.snow));
        ud->u.sbell2.snow_acc = 0.0;
        ud->u.sbell2.bless_used = false;
        if (ud->p[5] > 0.0) sbell2_lay_snow(b, u, ud);
    }

    /* Snow lay timer */
    double iv = sh_kit_skill_active(ud->rt, u->slot) ? ud->p[7] : ud->p[6];
    ud->u.sbell2.snow_acc += dt;
    if (ud->u.sbell2.snow_acc + 1e-9 >= iv) {
        ud->u.sbell2.snow_acc = 0.0;
        sbell2_lay_snow(b, u, ud);
        u = t6_unit_of(ud, b);
        if (!u || !sh_kit_unit_up(u)) return;
    }

    /* Check enemy tile transitions & snow slow */
    double slow_per = ud->p[8]; /* move_speed (negative e.g. -0.1) */
    double enter_sc = ud->p[9]; /* talent_magic_scale */
    bool any_snow = false;
    for (int32_t k = 0; k < SH_TILES; k++) if (ud->u.sbell2.snow[k] > 0) { any_snow = true; break; }
    if (any_snow) {
        for (int32_t i = 0; i < b->enemy_count; i++) {
            int32_t eslot = b->enemy_slots[i];
            ShUnit *e = &b->units[eslot];
            if (!e->alive || e->hidden) continue;
            int32_t er = sh_js_round_i32(e->y), ec = sh_js_round_i32(e->x);
            int32_t k = sh_grid_in_bounds(er, ec) ? (er * SH_COLS + ec) : -1;
            int32_t tidx = -1;
            for (int32_t t = 0; t < ud->u.sbell2.track_cnt; t++) {
                if (ud->u.sbell2.last_id[t] == e->id) { tidx = t; break; }
            }
            int32_t prev = -1;
            if (tidx < 0 && ud->u.sbell2.track_cnt < T6_MAX_TRACKED_FOES) {
                tidx = ud->u.sbell2.track_cnt++;
                ud->u.sbell2.last_id[tidx] = e->id;
                ud->u.sbell2.last_tile[tidx] = (int16_t)k;
            } else if (tidx >= 0) {
                prev = ud->u.sbell2.last_tile[tidx];
                if (prev != k) {
                    ud->u.sbell2.last_tile[tidx] = (int16_t)k;
                    bool fly = sh_unit_is_flying_fast(b, e);
                    bool had_snow = (prev >= 0 && prev < SH_TILES && !fly && ud->u.sbell2.snow[prev] > 0);
                    if (had_snow) ud->u.sbell2.snow[prev] = 0;
                    if (!fly && k >= 0 && ud->u.sbell2.snow[k] > 0 && enter_sc > 0.0) {
                        ShKitDmgOpts o;
                        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, enter_sc);
                        o.is_talent = true;
                        sh_kit_deal_damage(b, u->slot, eslot, &o);
                    }
                    if (ud->u.sbell2.s2_on && had_snow && (k < 0 || ud->u.sbell2.snow[k] == 0) &&
                        e->alive && ud->u.sbell2.s2_cold > 0.0) {
                        sh_kit_apply_status(b, eslot, u->slot, SH_STATUS_COLD, ud->u.sbell2.s2_cold, 0.0);
                    }
                }
            }
            if (k >= 0 && ud->u.sbell2.snow[k] > 0 && e->alive && slow_per != 0.0) {
                ShKitBuffSpec sb;
                memset(&sb, 0, sizeof(sb));
                double mm = 1.0 + slow_per * (double)ud->u.sbell2.snow[k];
                if (mm <= 0.0) { sb.zero_move_mul = true; } else { sb.move_mul = mm; }
                sb.duration = 0.2;
                sb.refresh = SH_REFRESH_REPLACE;
                sh_kit_add_timed_buff(b, eslot, u->slot, "sbell2:snow", 0.2, &sb);
            }
        }
        /* S2 snow DoT once per second */
        if (ud->u.sbell2.s2_on && ud->u.sbell2.s2_dot > 0.0) {
            ud->u.sbell2.dot_acc += dt;
            if (ud->u.sbell2.dot_acc + 1e-9 >= 1.0) {
                ud->u.sbell2.dot_acc -= 1.0;
                for (int32_t i = 0; i < b->enemy_count; i++) {
                    int32_t eslot = b->enemy_slots[i];
                    ShUnit *e = &b->units[eslot];
                    if (!e->alive || e->hidden || sh_unit_is_flying_fast(b, e)) continue;
                    int32_t er = sh_js_round_i32(e->y), ec = sh_js_round_i32(e->x);
                    if (sh_grid_in_bounds(er, ec) && ud->u.sbell2.snow[er * SH_COLS + ec] > 0) {
                        ShKitDmgOpts o;
                        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, ud->u.sbell2.s2_dot);
                        o.is_skill = true;
                        o.is_dot = true;
                        sh_kit_deal_damage(b, u->slot, eslot, &o);
                    }
                }
            }
        } else {
            ud->u.sbell2.dot_acc = 0.0;
        }
    }

    /* Module: +mod.damage_scale per enemy in range (max cap) */
    if (ud->p[14] > 0.0) {
        ud->u.sbell2.heart_acc += dt;
        if (ud->u.sbell2.heart_acc + 1e-9 >= 0.25) {
            ud->u.sbell2.heart_acc = 0.0;
            int32_t foes[SH_MAX_ENEMIES];
            int32_t n = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
            if (n > ud->ip[4]) n = ud->ip[4];
            if (n > 0) {
                ShKitBuffSpec hb;
                memset(&hb, 0, sizeof(hb));
                hb.dmg_dealt_mul = 1.0 + ud->p[14] * (double)n;
                hb.refresh = SH_REFRESH_REPLACE;
                sh_kit_add_timed_buff(b, u->slot, u->slot, "sbell2:heart", 0.4, &hb);
            }
        }
    }
}

static void sbell2_on_damaged(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !ctx || ctx->target_slot != u->slot) return;
    if (ud->p[10] > 0.0 && t6_valid_slot(b, ctx->source_slot)) {
        ShUnit *s = &b->units[ctx->source_slot];
        if (s->side == SH_SIDE_ENEMY && s->alive) {
            sh_kit_apply_status(b, ctx->source_slot, u->slot, SH_STATUS_COLD, ud->p[10], 0.0);
        }
    }
}

static void sbell2_on_fatal(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !ctx || ctx->unit_slot != u->slot || ctx->prevented || ud->u.sbell2.bless_used) return;
    ctx->prevented = true;
    ud->u.sbell2.bless_used = true;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    u->hp = fmax(1.0, us->max_hp * ud->p[13]);
    if (ud->p[11] > 0.0) sh_unit_apply_status_ex(b, u, SH_STATUS_FREEZE, ud->p[11], 0.0, u->slot, true, false);
    if (ud->p[12] > 0.0) {
        int32_t foes[SH_MAX_ENEMIES];
        int32_t n = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
        for (int32_t i = 0; i < n; i++) {
            sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_FREEZE, ud->p[12], 0.0);
        }
    }
}

static bool kit_sbell2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T6UnitData *ud = t6_alloc_unit(ctx);
    if (!ud) return false;
    ud->skill_choice = t6_skill_choice(ctx, "skchr_sbell2_1", "skchr_sbell2_2", "skchr_sbell2_3", 3);
    ud->is_default_skill = (ud->skill_choice == 3);

    ud->ip[0] = (int32_t)floor(sh_kit_talent_bb(u, 0, "max_cast_cnt", 5.0));
    if (ud->ip[0] < 1) ud->ip[0] = 5;
    ud->p[0]  = sh_kit_bb_lookup(ctx->skill_bb, "atk_scale", 2.2);
    ud->p[1]  = sh_kit_bb_lookup(ctx->skill_bb, "cold", 4.0);
    ud->ip[1] = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "force", 1.0));
    ud->ip[2] = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "trig_cnt", 5.0));
    ud->ip[3] = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "talent@max_cast_tile_count", 20.0));
    ud->p[2]  = sh_kit_bb_lookup(ctx->skill_bb, "talent@s2_magic_scale", 0.2);
    ud->p[3]  = sh_kit_bb_lookup(ctx->skill_bb, "talent@cold", 3.0);
    ud->p[4]  = sh_kit_bb_lookup(ctx->skill_bb, "attract_time", 6.0);
    ud->p[5]  = sh_kit_talent_bb(u, 0, "first_snow", 1.0);
    ud->p[6]  = fmax(0.5, sh_kit_talent_bb(u, 0, "interval", 5.5));
    ud->p[7]  = fmax(0.5, sh_kit_bb_lookup(ctx->skill_bb, "interval", ud->p[6]));
    ud->p[8]  = sh_kit_talent_bb(u, 0, "move_speed", -0.1);
    ud->p[9]  = sh_kit_talent_bb(u, 0, "talent_magic_scale", 0.45);
    ud->p[10] = sh_kit_talent_bb(u, 1, "cold", 3.0);
    ud->p[11] = sh_kit_talent_bb(u, 1, "freeze", 4.0);
    ud->p[12] = sh_kit_talent_bb(u, 1, "c2e_freeze", 4.0);
    ud->p[13] = sh_kit_talent_bb(u, 1, "hp_ratio", 1.0);
    ud->p[14] = sh_kit_module_bb(u, "damage_scale", 0.0);
    ud->ip[4] = (int32_t)floor(sh_kit_module_bb(u, "max_valid_stack_cnt", 5.0));
    if (ud->ip[4] < 1) ud->ip[4] = 5;

    if (ud->p[5] > 0.0) sbell2_lay_snow(b, u, ud);

    if (ud->skill_choice == 1) {
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_SEARCH, SH_SP_TIME,
                                   sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 12.0),
                                   sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 6.0),
                                   2, false, sbell2_s1_on_start, NULL, NULL, ud);
    } else if (ud->skill_choice == 2) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_scale_mul = sh_kit_bb_lookup(ctx->skill_bb, "attack@atk_scale_s2", 1.3);
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                  sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 40.0),
                                  sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 20.0),
                                  0.0, &sb, sbell2_s2_on_start, sbell2_s2_on_end, NULL, ud);
    } else {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb_lookup(ctx->skill_bb, "atk", 1.2);
        sb.aspd = sh_kit_bb_lookup(ctx->skill_bb, "attack_speed", 30.0);
        sb.res_ignore_flat = sh_kit_bb_lookup(ctx->skill_bb, "magic_resist_penetrate_fixed", 15.0);
        sb.atk_scale_mul = sh_kit_bb_lookup(ctx->skill_bb, "attack@atk_scale_s3", 1.5);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(
            ctx->rt, u->slot, SH_TRIG_CUSTOM_RANGE, SH_SP_TIME,
            sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 45.0),
            sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 30.0),
            t6_dur(ctx->skill_bb, 20.0),
            &sb, sbell2_s3_on_start, sbell2_s3_on_end, NULL, ud);
        if (sk) sk->manual = true;
        t6_set_trig_range(sk, T6_GRID_X_2, 21);
    }

    t6_hook_on(ctx->rt, u->slot, SH_HOOK_TICK, sbell2_on_tick, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_DAMAGED, sbell2_on_damaged, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_FATAL, sbell2_on_fatal, ud, -50);
    return true;
}

/* =========================================================================
 * 03. Yu (chess_char_6_03_a / char_2026_yu)
 *     S1: Taunt passive + HP/DEF+ + Burn counter on enemy damage;
 *     S2: HP/ATK/Block+ + Arts attack + AoE Arts burst + Teleport ground foes;
 *     S3: HP/ATK/DEF+ + Fire Wall (allies crossing arts -> Burn; blocks enemy proj);
 *     T1: Protect while blocking + Burn & Arts DoT on blocked enemies;
 *     T2: >=4 ops -> HP regen + elem heal (all ops during S3);
 *     Module: blocking elem amp + arts amp vs burning targets.
 * ========================================================================= */

static bool yu_crosses_wall(const T6UnitData *ud, const ShUnit *a, const ShUnit *b_u) {
    if (!ud || !ud->u.yu.wall_on || !a || !b_u) return false;
    double w = ud->u.yu.wall_v;
    return ud->u.yu.wall_axis_y ? ((a->y - w) * (b_u->y - w) < 0.0)
                                : ((a->x - w) * (b_u->x - w) < 0.0);
}

static void yu_s2_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    t6_save_profile(ud, b, u);
    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.dmg_type = SH_DMG_ARTS;
    }
    int32_t foes[SH_MAX_ENEMIES];
    int32_t n = sh_kit_enemies_in_range(b, u->slot, T6_STORM_GRID, 13, true, false, false, foes, SH_MAX_ENEMIES);
    for (int32_t i = 0; i < n; i++) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, ud->p[1]);
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, foes[i], &o);
    }
    for (int32_t i = 0; i < n; i++) {
        t6_teleport_enemy(b, u, &b->units[foes[i]]);
    }
}

static void yu_s2_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                         ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (ud) t6_restore_profile(ud, b, u);
}

static void yu_s3_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk; (void)b;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !u) return;
    int32_t dr = 0, dc = 0;
    sh_dir_vec((ShDir)u->dir, &dr, &dc);
    ud->u.yu.wall_on = true;
    ud->u.yu.wall_axis_y = (dr != 0);
    ud->u.yu.wall_v = (dr == 0) ? ((double)u->tile_c + 0.5 * (double)dc)
                                : ((double)u->tile_r + 0.5 * (double)dr);
    ud->u.yu.touched_cnt = 0;
}

static void yu_s3_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                         ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)b; (void)u; (void)reason;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (ud) {
        ud->u.yu.wall_on = false;
        ud->u.yu.touched_cnt = 0;
    }
}

static void yu_on_tick(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u)) return;
    double dt = (ctx && ctx->dt > 0.0) ? ctx->dt : SH_TICK;

    /* Talent 1: Protect while blocking (0.1s refresh) */
    ud->u.yu.prot_acc += dt;
    if (ud->u.yu.prot_acc + 1e-9 >= 0.1) {
        ud->u.yu.prot_acc = 0.0;
        if (ud->p[4] > 0.0 && u->blocking_count > 0) {
            sh_kit_apply_protect(b, u->slot, ud->p[4], 0.2, u->slot);
        }
    }

    /* Talent 1: Burn + Arts DoT on blocked enemies every t0.interval */
    double dot_iv = ud->p[7];
    ud->u.yu.dot_acc += dt;
    if (ud->u.yu.dot_acc + 1e-9 >= dot_iv) {
        ud->u.yu.dot_acc -= dot_iv;
        if (u->ally_idx >= 0 && b->ally_ranges && u->blocking_count > 0) {
            int16_t blk[SH_MAX_BLOCKING];
            int32_t bc = u->blocking_count;
            memcpy(blk, b->ally_ranges[u->ally_idx].blocking, (size_t)bc * sizeof(int16_t));
            const ShUnitStats *us = sh_unit_stats_fast(b, u);
            for (int32_t i = 0; i < bc; i++) {
                int32_t eslot = blk[i];
                if (!t6_valid_slot(b, eslot) || !b->units[eslot].alive) continue;
                if (ud->p[6] > 0.0) {
                    sh_kit_deal_elem(b, u->slot, eslot, SH_ELEM_BURN, us->atk * ud->p[6],
                                     0.0, SH_DMG_ELEMENTAL, NULL);
                }
                if (ud->p[5] > 0.0 && b->units[eslot].alive) {
                    ShKitDmgOpts o;
                    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, ud->p[5]);
                    o.is_talent = true;
                    o.is_dot = true;
                    sh_kit_deal_damage(b, u->slot, eslot, &o);
                }
            }
        }
    }

    /* Talent 2: Idle Cloud regen & elem heal (>= cnt ops; all ops during S3) */
    double reg_iv = ud->p[10];
    ud->u.yu.regen_acc += dt;
    if (ud->u.yu.regen_acc + 1e-9 >= reg_iv) {
        ud->u.yu.regen_acc -= reg_iv;
        int32_t op_slots[SH_MAX_ALLIES];
        int32_t op_n = 0;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t aslot = b->ally_slots[i];
            const ShUnit *a = &b->units[aslot];
            if (sh_kit_unit_up(a) && a->kind == SH_KIND_OP && a->player_idx == u->player_idx) {
                op_slots[op_n++] = aslot;
            }
        }
        if (op_n >= ud->ip[0]) {
            bool s3_on = ud->is_default_skill && sh_kit_skill_active(ud->rt, u->slot);
            for (int32_t i = 0; i < op_n; i++) {
                int32_t aslot = op_slots[i];
                if (!s3_on && aslot != u->slot) continue;
                const ShUnitStats *as = sh_unit_stats_fast(b, &b->units[aslot]);
                if (ud->p[8] > 0.0) sh_heal_unit(b, u->slot, aslot, as->max_hp * ud->p[8] * reg_iv, true);
                if (ud->p[9] > 0.0) sh_heal_element(b, aslot, SH_ELEM_COUNT, as->max_hp * ud->p[9] * reg_iv);
            }
        }
    }

    /* S3 Fire Wall: scan active enemy projectiles natively (in case projectileStep hook not emitted) */
    if (ud->u.yu.wall_on && ud->p[2] > 0.0 && b->projectiles && b->projectile_count > 0) {
        for (int32_t i = 0; i < b->projectile_count; i++) {
            ShProjectile *pr = &b->projectiles[i];
            if (!pr->alive || !(pr->speed > 0.0)) continue;
            if (!t6_valid_slot(b, pr->source_slot) || b->units[pr->source_slot].side != SH_SIDE_ENEMY) continue;
            double pos = ud->u.yu.wall_axis_y ? pr->y : pr->x;
            if (fabs(pos - ud->u.yu.wall_v) > 0.15 + 1e-9) continue;
            bool seen = false;
            for (int32_t k = 0; k < ud->u.yu.touched_cnt; k++) {
                if (ud->u.yu.touched_proj[k] == pr->id) { seen = true; break; }
            }
            if (seen) continue;
            if (ud->u.yu.touched_cnt < 32) ud->u.yu.touched_proj[ud->u.yu.touched_cnt++] = pr->id;
            if (sh_rng_chance(&b->rng, ud->p[2])) {
                pr->alive = false;
            }
        }
    }
}

static void yu_on_damaged(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u) || !ctx) return;

    /* S1 counter: enemy damages Yu -> Burn on attacker */
    if (ud->skill_choice == 1 && sh_kit_skill_active(ud->rt, u->slot) &&
        ctx->target_slot == u->slot && t6_valid_slot(b, ctx->source_slot)) {
        ShUnit *src = &b->units[ctx->source_slot];
        if (src->side == SH_SIDE_ENEMY && src->alive && ud->p[0] > 0.0) {
            const ShUnitStats *us = sh_unit_stats_fast(b, u);
            sh_kit_deal_elem(b, u->slot, ctx->source_slot, SH_ELEM_BURN, us->atk * ud->p[0],
                             0.0, SH_DMG_ELEMENTAL, NULL);
        }
    }

    /* S3 Fire Wall: another ally deals Arts damage crossing wall -> Burn on target */
    if (ud->u.yu.wall_on && ud->p[3] > 0.0 && ctx->dmg_type == SH_DMG_ARTS && ctx->amount > 0.0 &&
        t6_valid_slot(b, ctx->source_slot) && t6_valid_slot(b, ctx->target_slot)) {
        const ShUnit *src = &b->units[ctx->source_slot];
        const ShUnit *tgt = &b->units[ctx->target_slot];
        if (ctx->source_slot != u->slot && src->side == SH_SIDE_ALLY &&
            tgt->side == SH_SIDE_ENEMY && tgt->alive && yu_crosses_wall(ud, src, tgt)) {
            const ShUnitStats *us = sh_unit_stats_fast(b, u);
            sh_kit_deal_elem(b, u->slot, ctx->target_slot, SH_ELEM_BURN, us->atk * ud->p[3],
                             0.0, SH_DMG_ELEMENTAL, NULL);
        }
    }
}

static void yu_on_elem_hit(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u) || !ctx) return;
    if (ctx->source_slot == u->slot && u->blocking_count > 0 && ud->p[11] > 1.0) {
        ctx->mul *= ud->p[11];
    }
}

static void yu_on_hit(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u) || !ctx || !(ud->p[12] > 1.0)) return;
    if (ctx->dmg_type != SH_DMG_ARTS || !t6_valid_slot(b, ctx->source_slot) || !t6_valid_slot(b, ctx->target_slot)) return;
    const ShUnit *src = &b->units[ctx->source_slot];
    const ShUnit *tgt = &b->units[ctx->target_slot];
    if (tgt->side != SH_SIDE_ENEMY || !t6_has_status(b, tgt, SH_STATUS_BURN_BURST)) return;
    bool s3_on = ud->is_default_skill && sh_kit_skill_active(ud->rt, u->slot);
    if (ctx->source_slot != u->slot &&
        !(src->kind == SH_KIND_OP && src->player_idx == u->player_idx && s3_on)) {
        return;
    }
    int32_t op_n = 0;
    for (int32_t i = 0; i < b->ally_count; i++) {
        const ShUnit *a = &b->units[b->ally_slots[i]];
        if (sh_kit_unit_up(a) && a->kind == SH_KIND_OP && a->player_idx == u->player_idx) op_n++;
    }
    if (op_n >= ud->ip[1]) ctx->mul *= ud->p[12];
}

static bool kit_yu(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T6UnitData *ud = t6_alloc_unit(ctx);
    if (!ud) return false;
    ud->skill_choice = t6_skill_choice(ctx, "skchr_yu_1", "skchr_yu_2", "skchr_yu_3", 3);
    ud->is_default_skill = (ud->skill_choice == 3);

    ud->p[0]  = sh_kit_bb_lookup(ctx->skill_bb, "ep_damage_ratio", 0.5);   /* S1 counter burn */
    ud->p[1]  = sh_kit_bb_lookup(ctx->skill_bb, "atk_scale", 2.0);         /* S2 burst scale */
    ud->p[2]  = ud->is_default_skill ? sh_kit_bb_lookup(ctx->skill_bb, "prob", 0.5) : 0.0;
    ud->p[3]  = ud->is_default_skill ? sh_kit_bb_lookup(ctx->skill_bb, "ep_damage_ratio", 0.35) : 0.0;
    ud->p[4]  = sh_kit_talent_bb(u, 0, "damage_resistance", 0.25);
    ud->p[5]  = sh_kit_talent_bb(u, 0, "atk_scale", 0.45);
    ud->p[6]  = sh_kit_talent_bb(u, 0, "ep_damage_ratio", 0.25);
    ud->p[7]  = fmax(0.1, sh_kit_talent_bb(u, 0, "interval", 1.0));
    ud->ip[0] = (int32_t)floor(sh_kit_talent_bb(u, 1, "cnt", 4.0));
    ud->p[8]  = sh_kit_talent_bb(u, 1, "hp_recovery_per_sec_by_max_hp_ratio", 0.025);
    ud->p[9]  = sh_kit_talent_bb(u, 1, "ep_heal_ratio", 0.02);
    ud->p[10] = fmax(0.1, sh_kit_talent_bb(u, 1, "interval", 1.0));
    ud->p[11] = sh_kit_trait_bb(u, "ep_damage_scale", 1.0);
    ud->p[12] = sh_kit_module_bb(u, "damage_scale", 1.0);
    ud->ip[1] = (int32_t)floor(sh_kit_module_bb(u, "cnt", 4.0));

    if (ud->skill_choice == 1) {
        ShKitBuffSpec tb;
        memset(&tb, 0, sizeof(tb));
        tb.taunt = sh_kit_bb_lookup(ctx->skill_bb, "taunt_level", 1.0);
        tb.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "yu:host", &tb);

        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.hp_pct = sh_kit_bb_lookup(ctx->skill_bb, "max_hp", 0.5);
        sb.def_pct = sh_kit_bb_lookup(ctx->skill_bb, "def", 0.8);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_TAKE_DAMAGE, SH_SP_HIT,
                                    sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 12.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 6.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "duration", 15.0),
                                    &sb, NULL, NULL, NULL, ud);
    } else if (ud->skill_choice == 2) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.hp_pct = sh_kit_bb_lookup(ctx->skill_bb, "max_hp", 0.6);
        sb.atk_pct = sh_kit_bb_lookup(ctx->skill_bb, "atk", 0.8);
        sb.block_cnt = sh_kit_bb_lookup(ctx->skill_bb, "block_cnt", 1.0);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(
            ctx->rt, u->slot, SH_TRIG_CUSTOM_RANGE, SH_SP_TIME,
            sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 25.0),
            sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 15.0),
            t6_dur(ctx->skill_bb, 20.0),
            &sb, yu_s2_on_start, yu_s2_on_end, NULL, ud);
        t6_set_trig_range(sk, T6_STORM_GRID, 13);
    } else {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.hp_pct = sh_kit_bb_lookup(ctx->skill_bb, "max_hp", 0.6);
        sb.atk_pct = sh_kit_bb_lookup(ctx->skill_bb, "atk", 0.5);
        sb.def_pct = sh_kit_bb_lookup(ctx->skill_bb, "def", 0.8);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 40.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 25.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "duration", 30.0),
                                    &sb, yu_s3_on_start, yu_s3_on_end, NULL, ud);
    }

    t6_hook_on(ctx->rt, u->slot, SH_HOOK_TICK, yu_on_tick, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_DAMAGED, yu_on_damaged, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_DAMAGE_APPLIED, yu_on_damaged, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_ELEMENT_HIT, yu_on_elem_hit, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_HIT, yu_on_hit, ud, 0);
    return true;
}

/* =========================================================================
 * 04. Skadi the Corrupting Heart / Skadi2 (chess_char_6_04_a / char_1012_skadi2)
 *     Trait: Bard aura (self + Seaborn), immune to inspire;
 *     S1: Full heal + HP+ + damage transfer to Skadi2 as HP loss;
 *     S2: Toggle (SP_FULL) permanent Inspire ATK & DEF + upgraded regen;
 *     S3: Duration Tide -> Inspire ATK + True AoE dmg (1s) + lethal HP drain;
 *     T1: Inert Seaborn token (25s countdown, auto-redeploy on DP);
 *     T2: Predator ATK/DEF (+Abyssal boost + module +3 SP on deploy in range).
 * ========================================================================= */

static bool skadi2_seaborn_live(const ShBattle *b, const T6UnitData *ud) {
    if (!ud || ud->u.skadi2.seaborn_slot < 0 || !t6_valid_slot(b, ud->u.skadi2.seaborn_slot)) return false;
    const ShUnit *t = &b->units[ud->u.skadi2.seaborn_slot];
    return t->id == ud->u.skadi2.seaborn_id && sh_kit_unit_up(t);
}

static bool skadi2_in_cover(const ShBattle *b, const ShUnit *u, const T6UnitData *ud, const ShUnit *a) {
    if (t6_ally_in_unit_range(b, u, a)) return true;
    if (skadi2_seaborn_live(b, ud)) {
        return t6_ally_in_unit_range(b, &b->units[ud->u.skadi2.seaborn_slot], a);
    }
    return false;
}

static void skadi2_spawn_seaborn(ShBattle *b, ShUnit *u, T6UnitData *ud, int32_t r, int32_t c) {
    static const int32_t k_sea_3x3[18] = {
         1, -1,  1,  0,  1,  1,
         0, -1,  0,  0,  0,  1,
        -1, -1, -1,  0, -1,  1
    };
    ShTokenSpec sp;
    if (!sh_token_spec_from_official_id(&sp, "token_10017_skadi2_dedant")) {
        sh_token_spec_init(&sp, SH_TOK_SUMMON_RANGED);
    }
    sp.profile.no_attack = true;
    sp.countdown = true;
    sp.untargetable = true;
    sp.heal_amount = 0.0;
    sp.life_sec = ud->p[7]; /* 30s */
    sp.respawn_delay = 25.0;
    sp.rel_range_count = 9;
    memcpy(sp.rel_range_rc, k_sea_3x3, sizeof(k_sea_3x3));
    int32_t tslot = sh_kit_spawn_token(ud->rt, u->slot, "token_10017_skadi2_dedant", r, c, (ShDir)u->dir, &sp);
    if (tslot >= 0) {
        ud->u.skadi2.seaborn_slot = tslot;
        ud->u.skadi2.seaborn_id = b->units[tslot].id;
        ud->u.skadi2.seaborn_r = b->units[tslot].tile_r;
        ud->u.skadi2.seaborn_c = b->units[tslot].tile_c;
        ud->u.skadi2.seaborn_expires_at = b->time + ud->p[7];
        ud->u.skadi2.seaborn_pending = false;
    }
}

static void skadi2_s1_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk; (void)user_data;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    u->hp = us->max_hp;
}

static void skadi2_on_tick(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u)) return;
    double dt = (ctx && ctx->dt > 0.0) ? ctx->dt : SH_TICK;

    /* Initial seaborn summon on first active tick (adopt pre-placed spec token if present) */
    if (!ud->u.skadi2.seaborn_spawned_init) {
        ud->u.skadi2.seaborn_spawned_init = true;
        int32_t existing = -1;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t aslot = b->ally_slots[i];
            const ShUnit *t = &b->units[aslot];
            if (t->kind == SH_KIND_TOKEN && t->owner_slot == u->slot && sh_kit_unit_up(t)) {
                existing = aslot;
                break;
            }
        }
        if (existing >= 0) {
            ud->u.skadi2.seaborn_slot = existing;
            ud->u.skadi2.seaborn_id = b->units[existing].id;
            ud->u.skadi2.seaborn_r = b->units[existing].tile_r;
            ud->u.skadi2.seaborn_c = b->units[existing].tile_c;
            ud->u.skadi2.seaborn_expires_at = b->time + ud->p[7];
            ud->u.skadi2.seaborn_pending = false;
        } else {
            skadi2_spawn_seaborn(b, u, ud, -1, -1);
            u = t6_unit_of(ud, b);
            if (!u || !sh_kit_unit_up(u)) return;
        }
    }

    /* Seaborn countdown expiry & auto-redeploy */
    if (ud->u.skadi2.seaborn_slot >= 0) {
        if (!skadi2_seaborn_live(b, ud)) {
            ud->u.skadi2.seaborn_slot = -1;
            ud->u.skadi2.seaborn_pending = true;
            ud->u.skadi2.seaborn_respawn_at = b->time + 25.0;
        } else if (b->time + 1e-9 >= ud->u.skadi2.seaborn_expires_at) {
            sh_token_retreat(&ud->rt->tokens, b, ud->u.skadi2.seaborn_slot, true);
            ud->u.skadi2.seaborn_slot = -1;
            ud->u.skadi2.seaborn_pending = true;
            ud->u.skadi2.seaborn_respawn_at = b->time + 25.0;
        }
    } else if (ud->u.skadi2.seaborn_pending && b->time + 1e-9 >= ud->u.skadi2.seaborn_respawn_at) {
        int32_t pidx = u->player_idx;
        if (pidx >= 0 && pidx < b->player_count && b->players[pidx].dp + 1e-9 >= 5.0 &&
            !t6_is_reserved_tile(b, ud->u.skadi2.seaborn_r, ud->u.skadi2.seaborn_c)) {
            b->players[pidx].dp -= 5.0;
            skadi2_spawn_seaborn(b, u, ud, ud->u.skadi2.seaborn_r, ud->u.skadi2.seaborn_c);
            u = t6_unit_of(ud, b);
            if (!u || !sh_kit_unit_up(u)) return;
        } else {
            ud->u.skadi2.seaborn_respawn_at = b->time + 1.0;
        }
    }

    /* 0.5s Bard / Tide / Inspire pulse */
    ud->u.skadi2.pulse_acc += dt;
    if (ud->u.skadi2.pulse_acc + 1e-9 >= 0.5) {
        ud->u.skadi2.pulse_acc -= 0.5;
        ud->u.skadi2.pulse_n++;
        /* Immune to inspire: strip any inspire buff on self */
        sh_kit_remove_buff_tag(b, u->slot, "inspire");
        sh_kit_remove_buff_tag(b, u->slot, "inspire:def");

        bool on = sh_kit_skill_active(ud->rt, u->slot);
        const ShUnitStats *us = sh_unit_stats_fast(b, u);
        bool has_sea = skadi2_seaborn_live(b, ud);

        /* Collect covered allies (self range U seaborn range, excluding seaborn) */
        int32_t cov[SH_MAX_ALLIES];
        int32_t cov_n = 0;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t aslot = b->ally_slots[i];
            if (has_sea && aslot == ud->u.skadi2.seaborn_slot) continue;
            const ShUnit *a = &b->units[aslot];
            if (!sh_kit_unit_up(a) || a->kind == SH_KIND_DEVICE) continue;
            if (skadi2_in_cover(b, u, ud, a)) cov[cov_n++] = aslot;
        }

        /* Module flat reduction aura while skill active */
        if (on && ud->p[12] > 0.0) {
            ShKitBuffSpec rb;
            memset(&rb, 0, sizeof(rb));
            rb.damage_reduction = t6_clamp(ud->p[12] / 1000.0, 0.0, 0.9);
            rb.reduction_group = sh_key_hash("skadi2:reduction");
            rb.refresh = SH_REFRESH_REPLACE;
            for (int32_t i = 0; i < cov_n; i++) {
                sh_kit_add_timed_buff(b, cov[i], u->slot, "skadi2:reduction", 0.75, &rb);
            }
        }

        if (on && ud->is_default_skill) {
            /* S3 Tide replaces bard regen */
            for (int32_t i = 0; i < b->ally_count; i++) {
                sh_kit_remove_buff_tag(b, b->ally_slots[i], "skadi2:bard");
            }
            double insp_atk = us->atk * ud->p[2]; /* bb.atk */
            for (int32_t i = 0; i < cov_n; i++) {
                if (cov[i] != u->slot && insp_atk > 0.0) {
                    sh_kit_inspire_stat(b, cov[i], u->slot, SH_INSPIRE_ATK, insp_atk, 0.75);
                }
            }
            if ((ud->u.skadi2.pulse_n % 2) == 0) {
                double dmg = us->atk * ud->p[4]; /* bb.atk_scale */
                if (dmg > 0.0) {
                    int32_t foes[SH_MAX_ENEMIES];
                    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
                    for (int32_t i = 0; i < fn; i++) {
                        ShKitDmgOpts o;
                        sh_kit_dmg_opts_default(&o, SH_DMG_TRUE, 0.0);
                        o.flat_amount = dmg;
                        o.is_skill = true;
                        sh_kit_deal_damage(b, u->slot, foes[i], &o);
                    }
                    if (has_sea) {
                        int32_t sfoes[SH_MAX_ENEMIES];
                        int32_t sfn = sh_kit_enemies_in_range(b, ud->u.skadi2.seaborn_slot, NULL, 0,
                                                              true, false, false, sfoes, SH_MAX_ENEMIES);
                        for (int32_t i = 0; i < sfn; i++) {
                            ShKitDmgOpts o;
                            sh_kit_dmg_opts_default(&o, SH_DMG_TRUE, 0.0);
                            o.flat_amount = dmg;
                            o.is_skill = true;
                            sh_kit_deal_damage(b, u->slot, sfoes[i], &o);
                        }
                    }
                }
                double loss = us->max_hp * ud->p[5]; /* bb.hp_ratio */
                if (loss > 0.0 && u->alive) {
                    sh_deal_hp_lose(b, u->slot, u->slot, loss);
                }
            }
        } else {
            if (on && ud->skill_choice == 2) {
                double va = us->atk * ud->p[2], vd = us->def * ud->p[3];
                for (int32_t i = 0; i < cov_n; i++) {
                    if (cov[i] == u->slot) continue;
                    if (va > 0.0) sh_kit_inspire_stat(b, cov[i], u->slot, SH_INSPIRE_ATK, va, 0.75);
                    if (vd > 0.0) sh_kit_inspire_stat(b, cov[i], u->slot, SH_INSPIRE_DEF, vd, 0.75);
                }
            }
            double reg_v = us->atk * (on ? ud->p[1] : ud->p[0]);
            if (reg_v > 0.0) {
                ShKitBuffSpec bb_reg;
                memset(&bb_reg, 0, sizeof(bb_reg));
                bb_reg.hp_regen = reg_v;
                bb_reg.refresh = SH_REFRESH_REPLACE;
                for (int32_t i = 0; i < cov_n; i++) {
                    sh_kit_add_timed_buff(b, cov[i], u->slot, "skadi2:bard", 0.75, &bb_reg);
                }
            }
        }

        /* Talent 2: Predator Instinct */
        int32_t ops_cov = 0, ops_own = 0;
        bool has_abyssal = false;
        for (int32_t i = 0; i < cov_n; i++) {
            int32_t aslot = cov[i];
            if (aslot == u->slot || b->units[aslot].kind != SH_KIND_OP) continue;
            ops_cov++;
            if (t6_is_abyssal(ud->rt, aslot)) has_abyssal = true;
            if (t6_ally_in_unit_range(b, u, &b->units[aslot])) ops_own++;
        }
        double a_val = has_abyssal ? ud->p[9] : (ops_cov > 0 ? ud->p[8] : 0.0);
        if (ops_own >= ud->ip[0]) a_val += ud->p[11];
        double d_val = ops_cov > 0 ? ud->p[10] : 0.0;
        if (a_val > 0.0 || d_val > 0.0) {
            ShKitBuffSpec pb;
            memset(&pb, 0, sizeof(pb));
            pb.atk_pct = a_val;
            pb.def_pct = d_val;
            pb.refresh = SH_REFRESH_REPLACE;
            sh_kit_add_timed_buff(b, u->slot, u->slot, "skadi2:predator", 0.75, &pb);
        }
    }
}

static void skadi2_on_hp_dmg(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u) || !ctx || ud->skill_choice != 1) return;
    if (!sh_kit_skill_active(ud->rt, u->slot) || !(ud->u.skadi2.transfer_share > 0.0)) return;
    if (!t6_valid_slot(b, ctx->target_slot) || ctx->target_slot == u->slot) return;
    const ShUnit *t = &b->units[ctx->target_slot];
    if (t->side != SH_SIDE_ALLY || t->kind == SH_KIND_DEVICE || !(ctx->amount > 0.0)) return;
    if (!skadi2_in_cover(b, u, ud, t)) return;
    double moved = ctx->amount * ud->u.skadi2.transfer_share;
    ctx->amount -= moved;
    if (moved > 0.0 && u->alive) {
        sh_deal_hp_lose(b, ctx->source_slot, u->slot, moved);
    }
}

static void skadi2_on_deploy(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u) || !ctx || !(ud->p[13] > 0.0)) return;
    if (!t6_valid_slot(b, ctx->unit_slot) || ctx->unit_slot == u->slot) return;
    const ShUnit *dep = &b->units[ctx->unit_slot];
    if (dep->side != SH_SIDE_ALLY || dep->kind != SH_KIND_OP) return;
    if (skadi2_in_cover(b, u, ud, dep)) {
        sh_kit_grant_sp(ud->rt, u->slot, ud->p[13], SH_SP_REASON_GRANT);
    }
}

static bool kit_skadi2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T6UnitData *ud = t6_alloc_unit(ctx);
    if (!ud) return false;
    ud->skill_choice = t6_skill_choice(ctx, "skchr_skadi2_1", "skchr_skadi2_2", "skchr_skadi2_3", 3);
    ud->is_default_skill = (ud->skill_choice == 3);

    if (ctx->st) ctx->st->flags |= SH_KIT_ST_FLAG_NO_INSPIRE;
    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.no_attack = true;
    }

    ud->p[0]  = sh_kit_trait_bb(u, "attack@atk_to_hp_recovery_ratio", 0.10);
    ud->p[1]  = sh_kit_bb_lookup(ctx->skill_bb, "attack@atk_to_hp_recovery_ratio", ud->p[0]);
    ud->p[2]  = sh_kit_bb_lookup(ctx->skill_bb, "atk", ud->skill_choice == 3 ? 1.10 : 0.60);
    ud->p[3]  = sh_kit_bb_lookup(ctx->skill_bb, "def", 0.60);
    ud->p[4]  = sh_kit_bb_lookup(ctx->skill_bb, "atk_scale", 0.70);
    ud->p[5]  = sh_kit_bb_lookup(ctx->skill_bb, "hp_ratio", 0.05);
    ud->p[6]  = t6_clamp(sh_kit_bb_lookup(ctx->skill_bb, "damage_resistance", 0.50), 0.0, 1.0);
    ud->p[7]  = 30.0; /* Seaborn duration */
    ud->p[8]  = sh_kit_talent_bb(u, 1, "skadi2_t_2[atk][1].atk", 0.08);
    ud->p[9]  = sh_kit_talent_bb(u, 1, "skadi2_t_2[atk][2].atk", 0.18);
    ud->p[10] = sh_kit_talent_bb(u, 1, "skadi2_e_003_t_2[def].def", 0.0);
    ud->p[11] = sh_kit_module_bb(u, "atk", 0.0);
    ud->ip[0] = (int32_t)floor(sh_kit_module_bb(u, "cnt", 99.0));
    ud->p[12] = -sh_kit_module_bb(u, "damage_resistance", 0.0);
    ud->p[13] = sh_kit_talent_bb(u, 1, "sp", 0.0);

    ud->u.skadi2.seaborn_slot = -1;
    ud->u.skadi2.seaborn_id = -1;
    ud->u.skadi2.transfer_share = ud->p[6];

    if (ud->skill_choice == 1) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.hp_pct = sh_kit_bb_lookup(ctx->skill_bb, "max_hp", 1.2);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
                                    sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 30.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 15.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "duration", 30.0),
                                    &sb, skadi2_s1_on_start, NULL, NULL, ud);
    } else if (ud->skill_choice == 2) {
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
                                  sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 54.0),
                                  sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 25.0),
                                  0.0, NULL, NULL, NULL, NULL, ud);
    } else {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 35.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 25.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "duration", 20.0),
                                    NULL, NULL, NULL, NULL, ud);
    }

    t6_hook_on(ctx->rt, u->slot, SH_HOOK_TICK, skadi2_on_tick, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_HP_DAMAGE, skadi2_on_hp_dmg, ud, -2000);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_DEPLOY, skadi2_on_deploy, ud, 0);
    return true;
}

/* =========================================================================
 * 05. Passenger (chess_char_6_05_a / char_472_pasngr)
 *     S1: Instant chain bounce with enhanced scale & sluggish;
 *     S2: Duration ATK+, BAT*0.7, range+1, 5-target chain bounce;
 *     S3: 2-charge 13-tile diamond storm zone (4s, 0.5s strikes, 4-bounce);
 *     T1: Mechanism Analysis (HP>=80% -> 3s mark -> damage amp);
 *     T2: Lone Pawn (no enemy in N4 -> ATK+ & SP/s+).
 * ========================================================================= */

static void pasngr_chain_strike(ShBattle *b, int32_t src_slot, int32_t primary_slot,
                                double atk_scale, int32_t max_t, double falloff,
                                double sluggish_dur, bool is_skill) {
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, atk_scale);
    o.is_attack = true;
    o.is_skill = is_skill;
    o.is_chain = true;
    sh_kit_deal_chain(b, src_slot, primary_slot, &o, max_t,
                      1.0 - falloff, SH_CHAIN_RADIUS, sluggish_dur, true, NULL, NULL);
}

static void pasngr_s1_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                                bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, &tgt) > 0) {
        pasngr_chain_strike(b, u->slot, tgt, ud->p[0], ud->ip[0], ud->p[1], ud->p[2], true);
    }
}

static void pasngr_s2_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk; (void)b; (void)u;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (ud) ud->u.pasngr.chain_max_targets = ud->ip[1];
}

static void pasngr_s2_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                             ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)b; (void)u; (void)reason;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (ud) ud->u.pasngr.chain_max_targets = 4;
}

static void pasngr_s3_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, T6_GRID_X_3, 25, SH_SORT_HIGHEST_HP, 1, true, false, &tgt) <= 0) {
        return;
    }
    const ShUnit *e = &b->units[tgt];
    ud->u.pasngr.storm_on = true;
    ud->u.pasngr.storm_cx = sh_js_round_i32(e->x);
    ud->u.pasngr.storm_cy = sh_js_round_i32(e->y);
    double dur = ud->p[3];
    double iv = ud->p[4];
    ud->u.pasngr.storm_iv = iv;
    ud->u.pasngr.storm_scale = ud->p[5];
    ud->u.pasngr.storm_left = (int32_t)sh_js_round_i32(dur / iv);
    if (ud->u.pasngr.storm_left < 1) ud->u.pasngr.storm_left = 1;
    ud->u.pasngr.storm_acc = iv; /* immediate first strike on next tick */
    ud->u.pasngr.storm_seq = u->deploy_seq;
}

static void pasngr_on_tick(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u)) {
        if (ud) ud->u.pasngr.storm_on = false;
        return;
    }
    double dt = (ctx && ctx->dt > 0.0) ? ctx->dt : SH_TICK;

    /* S3 Storm Zone */
    if (ud->u.pasngr.storm_on) {
        if (u->deploy_seq != ud->u.pasngr.storm_seq || ud->u.pasngr.storm_left <= 0) {
            ud->u.pasngr.storm_on = false;
        } else {
            ud->u.pasngr.storm_acc += dt;
            if (ud->u.pasngr.storm_acc + 1e-9 >= ud->u.pasngr.storm_iv) {
                ud->u.pasngr.storm_acc -= ud->u.pasngr.storm_iv;
                ud->u.pasngr.storm_left--;
                int32_t zkeys[32];
                int32_t zn = sh_absolute_range_keys(T6_STORM_GRID, 13,
                                                    ud->u.pasngr.storm_cy, ud->u.pasngr.storm_cx,
                                                    SH_DIR_RIGHT, 0, zkeys, 32);
                uint64_t zbits[(SH_TILES + 63) / 64];
                memset(zbits, 0, sizeof(zbits));
                for (int32_t i = 0; i < zn; i++) {
                    int32_t k = zkeys[i];
                    if (k >= 0 && k < SH_TILES) zbits[k >> 6] |= (UINT64_C(1) << (k & 63));
                }
                int32_t zone[SH_MAX_ENEMIES];
                int32_t cnt = 0;
                for (int32_t i = 0; i < b->enemy_count; i++) {
                    int32_t eslot = b->enemy_slots[i];
                    const ShUnit *e = &b->units[eslot];
                    if (!sh_kit_can_target_enemy(b, u, e, true, false, false)) continue;
                    if (t6_unit_in_bits(e, zbits)) zone[cnt++] = eslot;
                }
                if (cnt > 0) {
                    int32_t pick = sh_kit_pick_random_target(b, zone, cnt);
                    if (pick >= 0) {
                        pasngr_chain_strike(b, u->slot, pick, ud->u.pasngr.storm_scale,
                                            ud->ip[2], ud->p[6], ud->p[7], true);
                    }
                }
                if (ud->u.pasngr.storm_left <= 0) ud->u.pasngr.storm_on = false;
            }
        }
    }

    /* Chain Caster trait bounce on native attacks */
    if (u->stat_attacks > ud->last_attacks) {
        int32_t da = u->stat_attacks - ud->last_attacks;
        ud->last_attacks = u->stat_attacks;
        for (int32_t a = 0; a < da; a++) {
            int32_t tgt = -1;
            if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, &tgt) > 0) {
                /* Apply bounces 2..max_targets (primary already hit by native attack) */
                int32_t max_t = ud->u.pasngr.chain_max_targets;
                double falloff = ud->u.pasngr.chain_falloff;
                double slug = ud->u.pasngr.chain_sluggish;
                if (slug > 0.0 && b->units[tgt].alive) {
                    sh_kit_apply_status(b, tgt, u->slot, SH_STATUS_SLUGGISH, slug, 0.0);
                }
                if (max_t > 1) {
                    int32_t visited[16];
                    int32_t vcnt = 0;
                    visited[vcnt++] = tgt;
                    int32_t prev = tgt;
                    double scale = 1.0;
                    for (int32_t bounce = 1; bounce < max_t && vcnt < 16; bounce++) {
                        scale *= (1.0 - falloff);
                        const ShUnit *pu = &b->units[prev];
                        int32_t next_s = -1;
                        double bd = INFINITY;
                        for (int32_t i = 0; i < b->enemy_count; i++) {
                            int32_t eslot = b->enemy_slots[i];
                            const ShUnit *cand = &b->units[eslot];
                            if (!sh_kit_can_target_enemy(b, u, cand, true, false, false)) continue;
                            bool seen = false;
                            for (int32_t j = 0; j < vcnt; j++) if (visited[j] == eslot) { seen = true; break; }
                            if (seen) continue;
                            double d = sh_body_dist(cand, pu->x, pu->y);
                            if (d <= SH_CHAIN_RADIUS + 1e-9 && d < bd - 1e-9) {
                                bd = d;
                                next_s = eslot;
                            }
                        }
                        if (next_s < 0) break;
                        visited[vcnt++] = next_s;
                        ShKitDmgOpts co;
                        sh_kit_dmg_opts_default(&co, SH_DMG_ARTS, scale);
                        co.is_attack = true;
                        co.is_chain = true;
                        sh_kit_deal_damage(b, u->slot, next_s, &co);
                        if (slug > 0.0 && b->units[next_s].alive) {
                            sh_kit_apply_status(b, next_s, u->slot, SH_STATUS_SLUGGISH, slug, 0.0);
                        }
                        prev = next_s;
                    }
                }
            }
        }
    }

    /* Talent 2: Lone Pawn aura (0.25s) */
    ud->u.pasngr.lone_acc += dt;
    if (ud->u.pasngr.lone_acc + 1e-9 >= 0.25) {
        ud->u.pasngr.lone_acc = 0.0;
        int32_t near_foes[8];
        int32_t nn = sh_kit_enemies_in_range(b, u->slot, T6_GRID_N4, 4, true, false, true, near_foes, 8);
        if (nn == 0 && (ud->p[11] != 0.0 || ud->p[12] != 0.0)) {
            ShKitBuffSpec lb;
            memset(&lb, 0, sizeof(lb));
            lb.atk_pct = ud->p[11];
            lb.sp_recovery_flat = ud->p[12];
            lb.refresh = SH_REFRESH_REPLACE;
            sh_kit_add_timed_buff(b, u->slot, u->slot, "pasngr:lone", 0.4, &lb);
        }
    }
}

static void pasngr_on_hit(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !ctx || ctx->source_slot != u->slot || !t6_valid_slot(b, ctx->target_slot)) return;
    ShUnit *t = &b->units[ctx->target_slot];
    if (t->side != SH_SIDE_ENEMY) return;
    const ShUnitStats *ts = sh_unit_stats_fast(b, t);
    double hr = ts->max_hp > 0.0 ? (t->hp / ts->max_hp) : 0.0;
    if (hr >= ud->p[8] - 1e-9) {
        ShKitBuffSpec mb;
        memset(&mb, 0, sizeof(mb));
        mb.refresh = SH_REFRESH_REPLACE;
        sh_kit_add_timed_buff(b, ctx->target_slot, u->slot, "pasngr:enhance", ud->p[10], &mb);
    }
    if (sh_kit_has_buff(b, ctx->target_slot, "pasngr:enhance") && ud->p[9] > 1.0) {
        ctx->mul *= ud->p[9];
    }
}

static bool kit_pasngr(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T6UnitData *ud = t6_alloc_unit(ctx);
    if (!ud) return false;
    ud->skill_choice = t6_skill_choice(ctx, "skchr_pasngr_1", "skchr_pasngr_2", "skchr_pasngr_3", 3);
    ud->is_default_skill = (ud->skill_choice == 3);

    double tr_falloff = 0.15;
    double tr_s3_scale = sh_kit_trait_bb(u, "skill@chain.atk_scale", -1.0);
    if (tr_s3_scale >= 0.0) tr_falloff = 1.0 - tr_s3_scale;
    double tr_s1_scale = sh_kit_trait_bb(u, "skill@pasngr_s_1.chain.atk_scale", -1.0);

    ud->p[0]  = sh_kit_bb_lookup(ctx->skill_bb, "atk_scale", 2.0);
    ud->ip[0] = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "max_target", 4.0));
    ud->p[1]  = tr_s1_scale >= 0.0 ? (1.0 - tr_s1_scale) : tr_falloff;
    ud->p[2]  = sh_kit_bb_lookup(ctx->skill_bb, "sluggish", 0.5);
    ud->ip[1] = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "attack@max_target", 5.0));
    ud->p[3]  = t6_dur(ctx->skill_bb, 4.0);
    ud->p[4]  = fmax(0.1, sh_kit_bb_lookup(ctx->skill_bb, "interval", 0.5));
    ud->p[5]  = sh_kit_bb_lookup(ctx->skill_bb, "atk_scale", 1.5);
    ud->ip[2] = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "chain.max_target", 4.0));
    ud->p[6]  = tr_falloff;
    ud->p[7]  = sh_kit_trait_bb(u, "skill@sluggish", sh_kit_bb_lookup(ctx->skill_bb, "sluggish", 0.5));

    ud->p[8]  = sh_kit_talent_bb(u, 0, "hp_ratio", 0.8);
    ud->p[9]  = sh_kit_talent_bb(u, 0, "damage_scale", 1.18);
    ud->p[10] = sh_kit_talent_bb(u, 0, "duration", 3.0);
    ud->p[11] = sh_kit_talent_bb(u, 1, "atk", 0.14);
    ud->p[12] = sh_kit_talent_bb(u, 1, "sp_recovery_per_sec", 0.3);

    ud->u.pasngr.chain_max_targets = 4;
    ud->u.pasngr.chain_falloff = tr_falloff;
    ud->u.pasngr.chain_sluggish = 0.5;
    ud->last_attacks = u->stat_attacks;

    if (ud->skill_choice == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                   sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 6.0),
                                   sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 0.0),
                                   true, NULL, pasngr_s1_on_attack, ud);
    } else if (ud->skill_choice == 2) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb_lookup(ctx->skill_bb, "atk", 0.55);
        sb.bat_pct = t6_bat_of(sh_kit_bb_lookup(ctx->skill_bb, "base_attack_time", -0.3), t6_unit_bat(b, u), true);
        sb.range_extend = sh_kit_bb_lookup(ctx->skill_bb, "ability_range_forward_extend", 1.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 25.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 15.0),
                                    t6_dur(ctx->skill_bb, 25.0),
                                    &sb, pasngr_s2_on_start, pasngr_s2_on_end, NULL, ud);
    } else {
        ShSkillRuntime *sk = sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_CUSTOM_RANGE, SH_SP_TIME,
                                   sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 30.0),
                                   sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 20.0),
                                   2, false, pasngr_s3_on_start, NULL, NULL, ud);
        t6_set_trig_range(sk, T6_GRID_X_3, 25);
    }

    t6_hook_on(ctx->rt, u->slot, SH_HOOK_TICK, pasngr_on_tick, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_HIT, pasngr_on_hit, ud, 0);
    return true;
}

/* =========================================================================
 * 06. Pepe (chess_char_6_06_a / char_4058_pepe)
 *     S1: Instant splash hit; auto-cleanses + casts when under abnormal status;
 *     S2: Duration ATK/ASPD+ + permanent rage ASPD stacks + random target;
 *     S3: Duration ATK+/BAT+ + per-attack tremor ATK & splash radius stacks + stun;
 *     T1: Legacy SP refund on skill end (per kill during skill, capped);
 *     T2: Lotus aura (+ATK% to Guard/melee warrior ops);
 *     Module: >=cnt enemies in splash -> ATK * atk_scale_e.
 * ========================================================================= */

static void pepe_past_sp(T6UnitData *ud, ShUnit *u) {
    double gain = (double)ud->u.pepe.kills * ud->p[7];
    if (ud->p[8] > 0.0 && gain > ud->p[8]) gain = ud->p[8];
    ud->u.pepe.kills = 0;
    if (gain > 0.0 && u->alive) {
        sh_kit_grant_sp(ud->rt, u->slot, gain, SH_SP_REASON_GRANT);
    }
}

static void pepe_s1_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                              bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, &tgt) > 0) {
        double tx = b->units[tgt].x, ty = b->units[tgt].y;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, ud->p[0]);
        o.is_attack = true;
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, tgt, &o);
        double smul = (u->ally_idx >= 0 && b->ally_ranges && b->ally_ranges[u->ally_idx].profile.splash_mul > 0.0)
                      ? b->ally_ranges[u->ally_idx].profile.splash_mul : 0.5;
        double srad = (u->ally_idx >= 0 && b->ally_ranges && b->ally_ranges[u->ally_idx].profile.splash_radius > 0.0)
                      ? b->ally_ranges[u->ally_idx].profile.splash_radius : 1.0;
        int32_t foes[SH_MAX_ENEMIES];
        int32_t fn = sh_kit_enemies_in_radius(b, u->slot, tx, ty, srad, false, true, false, foes, SH_MAX_ENEMIES);
        o.atk_scale = ud->p[0] * smul;
        o.is_splash = true;
        for (int32_t i = 0; i < fn; i++) {
            if (foes[i] != tgt && b->units[foes[i]].alive) sh_kit_deal_damage(b, u->slot, foes[i], &o);
        }
    }
}

static void pepe_s2_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    t6_save_range(ud, b, u);
    t6_set_range(b, u, T6_GRID_2_5, 7);
    ud->u.pepe.kills = 0;
    int32_t n = ud->u.pepe.rage_stacks;
    if (n > 0 && ud->p[1] > 0.0) {
        ShKitBuffSpec rb;
        memset(&rb, 0, sizeof(rb));
        rb.aspd = ud->p[1] * (double)n;
        rb.duration = INFINITY;
        sh_kit_add_buff(b, u->slot, u->slot, "pepe:rage", &rb);
    }
    if (ud->u.pepe.rage_stacks < ud->ip[0]) ud->u.pepe.rage_stacks++;
}

static void pepe_s2_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                           ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    t6_restore_range(ud, b, u);
    sh_kit_remove_buff_tag(b, u->slot, "pepe:rage");
    pepe_past_sp(ud, u);
}

static void pepe_s3_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    ud->u.pepe.tremor_stacks = 0;
    ud->u.pepe.kills = 0;
    ud->u.pepe.r0 = (u->ally_idx >= 0 && b->ally_ranges && b->ally_ranges[u->ally_idx].profile.splash_radius > 0.0)
                    ? b->ally_ranges[u->ally_idx].profile.splash_radius : 1.0;
    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.splash_radius = ud->u.pepe.r0;
    }
}

static void pepe_s3_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                              bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    if (ud->u.pepe.tremor_stacks < ud->ip[1]) {
        ud->u.pepe.tremor_stacks++;
        ShKitBuffSpec tb;
        memset(&tb, 0, sizeof(tb));
        tb.atk_pct = ud->p[2] * (double)ud->u.pepe.tremor_stacks;
        tb.duration = INFINITY;
        sh_kit_add_buff(b, u->slot, u->slot, "pepe:tremor", &tb);
        double nr = ud->u.pepe.r0 + ud->p[3] * (double)ud->u.pepe.tremor_stacks;
        if (u->ally_idx >= 0 && b->ally_ranges) {
            b->ally_ranges[u->ally_idx].profile.splash_radius = nr;
        }
    }
    /* Apply main + splash stun on attacked target area */
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, &tgt) > 0) {
        double rad = (u->ally_idx >= 0 && b->ally_ranges) ? b->ally_ranges[u->ally_idx].profile.splash_radius : 1.0;
        if (ud->p[5] > 0.0 && b->units[tgt].alive) {
            sh_kit_apply_status(b, tgt, u->slot, SH_STATUS_STUN, ud->p[5], 0.0);
        }
        if (ud->p[4] > 0.0) {
            int32_t foes[SH_MAX_ENEMIES];
            int32_t fn = sh_kit_enemies_in_radius(b, u->slot, b->units[tgt].x, b->units[tgt].y,
                                                  rad, false, true, false, foes, SH_MAX_ENEMIES);
            for (int32_t i = 0; i < fn; i++) {
                if (foes[i] != tgt && b->units[foes[i]].alive) {
                    sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_STUN, ud->p[4], 0.0);
                }
            }
        }
    }
}

static void pepe_s3_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                           ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    sh_kit_remove_buff_tag(b, u->slot, "pepe:tremor");
    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.splash_radius = ud->u.pepe.r0;
    }
    pepe_past_sp(ud, u);
}

static void pepe_on_tick(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u)) return;
    double dt = (ctx && ctx->dt > 0.0) ? ctx->dt : SH_TICK;

    /* Native kill tracking for Talent 1 during active skill */
    if (u->stat_kills > ud->last_kills) {
        int32_t dk = u->stat_kills - ud->last_kills;
        ud->last_kills = u->stat_kills;
        if (sh_kit_skill_active(ud->rt, u->slot)) ud->u.pepe.kills += dk;
    }

    /* S1: castable under abnormal status -> cleanse + activate */
    if (ud->skill_choice == 1) {
        ShSkillRuntime *sk = sh_kit_skill_rt(ud->rt, u->slot);
        if (sk && !sk->active && sk->charges >= 1 && sh_kit_has_abnormal(b, u)) {
            sh_kit_cleanse_abnormal(b, u->slot);
            sh_skill_rt_cast(sk, b, u);
        }
    }

    /* Talent 2: Lotus aura (+ATK% to Guard/melee ops) */
    if (ud->p[9] != 0.0) {
        ud->u.pepe.lotus_acc += dt;
        if (ud->u.pepe.lotus_acc + 1e-9 >= 0.5) {
            ud->u.pepe.lotus_acc = 0.0;
            ShKitBuffSpec lb;
            memset(&lb, 0, sizeof(lb));
            lb.atk_pct = ud->p[9];
            lb.refresh = SH_REFRESH_REPLACE;
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t aslot = b->ally_slots[i];
                const ShUnit *a = &b->units[aslot];
                if (!sh_kit_unit_up(a) || a->kind != SH_KIND_OP) continue;
                ShSubProf sp = ud->rt->states[aslot].subprof;
                const ShAttackProfile *ap = sh_unit_profile_ro(b, a);
                bool is_guard = (aslot == u->slot) ||
                    (sp == SH_SUBPROF_MUSHA || sp == SH_SUBPROF_REAPER) ||
                    (a->ground && ap && !ap->is_heal && !ap->ranged);
                if (is_guard) {
                    sh_kit_add_timed_buff(b, aslot, u->slot, "pepe:lotus", 0.75, &lb);
                }
            }
        }
    }
}

static void pepe_on_hit(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !ctx || ctx->source_slot != u->slot || !t6_valid_slot(b, ctx->target_slot)) return;
    if (ud->p[10] > 1.0 && ud->ip[2] > 0) {
        double rad = (u->ally_idx >= 0 && b->ally_ranges && b->ally_ranges[u->ally_idx].profile.splash_radius > 0.0)
                     ? b->ally_ranges[u->ally_idx].profile.splash_radius : 1.0;
        const ShUnit *t = &b->units[ctx->target_slot];
        int32_t foes[SH_MAX_ENEMIES];
        int32_t fn = sh_kit_enemies_in_radius(b, u->slot, t->x, t->y, rad, false, true, false, foes, SH_MAX_ENEMIES);
        if (fn >= ud->ip[2]) ctx->amount *= ud->p[10];
    }
}

static bool kit_pepe(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T6UnitData *ud = t6_alloc_unit(ctx);
    if (!ud) return false;
    ud->skill_choice = t6_skill_choice(ctx, "skchr_pepe_1", "skchr_pepe_2", "skchr_pepe_3", 3);
    ud->is_default_skill = (ud->skill_choice == 3);

    ud->p[0]  = sh_kit_bb_lookup(ctx->skill_bb, "atk_scale", 2.5);
    ud->p[1]  = sh_kit_bb_lookup(ctx->skill_bb, "attack_speed_extra", 20.0);
    ud->ip[0] = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "max_stack_cnt", 2.0));
    ud->p[2]  = sh_kit_bb_lookup(ctx->skill_bb, "attack@atk", 0.35);
    ud->ip[1] = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "attack@max_stack_cnt", 4.0));
    ud->p[3]  = sh_kit_bb_lookup(ctx->skill_bb, "attack@ability_range_forward_extend", 0.25);
    ud->p[4]  = sh_kit_bb_lookup(ctx->skill_bb, "attack@stun", 0.5);
    ud->p[5]  = sh_kit_bb_lookup(ctx->skill_bb, "attack@stun_main", 1.5);
    ud->p[7]  = sh_kit_talent_bb(u, 0, "sp", 4.0);
    ud->p[8]  = sh_kit_talent_bb(u, 0, "max_sp", 24.0);
    ud->p[9]  = sh_kit_talent_bb(u, 1, "atk", 0.16);
    ud->p[10] = sh_kit_trait_bb(u, "atk_scale_e", 1.0);
    ud->ip[2] = (int32_t)floor(sh_kit_trait_bb(u, "cnt", 3.0));
    ud->last_kills = u->stat_kills;

    if (ud->skill_choice == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                   sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 6.0),
                                   sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 0.0),
                                   true, NULL, pepe_s1_on_attack, ud);
    } else if (ud->skill_choice == 2) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb_lookup(ctx->skill_bb, "atk", 1.0);
        sb.aspd = sh_kit_bb_lookup(ctx->skill_bb, "attack_speed", 40.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 25.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 15.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "duration", 20.0),
                                    &sb, pepe_s2_on_start, pepe_s2_on_end, NULL, ud);
    } else {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb_lookup(ctx->skill_bb, "atk", 1.2);
        sb.bat_pct = t6_bat_of(sh_kit_bb_lookup(ctx->skill_bb, "base_attack_time", 0.2), t6_unit_bat(b, u), false);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(
            ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 35.0),
            sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 25.0),
            sh_kit_bb_lookup(ctx->skill_bb, "duration", 25.0),
            &sb, pepe_s3_on_start, pepe_s3_on_end, NULL, ud);
        if (sk) sk->on_attack = pepe_s3_on_attack;
    }

    t6_hook_on(ctx->rt, u->slot, SH_HOOK_TICK, pepe_on_tick, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_HIT, pepe_on_hit, ud, 0);
    return true;
}

/* =========================================================================
 * 07. Vina Victoria / Siege2 (chess_char_6_07_a / char_1019_siege2)
 *     S1: Next attack deals True AoE on N4 ground enemies;
 *     S2: Toggle ATK+/2 targets/range+1 + passive >=2 allies in 3x3 -> SP/s+;
 *     S3: Duration True dmg + spawns Golden Vows on free melee tiles in 3x3;
 *     T1: Sigh of Kings (3x3 phys DR aura + self ATK% per ally in 3x3);
 *     T2: Unbound Edge (first hit on each enemy -> Tremble);
 *     Modules: unblocked ASPD+, blocked Fragile, Tremble dmg mul.
 * ========================================================================= */

static bool siege2_is_mine(const ShBattle *b, int32_t owner_slot, int32_t slot) {
    if (slot == owner_slot) return true;
    if (!t6_valid_slot(b, slot)) return false;
    return b->units[slot].kind == SH_KIND_TOKEN && b->units[slot].owner_slot == owner_slot;
}

static void siege2_s1_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                                bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_TRUE, ud->p[0]);
    o.is_skill = true;
    sh_kit_deal_in_range(b, u->slot, SH_KIT_GRID_X5, 5, &o, false, true, 0, NULL);
}

static void siege2_s3_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    t6_save_profile(ud, b, u);
    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.dmg_type = SH_DMG_TRUE;
        b->ally_ranges[u->ally_idx].profile.max_targets = ud->ip[0];
    }
    int32_t uslot = ud->slot;
    ShDir udir = (ShDir)u->dir;
    int32_t rs[12], cs[12];
    int32_t fn = t6_free_tiles_in_grid(b, u, SH_KIT_GRID_NINE, 9, false, false, rs, cs, 12);
    ud->u.siege2.vlion_cnt = 0;
    for (int32_t i = 0; i < fn && ud->u.siege2.vlion_cnt < 12; i++) {
        ShTokenSpec sp;
        if (!sh_token_spec_from_official_id(&sp, "token_10040_siege2_vlion")) {
            sh_token_spec_init(&sp, SH_TOK_SUMMON_MELEE);
        }
        sp.uncapped_deploy = true;
        sp.life_sec = sk ? sk->time_left : 25.0;
        sp.profile.dmg_type = SH_DMG_TRUE;
        int32_t lslot = sh_kit_spawn_token(ud->rt, uslot, "token_10040_siege2_vlion",
                                           rs[i], cs[i], udir, &sp);
        if (lslot >= 0) {
            ud->u.siege2.vlions[ud->u.siege2.vlion_cnt++] = lslot;
        }
    }
}

static void siege2_s3_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                             ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    t6_restore_profile(ud, b, u);
    sh_unit_refresh_range(b, u);
    for (int32_t i = 0; i < ud->u.siege2.vlion_cnt; i++) {
        int32_t ls = ud->u.siege2.vlions[i];
        if (t6_valid_slot(b, ls) && b->units[ls].alive) {
            sh_token_retreat(&ud->rt->tokens, b, ls, true);
        }
    }
    ud->u.siege2.vlion_cnt = 0;
}

static void siege2_on_tick(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u)) return;
    double dt = (ctx && ctx->dt > 0.0) ? ctx->dt : SH_TICK;

    /* S3: enemies blocked by allies inside the 3x3 talent area become targetable */
    if (ud->is_default_skill && u->ally_idx >= 0 && b->ally_ranges && sh_kit_skill_active(ud->rt, u->slot)) {
        sh_unit_refresh_range(b, u);
        ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
        int32_t allies3[SH_MAX_ALLIES];
        int32_t an3 = sh_kit_allies_in_range(b, u->slot, SH_KIT_GRID_NINE, 9, false, false, allies3, SH_MAX_ALLIES);
        for (int32_t i = 0; i < an3; i++) {
            const ShUnit *a = &b->units[allies3[i]];
            if (a->ally_idx < 0) continue;
            const ShAllyRange *aar = &b->ally_ranges[a->ally_idx];
            for (int32_t j = 0; j < a->blocking_count; j++) {
                int32_t es = aar->blocking[j];
                if (!t6_valid_slot(b, es)) continue;
                const ShUnit *e = &b->units[es];
                if (!e->alive || e->hidden) continue;
                int32_t er = sh_js_round_i32(e->y), ec = sh_js_round_i32(e->x);
                if (!sh_grid_in_bounds(er, ec)) continue;
                int32_t k = er * SH_COLS + ec;
                if (!(ar->range_key_bits[k >> 6] & (UINT64_C(1) << (k & 63)))) {
                    ar->range_key_bits[k >> 6] |= (UINT64_C(1) << (k & 63));
                    if (ar->range_key_count < SH_MAX_RANGE_CELLS) {
                        ar->range_keys[ar->range_key_count++] = (uint16_t)k;
                    }
                }
            }
        }
    }

    ud->u.siege2.aura_acc += dt;
    if (ud->u.siege2.aura_acc + 1e-9 >= 0.25) {
        ud->u.siege2.aura_acc = 0.0;
        int32_t allies[SH_MAX_ALLIES];
        int32_t an = sh_kit_allies_in_range(b, u->slot, SH_KIT_GRID_NINE, 9, false, false, allies, SH_MAX_ALLIES);
        int32_t others = 0;
        for (int32_t i = 0; i < an; i++) {
            if (b->units[allies[i]].kind == SH_KIND_DEVICE) continue;
            if (ud->p[3] > 0.0) {
                ShKitBuffSpec drb;
                memset(&drb, 0, sizeof(drb));
                drb.phys_taken_mul = 1.0 - ud->p[3];
                drb.refresh = SH_REFRESH_REPLACE;
                sh_kit_add_timed_buff(b, allies[i], u->slot, "siege2:sigh", 0.4, &drb);
            }
            if (allies[i] != u->slot) others++;
        }
        if (others > 0 && ud->p[4] > 0.0) {
            ShKitBuffSpec kb;
            memset(&kb, 0, sizeof(kb));
            kb.atk_pct = ud->p[4] * (double)others;
            kb.refresh = SH_REFRESH_REPLACE;
            sh_kit_add_timed_buff(b, u->slot, u->slot, "siege2:kings", 0.4, &kb);
        }
        if (ud->skill_choice == 2 && others >= ud->ip[1] && ud->p[1] > 0.0) {
            ShKitBuffSpec hb;
            memset(&hb, 0, sizeof(hb));
            hb.sp_recovery_flat = ud->p[1];
            hb.refresh = SH_REFRESH_REPLACE;
            sh_kit_add_timed_buff(b, u->slot, u->slot, "siege2:homeland", 0.4, &hb);
        }
        /* Module: unblocked ASPD */
        if (ud->p[7] != 0.0 && u->blocking_count == 0) {
            ShKitBuffSpec fb;
            memset(&fb, 0, sizeof(fb));
            fb.aspd = ud->p[7];
            fb.refresh = SH_REFRESH_REPLACE;
            sh_kit_add_timed_buff(b, u->slot, u->slot, "siege2:free", 0.4, &fb);
        }
        /* Module: blocked fragile */
        if (ud->p[8] > 0.0) {
            for (int32_t i = 0; i < b->enemy_count; i++) {
                int32_t eslot = b->enemy_slots[i];
                const ShUnit *e = &b->units[eslot];
                if (e->alive && e->blocked_by >= 0 && siege2_is_mine(b, u->slot, e->blocked_by)) {
                    sh_kit_apply_status(b, eslot, u->slot, SH_STATUS_FRAGILE, 0.4, ud->p[8]);
                }
            }
        }
    }
}

static void siege2_on_damaged(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !ctx || ctx->source_slot != u->slot || !t6_valid_slot(b, ctx->target_slot)) return;
    ShUnit *t = &b->units[ctx->target_slot];
    if (t->side != SH_SIDE_ENEMY || !t->alive) return;
    for (int32_t i = 0; i < ud->u.siege2.seen_cnt; i++) {
        if (ud->u.siege2.seen_ids[i] == t->id) return;
    }
    double dur = sh_kit_is_elite_or_boss(b, t) ? ud->p[6] : ud->p[5];
    if (dur > 0.0) {
        if (ud->u.siege2.seen_cnt < T6_MAX_TRACKED_FOES) {
            ud->u.siege2.seen_ids[ud->u.siege2.seen_cnt++] = t->id;
        }
        sh_kit_apply_status(b, ctx->target_slot, u->slot, SH_STATUS_TREMBLE, dur, 0.0);
    }
}

static void siege2_on_hit(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !ctx || !(ud->p[9] > 1.0) || !t6_valid_slot(b, ctx->target_slot)) return;
    if (!siege2_is_mine(b, u->slot, ctx->source_slot)) return;
    const ShUnit *t = &b->units[ctx->target_slot];
    if (t->side == SH_SIDE_ENEMY &&
        (t6_has_status(b, t, SH_STATUS_TREMBLE) || (sh_unit_stats_fast(b, (ShUnit *)t)->flags & SH_FLAG_TREMBLE))) {
        ctx->mul *= ud->p[9];
    }
}

static bool kit_siege2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T6UnitData *ud = t6_alloc_unit(ctx);
    if (!ud) return false;
    ud->skill_choice = t6_skill_choice(ctx, "skchr_siege2_1", "skchr_siege2_2", "skchr_siege2_3", 3);
    ud->is_default_skill = (ud->skill_choice == 3);

    ud->p[0]  = sh_kit_bb_lookup(ctx->skill_bb, "atk_scale", 2.0);
    ud->ip[0] = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "attack@max_target", 3.0));
    if (ud->ip[0] < 1) ud->ip[0] = 1;
    ud->ip[1] = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "buff_stack_cnt", 2.0));
    ud->p[1]  = sh_kit_bb_lookup(ctx->skill_bb, "sp_recovery_per_sec", 0.35);
    ud->p[3]  = sh_kit_talent_bb(u, 0, "damage_resistance", 0.15);
    ud->p[4]  = sh_kit_talent_bb(u, 0, "atk", 0.08);
    ud->p[5]  = sh_kit_talent_bb(u, 1, "not_combat_normal", sh_kit_talent_bb(u, 1, "not_combat", 6.0));
    ud->p[6]  = sh_kit_talent_bb(u, 1, "not_combat_elite", ud->p[5]);
    ud->p[7]  = sh_kit_trait_bb(u, "attack_speed", 0.0);
    ud->p[8]  = sh_kit_trait_bb(u, "damage_scale", 1.0) - 1.0;
    ud->p[9]  = sh_kit_module_bb(u, "damage_scale", 1.0);

    if (ud->skill_choice == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                   sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 6.0),
                                   sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 0.0),
                                   true, NULL, siege2_s1_on_attack, ud);
    } else if (ud->skill_choice == 2) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb_lookup(ctx->skill_bb, "atk", 0.9);
        sb.max_targets = (double)((int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "attack@max_target", 2.0)) - 1);
        sb.range_extend = 1.0;
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                  sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 30.0),
                                  sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 15.0),
                                  0.0, &sb, NULL, NULL, NULL, ud);
    } else {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb_lookup(ctx->skill_bb, "atk", 1.2);
        sb.bat_pct = t6_bat_of(sh_kit_bb_lookup(ctx->skill_bb, "base_attack_time", 0.25), t6_unit_bat(b, u), false);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_CUSTOM_RANGE, SH_SP_TIME,
                                    sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 35.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 20.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "duration", 25.0),
                                    &sb, siege2_s3_on_start, siege2_s3_on_end, NULL, ud);
        if (sk) sk->manual = true;
        t6_set_trig_range(sk, SH_KIT_GRID_NINE, 9);
    }

    t6_hook_on(ctx->rt, u->slot, SH_HOOK_TICK, siege2_on_tick, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_DAMAGED, siege2_on_damaged, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_HIT, siege2_on_hit, ud, 0);
    return true;
}

/* =========================================================================
 * 08. Reed the Flame Shadow / Reed2 (chess_char_6_08_a / char_1020_reed2)
 *     S1: Quick Attack gamma (ATK/ASPD+);
 *     S2: Fireball carriers (ground first, periodic Arts + carrier trait heal);
 *     S3: ATK+, multi-target, 1s Scorch DoT, Scorch kill chain explosions;
 *     T1: Scorch (ATK- & Arts Fragile, lasts until S3 end during S3);
 *     T2: Reflection (heal boost & self-heal reflect);
 *     Module: +dmg when injured other op in range.
 * ========================================================================= */

static void reed2_apply_scorch(ShBattle *b, ShUnit *u, T6UnitData *ud, int32_t eslot) {
    if (!t6_valid_slot(b, eslot) || !b->units[eslot].alive) return;
    ShSkillRuntime *sk = sh_kit_skill_rt(ud->rt, u->slot);
    double dur = (ud->is_default_skill && sk && sk->active)
                 ? fmax(0.1, sk->time_left)
                 : ud->p[7];
    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    sb.atk_pct = ud->p[5]; /* negative e.g. -0.20 */
    sb.refresh = SH_REFRESH_EXTEND;
    sb.visible = true;
    sh_kit_add_timed_buff(b, eslot, u->slot, "reed2:scorch", dur, &sb);
    if (ud->p[6] > 0.0 && b->units[eslot].alive) {
        sh_kit_apply_status(b, eslot, u->slot, SH_STATUS_ARTS_FRAGILE, dur, ud->p[6]);
    }
}

static void reed2_s2_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, true, allies, SH_MAX_ALLIES);
    /* Sort: other ops before self, ground before ranged, lowest HP ratio, deploy_seq */
    for (int32_t i = 0; i < an; i++) {
        for (int32_t j = i + 1; j < an; j++) {
            const ShUnit *a = &b->units[allies[i]], *c = &b->units[allies[j]];
            int32_t sa = (allies[i] == u->slot) ? 1 : 0, sc = (allies[j] == u->slot) ? 1 : 0;
            bool swap = false;
            if (sc != sa) swap = (sc < sa);
            else if (c->ground != a->ground) swap = c->ground;
            else {
                double ra = sh_unit_stats_fast(b, (ShUnit *)a)->max_hp > 0.0 ? a->hp / sh_unit_stats_fast(b, (ShUnit *)a)->max_hp : 1.0;
                double rc = sh_unit_stats_fast(b, (ShUnit *)c)->max_hp > 0.0 ? c->hp / sh_unit_stats_fast(b, (ShUnit *)c)->max_hp : 1.0;
                if (rc < ra - 1e-9) swap = true;
                else if (fabs(rc - ra) <= 1e-9 && c->deploy_seq < a->deploy_seq) swap = true;
            }
            if (swap) { int32_t tmp = allies[i]; allies[i] = allies[j]; allies[j] = tmp; }
        }
    }
    int32_t lim = ud->ip[0];
    if (lim > 4) lim = 4;
    ud->u.reed2.carrier_cnt = an < lim ? an : lim;
    double dur = sk ? sk->time_left : 15.0;
    for (int32_t i = 0; i < ud->u.reed2.carrier_cnt; i++) {
        ud->u.reed2.carriers[i] = allies[i];
        ud->u.reed2.carrier_ids[i] = b->units[allies[i]].id;
        ud->u.reed2.carrier_acc[i] = 0.0;
        ShKitBuffSpec fb;
        memset(&fb, 0, sizeof(fb));
        fb.visible = true;
        sh_kit_add_timed_buff(b, allies[i], u->slot, "reed2:fireball", dur, &fb);
    }
}

static void reed2_s2_on_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    double cd = ud->p[1]; /* cooldown 1.5s */
    double scale = ud->p[2]; /* atk_scale */
    for (int32_t i = 0; i < ud->u.reed2.carrier_cnt; i++) {
        int32_t cs = ud->u.reed2.carriers[i];
        if (!t6_valid_slot(b, cs) || b->units[cs].id != ud->u.reed2.carrier_ids[i] ||
            !sh_kit_unit_up(&b->units[cs])) {
            continue;
        }
        ud->u.reed2.carrier_acc[i] += dt;
        if (ud->u.reed2.carrier_acc[i] + 1e-9 < cd) continue;
        ud->u.reed2.carrier_acc[i] -= cd;
        int32_t tgt = -1;
        if (sh_kit_pick_n_targets(b, cs, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, &tgt) <= 0) {
            sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, &tgt);
        }
        if (tgt < 0) continue;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, scale);
        o.is_skill = true;
        double dealt = sh_kit_deal_damage(b, u->slot, tgt, &o);
        if (dealt > 0.0) {
            sh_kit_heal(b, u->slot, cs, dealt * 0.5, false, 0.0, false);
        }
    }
}

static void reed2_s2_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                            ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)u; (void)reason;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b) return;
    for (int32_t i = 0; i < ud->u.reed2.carrier_cnt; i++) {
        int32_t cs = ud->u.reed2.carriers[i];
        if (t6_valid_slot(b, cs)) sh_kit_remove_buff_tag(b, cs, "reed2:fireball");
    }
    ud->u.reed2.carrier_cnt = 0;
}

static void reed2_s3_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk; (void)b; (void)u;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (ud) ud->u.reed2.s3_acc = 0.0;
}

static void reed2_s3_on_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    ud->u.reed2.s3_acc += dt;
    if (ud->u.reed2.s3_acc + 1e-9 < 1.0) return;
    ud->u.reed2.s3_acc -= 1.0;
    if (!(ud->p[3] > 0.0)) return;
    ud->u.reed2.in_scorch = true;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t eslot = b->enemy_slots[i];
        const ShUnit *e = &b->units[eslot];
        if (e->alive && !e->hidden && sh_kit_has_buff(b, eslot, "reed2:scorch")) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, ud->p[3]);
            o.is_skill = true;
            o.is_dot = true;
            sh_kit_deal_damage(b, u->slot, eslot, &o);
        }
    }
    ud->u.reed2.in_scorch = false;
}

static void reed2_on_tick(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u)) return;
    double dt = (ctx && ctx->dt > 0.0) ? ctx->dt : SH_TICK;

    /* Deferred S3 Scorch kill explosions (no re-entrant nesting) */
    if (ud->u.reed2.burst_cnt > 0) {
        int32_t cnt = ud->u.reed2.burst_cnt;
        double bx[8], by[8];
        memcpy(bx, ud->u.reed2.burst_x, (size_t)cnt * sizeof(double));
        memcpy(by, ud->u.reed2.burst_y, (size_t)cnt * sizeof(double));
        ud->u.reed2.burst_cnt = 0;
        ud->u.reed2.in_scorch = true;
        for (int32_t k = 0; k < cnt; k++) {
            int32_t foes[SH_MAX_ENEMIES];
            int32_t fn = sh_kit_enemies_in_radius(b, u->slot, bx[k], by[k], ud->p[4],
                                                  true, false, false, foes, SH_MAX_ENEMIES);
            for (int32_t i = 0; i < fn; i++) {
                ShKitDmgOpts o;
                sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, ud->p[8]);
                o.is_skill = true;
                o.is_splash = true;
                sh_kit_deal_damage(b, u->slot, foes[i], &o);
                if (b->units[foes[i]].alive) reed2_apply_scorch(b, u, ud, foes[i]);
            }
        }
        ud->u.reed2.in_scorch = false;
    }

    /* Module: +dmg when injured other ally op is in range */
    if (ud->p[13] > 1.0) {
        ud->u.reed2.corner_acc += dt;
        if (ud->u.reed2.corner_acc + 1e-9 >= 0.25) {
            ud->u.reed2.corner_acc = 0.0;
            int32_t allies[SH_MAX_ALLIES];
            int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, true, true, allies, SH_MAX_ALLIES);
            bool has_inj = false;
            for (int32_t i = 0; i < an; i++) {
                ShUnit *a = &b->units[allies[i]];
                if (a->hp < sh_unit_stats_fast(b, a)->max_hp - 1e-9) { has_inj = true; break; }
            }
            if (has_inj) {
                ShKitBuffSpec cb;
                memset(&cb, 0, sizeof(cb));
                cb.dmg_dealt_mul = ud->p[13];
                cb.refresh = SH_REFRESH_REPLACE;
                sh_kit_add_timed_buff(b, u->slot, u->slot, "reed2:corner", 0.4, &cb);
            }
        }
    }
}

static void reed2_on_damaged(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !ctx || ctx->source_slot != u->slot || ud->u.reed2.in_scorch) return;
    if (!t6_valid_slot(b, ctx->target_slot) || b->units[ctx->target_slot].side != SH_SIDE_ENEMY) return;
    if (!b->units[ctx->target_slot].alive) return;
    double prob = sh_kit_skill_active(ud->rt, u->slot) ? ud->p[9] : ud->p[10];
    if (prob >= 1.0 || (prob > 0.0 && sh_rng_chance(&b->rng, prob))) {
        reed2_apply_scorch(b, u, ud, ctx->target_slot);
    }
}

static void reed2_on_kill(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u) || !ctx || !sh_kit_skill_active(ud->rt, u->slot) || !(ud->p[8] > 0.0)) return;
    int32_t vs = ctx->unit_slot >= 0 ? ctx->unit_slot : ctx->target_slot;
    if (!t6_valid_slot(b, vs)) return;
    const ShUnit *v = &b->units[vs];
    if (v->side != SH_SIDE_ENEMY || !sh_kit_has_buff(b, vs, "reed2:scorch")) return;
    if (ud->u.reed2.burst_cnt < 8) {
        ud->u.reed2.burst_x[ud->u.reed2.burst_cnt] = v->x;
        ud->u.reed2.burst_y[ud->u.reed2.burst_cnt] = v->y;
        ud->u.reed2.burst_cnt++;
    }
}

static void reed2_on_heal(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !ctx || ctx->source_slot != u->slot || ctx->target_slot == u->slot || ud->u.reed2.in_reflect) return;
    if (ud->p[12] != 1.0) ctx->amount *= ud->p[12];
    if (ud->p[11] > 0.0 && ctx->amount > 0.0) {
        ud->u.reed2.in_reflect = true;
        sh_heal_unit(b, u->slot, u->slot, ctx->amount * ud->p[11], true);
        ud->u.reed2.in_reflect = false;
    }
}

static bool kit_reed2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T6UnitData *ud = t6_alloc_unit(ctx);
    if (!ud) return false;
    ud->skill_choice = t6_skill_choice(ctx, "skcom_quickattack[3]", "skchr_reed2_2", "skchr_reed2_3", 3);
    ud->is_default_skill = (ud->skill_choice == 3);

    ud->ip[0] = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "max_target", 2.0));
    if (ud->ip[0] < 1) ud->ip[0] = 1;
    ud->p[1]  = fmax(0.1, sh_kit_bb_lookup(ctx->skill_bb, "cooldown", 1.5));
    ud->p[2]  = sh_kit_bb_lookup(ctx->skill_bb, "atk_scale", 1.6);
    ud->p[3]  = sh_kit_bb_lookup(ctx->skill_bb, "talent@s3_atk_scale", 0.55);
    ud->p[4]  = sh_kit_bb_lookup(ctx->skill_bb, "talent@range_radius", 1.7);
    ud->p[5]  = sh_kit_talent_bb(u, 0, "atk", -0.20);
    ud->p[6]  = sh_kit_talent_bb(u, 0, "damage_scale", 1.30) - 1.0;
    ud->p[7]  = sh_kit_talent_bb(u, 0, "duration", 6.0);
    ud->p[8]  = sh_kit_bb_lookup(ctx->skill_bb, "talent@aoe_scale", 1.9);
    ud->p[9]  = sh_kit_bb_lookup(ctx->skill_bb, "talent@prob", 1.0);
    ud->p[10] = sh_kit_talent_bb(u, 0, "prob", 0.30);
    ud->p[11] = sh_kit_talent_bb(u, 1, "scale", 0.35);
    ud->p[12] = sh_kit_talent_bb(u, 1, "heal_scale", 1.15);
    ud->p[13] = sh_kit_module_bb(u, "damage_scale", 1.0);
    ud->last_attacks = u->stat_attacks;

    if (ud->skill_choice == 1) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb_lookup(ctx->skill_bb, "atk", 0.45);
        sb.aspd = sh_kit_bb_lookup(ctx->skill_bb, "attack_speed", 45.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 30.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 15.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "duration", 30.0),
                                    &sb, NULL, NULL, NULL, ud);
    } else if (ud->skill_choice == 2) {
        double dur = sh_kit_bb_lookup(ctx->skill_bb, "projectile_life_time", 15.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 25.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 15.0),
                                    dur, NULL, reed2_s2_on_start, reed2_s2_on_end, reed2_s2_on_tick, ud);
    } else {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb_lookup(ctx->skill_bb, "reed2_skil_3[switch_mode].atk",
                                      sh_kit_bb_lookup(ctx->skill_bb, "atk", 0.25));
        sb.max_targets = (double)(ud->ip[0] - 1);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 40.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 25.0),
                                    t6_dur(ctx->skill_bb, 30.0),
                                    &sb, reed2_s3_on_start, NULL, reed2_s3_on_tick, ud);
    }

    t6_hook_on(ctx->rt, u->slot, SH_HOOK_TICK, reed2_on_tick, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_DAMAGED, reed2_on_damaged, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_KILL, reed2_on_kill, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_HEAL, reed2_on_heal, ud, 0);
    return true;
}

/* =========================================================================
 * 09. Virtuosa / Cello (chess_char_6_09_a / char_245_cello)
 *     S1: 3-charge (noAttackUnlessSkill, priority notBurst) -> Arts + Apoptosis;
 *     S2: Duration ASPD+/2 targets; Cello + highest-ATK partner deal Apoptosis on hit;
 *     S3: Duration ATK+/noAttack; amplifies T2 + buffs top HP/ATK/DEF ops in range;
 *     T1: Wordless Elegy (1s aura: Apoptosis + Sluggish to all enemies in range);
 *     T2: Reconstructed Mind (amplifies Apoptosis fills + Elem Fragile + module DoT).
 * ========================================================================= */

static void cello_pick_partner(ShBattle *b, ShUnit *u, T6UnitData *ud) {
    ud->u.cello.pick_acc = 0.5;
    ud->u.cello.partner_slot = -1;
    ud->u.cello.partner_id = -1;
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, true, true, allies, SH_MAX_ALLIES);
    double best_atk = -1.0;
    for (int32_t i = 0; i < an; i++) {
        double a = sh_unit_stats_fast(b, &b->units[allies[i]])->atk;
        if (a > best_atk + 1e-9) {
            best_atk = a;
            ud->u.cello.partner_slot = allies[i];
            ud->u.cello.partner_id = b->units[allies[i]].id;
        }
    }
}

static void cello_s1_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                               bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u || !(ud->p[1] > 0.0)) return;
    /* Normal attack already dealt Arts damage scaled by profile.dmg_mul = ud->p[0];
     * S1 onHit adds Apoptosis elemental damage to the target. */
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
    if (fn <= 0) return;
    sh_kit_sort_targets(b, u->slot, foes, fn, SH_SORT_NEAREST_GOAL);
    int32_t tgt = foes[0];
    for (int32_t i = 0; i < fn; i++) {
        if (!t6_has_status(b, &b->units[foes[i]], SH_STATUS_APOPTOSIS_BURST)) {
            tgt = foes[i];
            break;
        }
    }
    if (b->units[tgt].alive) {
        const ShUnitStats *us = sh_unit_stats_fast(b, u);
        sh_kit_deal_elem(b, u->slot, tgt, SH_ELEM_APOPTOSIS, us->atk * ud->p[1],
                         0.0, SH_DMG_ELEMENTAL, NULL);
    }
}

static void cello_s2_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (ud) cello_pick_partner(b, u, ud);
}

static void cello_s2_on_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    ud->u.cello.pick_acc -= dt;
    if (ud->u.cello.pick_acc > 0.0 && ud->u.cello.partner_slot >= 0 &&
        t6_valid_slot(b, ud->u.cello.partner_slot) &&
        b->units[ud->u.cello.partner_slot].id == ud->u.cello.partner_id &&
        sh_kit_unit_up(&b->units[ud->u.cello.partner_slot])) {
        return;
    }
    cello_pick_partner(b, u, ud);
}

static void cello_s2_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                            ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)b; (void)u; (void)reason;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (ud) { ud->u.cello.partner_slot = -1; ud->u.cello.partner_id = -1; }
}

static void cello_s3_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    t6_save_range(ud, b, u);
    t6_set_range(b, u, T6_GRID_Y_8, 23);
    t6_save_profile(ud, b, u);
    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.no_attack = true;
    }
    ud->u.cello.boost = ud->p[2]; /* scale_delta_to_one */
    ud->u.cello.s3_acc = 1.0;
}

static void cello_s3_on_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    ud->u.cello.s3_acc += dt;
    if (ud->u.cello.s3_acc < 0.5) return;
    ud->u.cello.s3_acc = 0.0;
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, true, true, allies, SH_MAX_ALLIES);
    int32_t top_hp = -1, top_atk = -1, top_def = -1;
    double b_hp = -1.0, b_atk = -1.0, b_def = -1.0;
    for (int32_t i = 0; i < an; i++) {
        const ShUnitBase *ab = sh_unit_base_ro(b, &b->units[allies[i]]);
        if (!ab) continue;
        if (ab->max_hp > b_hp + 1e-9) { b_hp = ab->max_hp; top_hp = allies[i]; }
        if (ab->atk > b_atk + 1e-9)   { b_atk = ab->atk;   top_atk = allies[i]; }
        if (ab->def > b_def + 1e-9)   { b_def = ab->def;   top_def = allies[i]; }
    }
    if (top_hp >= 0 && ud->p[3] != 0.0) {
        ShKitBuffSpec hb; memset(&hb, 0, sizeof(hb)); hb.hp_pct = ud->p[3]; hb.refresh = SH_REFRESH_REPLACE;
        sh_kit_add_timed_buff(b, top_hp, u->slot, "cello:tango:hp", 0.75, &hb);
    }
    if (top_atk >= 0 && ud->p[4] != 0.0) {
        ShKitBuffSpec ab; memset(&ab, 0, sizeof(ab)); ab.atk_pct = ud->p[4]; ab.refresh = SH_REFRESH_REPLACE;
        sh_kit_add_timed_buff(b, top_atk, u->slot, "cello:tango:atk", 0.75, &ab);
    }
    if (top_def >= 0 && ud->p[5] != 0.0) {
        ShKitBuffSpec db; memset(&db, 0, sizeof(db)); db.def_pct = ud->p[5]; db.refresh = SH_REFRESH_REPLACE;
        sh_kit_add_timed_buff(b, top_def, u->slot, "cello:tango:def", 0.75, &db);
    }
}

static void cello_s3_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                            ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    t6_restore_range(ud, b, u);
    t6_restore_profile(ud, b, u);
    ud->u.cello.boost = 1.0;
}

static void cello_on_tick(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u)) return;
    double dt = (ctx && ctx->dt > 0.0) ? ctx->dt : SH_TICK;

    /* Talent 1: Wordless Elegy every 1s */
    ud->u.cello.aura_acc += dt;
    if (ud->u.cello.aura_acc + 1e-9 >= 1.0) {
        ud->u.cello.aura_acc -= 1.0;
        const ShUnitStats *us = sh_unit_stats_fast(b, u);
        int32_t foes[SH_MAX_ENEMIES];
        int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
        for (int32_t i = 0; i < fn; i++) {
            if (ud->p[6] > 0.0) {
                sh_kit_deal_elem(b, u->slot, foes[i], SH_ELEM_APOPTOSIS, us->atk * ud->p[6],
                                 0.0, SH_DMG_ELEMENTAL, NULL);
            }
            if (ud->p[7] > 0.0 && b->units[foes[i]].alive) {
                sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_SLUGGISH, ud->p[7], 0.0);
            }
        }
    }

    /* Talent 2: Elem Fragile aura (0.25s) */
    ud->u.cello.frag_acc += dt;
    if (ud->u.cello.frag_acc + 1e-9 >= 0.25) {
        ud->u.cello.frag_acc = 0.0;
        double bmul = ud->u.cello.boost > 0.0 ? ud->u.cello.boost : 1.0;
        int32_t foes[SH_MAX_ENEMIES];
        int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
        for (int32_t i = 0; i < fn; i++) {
            if (ud->p[8] > 0.0 && t6_has_status(b, &b->units[foes[i]], SH_STATUS_APOPTOSIS_BURST)) {
                sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_ELEM_FRAGILE, 0.4, ud->p[8] * bmul);
            }
            if (ud->p[12] > 0.0) {
                sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_ELEM_FRAGILE, 0.4, ud->p[12]);
            }
        }
    }

    /* Module Musician's Journey: field-wide Apoptosis Burst elemental DoT */
    if (ud->p[10] > 0.0) {
        double iv = ud->p[11];
        ud->u.cello.dot_acc += dt;
        if (ud->u.cello.dot_acc + 1e-9 >= iv) {
            ud->u.cello.dot_acc -= iv;
            double bmul = ud->u.cello.boost > 0.0 ? ud->u.cello.boost : 1.0;
            for (int32_t i = 0; i < b->enemy_count; i++) {
                int32_t eslot = b->enemy_slots[i];
                const ShUnit *e = &b->units[eslot];
                if (e->alive && !e->hidden && t6_has_status(b, e, SH_STATUS_APOPTOSIS_BURST)) {
                    ShKitDmgOpts o;
                    sh_kit_dmg_opts_default(&o, SH_DMG_ELEMENTAL, 0.0);
                    o.flat_amount = ud->p[10] * bmul;
                    o.bypass_dodge = true;
                    o.is_talent = true;
                    sh_kit_deal_damage(b, u->slot, eslot, &o);
                }
            }
        }
    }
}

static void cello_on_elem_hit(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u) || !ctx || !t6_valid_slot(b, ctx->target_slot)) return;
    const ShUnit *t = &b->units[ctx->target_slot];
    if (t->side != SH_SIDE_ENEMY) return;

    /* Talent 2: Reconstructed Mind amplifies apoptosis fills */
    if (ctx->elem_id == SH_ELEM_APOPTOSIS && ud->u.cello.amp > 1.0) {
        if (ud->u.cello.field_wide || t6_enemy_in_unit_range(b, u, t)) {
            double bmul = ud->u.cello.boost > 0.0 ? ud->u.cello.boost : 1.0;
            double v = 1.0 + (ud->u.cello.amp - 1.0) * bmul;
            if (v > 1.0) ctx->mul *= v;
        }
    }
    /* Module Dynamics: elite/boss elem amp */
    if (ctx->source_slot == u->slot && ud->p[9] > 1.0 && sh_kit_is_elite_or_boss(b, t)) {
        ctx->mul *= ud->p[9];
    }
}

static void cello_on_hit(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u) || !ctx || ud->skill_choice != 2) return;
    if (!sh_kit_skill_active(ud->rt, u->slot) || !(ud->p[1] > 0.0)) return;
    if (!t6_valid_slot(b, ctx->target_slot) || b->units[ctx->target_slot].side != SH_SIDE_ENEMY) return;
    if (ctx->dmg_type == SH_DMG_ELEMENTAL || !(ctx->amount > 0.0)) return;
    bool is_partner = (ud->u.cello.partner_slot >= 0 && ctx->source_slot == ud->u.cello.partner_slot);
    if (ctx->source_slot != u->slot && !is_partner) return;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    sh_kit_deal_elem(b, u->slot, ctx->target_slot, SH_ELEM_APOPTOSIS, us->atk * ud->p[1],
                     0.0, SH_DMG_ELEMENTAL, NULL);
}

static bool kit_cello(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T6UnitData *ud = t6_alloc_unit(ctx);
    if (!ud) return false;
    ud->skill_choice = t6_skill_choice(ctx, "skchr_cello_1", "skchr_cello_2", "skchr_cello_3", 1);
    ud->is_default_skill = (ud->skill_choice == 1);

    ud->p[0]  = sh_kit_bb_lookup(ctx->skill_bb, "atk_scale", 1.8);
    ud->p[1]  = sh_kit_bb_lookup(ctx->skill_bb, "ep_damage_ratio", ud->skill_choice == 1 ? 1.2 : 0.65);
    ud->p[2]  = sh_kit_bb_lookup(ctx->skill_bb, "scale_delta_to_one", 2.5);
    ud->p[3]  = sh_kit_bb_lookup(ctx->skill_bb, "cello_s_3[max_hp].max_hp", 0.20);
    ud->p[4]  = sh_kit_bb_lookup(ctx->skill_bb, "cello_s_3[atk].atk", 0.20);
    ud->p[5]  = sh_kit_bb_lookup(ctx->skill_bb, "cello_s_3[def].def", 0.20);
    ud->p[6]  = sh_kit_talent_bb(u, 0, "ep_damage_ratio", 0.25);
    ud->p[7]  = sh_kit_talent_bb(u, 0, "sluggish", 0.6);
    ud->u.cello.amp = sh_kit_talent_bb(u, 1, "ep_damage_scale", 1.25);
    ud->p[8]  = sh_kit_talent_bb(u, 1, "damage_scale", 1.05) - 1.0;
    ud->p[9]  = sh_kit_trait_bb(u, "ep_damage_scale", 1.0);
    ud->p[10] = sh_kit_talent_bb(u, 1, "damage_value", 0.0);
    ud->p[11] = fmax(0.1, sh_kit_talent_bb(u, 1, "interval", 1.0));
    ud->p[12] = sh_kit_module_bb(u, "damage_scale", 1.0) - 1.0;
    ud->u.cello.field_wide = (ud->p[10] > 0.0);
    ud->u.cello.boost = 1.0;
    ud->u.cello.partner_slot = -1;
    ud->u.cello.partner_id = -1;

    if (ud->skill_choice == 1) {
        if (u->ally_idx >= 0 && b->ally_ranges) {
            b->ally_ranges[u->ally_idx].profile.no_attack_unless_skill = true;
            b->ally_ranges[u->ally_idx].profile.priority = SH_PRIO_NOT_BURST;
            b->ally_ranges[u->ally_idx].profile.dmg_mul = ud->p[0];
        }
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                   sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 6.0),
                                   sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 6.0),
                                   3, true, NULL, NULL, cello_s1_on_attack, ud);
    } else if (ud->skill_choice == 2) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.aspd = sh_kit_bb_lookup(ctx->skill_bb, "attack_speed", 40.0);
        sb.max_targets = 1.0;
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 30.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 15.0),
                                    t6_dur(ctx->skill_bb, 25.0),
                                    &sb, cello_s2_on_start, cello_s2_on_end, cello_s2_on_tick, ud);
    } else {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb_lookup(ctx->skill_bb, "atk", 1.0);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
                                    sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 50.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 35.0),
                                    t6_dur(ctx->skill_bb, 30.0),
                                    &sb, cello_s3_on_start, cello_s3_on_end, cello_s3_on_tick, ud);
        t6_set_trig_range(sk, T6_GRID_Y_8, 23);
    }

    t6_hook_on(ctx->rt, u->slot, SH_HOOK_TICK, cello_on_tick, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_ELEMENT_HIT, cello_on_elem_hit, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_HIT, cello_on_hit, ud, -1000);
    return true;
}

/* =========================================================================
 * 10. Nymph (chess_char_6_10_a / char_4146_nymph)
 *     S1: Duration ATK+ + Apoptosis rider + extra burst Apoptosis;
 *     S2: 2-charge splash Arts + Fear + Apoptosis rider (default);
 *     S3: Duration ATK/ASPD+/2 targets; attacks on bursted foes -> Elemental;
 *     T1: Lost Soul (elemental DoT on bursted targets);
 *     T2: Key to Heart (ATK+/ASPD+ stacks per Apoptosis burst);
 *     Module: +damage vs enemies in element burst.
 * ========================================================================= */

static void nymph_attach_soul(ShBattle *b, ShUnit *u, T6UnitData *ud, int32_t eslot, double scale) {
    if (!t6_valid_slot(b, eslot) || !(scale > 0.0)) return;
    double bleft = t6_status_time_left(b, &b->units[eslot], SH_STATUS_APOPTOSIS_BURST);
    if (!(bleft > 0.0)) return;
    int32_t eid = b->units[eslot].id;
    for (int32_t i = 0; i < ud->u.nymph.soul_cnt; i++) {
        if (ud->u.nymph.soul_id[i] == eid) {
            if (scale > ud->u.nymph.soul_scale[i]) ud->u.nymph.soul_scale[i] = scale;
            if (bleft > ud->u.nymph.soul_left[i]) ud->u.nymph.soul_left[i] = bleft;
            return;
        }
    }
    if (ud->u.nymph.soul_cnt < T6_MAX_SOULS) {
        int32_t idx = ud->u.nymph.soul_cnt++;
        ud->u.nymph.soul_slot[idx] = eslot;
        ud->u.nymph.soul_id[idx] = eid;
        ud->u.nymph.soul_scale[idx] = scale;
        ud->u.nymph.soul_left[idx] = bleft;
        ud->u.nymph.soul_acc[idx] = 0.0;
    }
}

static void nymph_s2_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, &tgt) <= 0) return;
    ShUnit *e = &b->units[tgt];
    double x = e->x, y = e->y;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_radius(b, u->slot, x, y, ud->p[1], true, false, false, foes, SH_MAX_ENEMIES);
    for (int32_t i = 0; i < fn; i++) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, ud->p[0]);
        o.is_attack = true;
        o.is_skill = true;
        o.is_splash = (foes[i] != tgt);
        double dealt = sh_kit_deal_damage(b, u->slot, foes[i], &o);
        if (b->units[foes[i]].alive) {
            nymph_attach_soul(b, u, ud, foes[i], ud->p[4]);
            if (ud->p[3] > 0.0 && dealt > 0.0) {
                sh_kit_deal_elem(b, u->slot, foes[i], SH_ELEM_APOPTOSIS, dealt * ud->p[3],
                                 0.0, SH_DMG_ELEMENTAL, NULL);
            }
        }
    }
    if (e->alive && ud->p[2] > 0.0) {
        sh_kit_apply_fear(ud->rt, b, u->slot, tgt, ud->p[2], false);
    }
}

static void nymph_on_tick(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u)) return;
    double dt = (ctx && ctx->dt > 0.0) ? ctx->dt : SH_TICK;

    if (u->deploy_seq != ud->deploy_seq) {
        ud->deploy_seq = u->deploy_seq;
        ud->u.nymph.key_stacks = 0;
    }

    /* Tick Lost Soul elemental DoTs */
    double iv = ud->p[6];
    for (int32_t i = 0; i < ud->u.nymph.soul_cnt; ) {
        int32_t es = ud->u.nymph.soul_slot[i];
        ud->u.nymph.soul_left[i] -= dt;
        if (!t6_valid_slot(b, es) || b->units[es].id != ud->u.nymph.soul_id[i] ||
            !b->units[es].alive || ud->u.nymph.soul_left[i] <= 0.0 ||
            !t6_has_status(b, &b->units[es], SH_STATUS_APOPTOSIS_BURST)) {
            int32_t last = --ud->u.nymph.soul_cnt;
            ud->u.nymph.soul_slot[i] = ud->u.nymph.soul_slot[last];
            ud->u.nymph.soul_id[i] = ud->u.nymph.soul_id[last];
            ud->u.nymph.soul_scale[i] = ud->u.nymph.soul_scale[last];
            ud->u.nymph.soul_left[i] = ud->u.nymph.soul_left[last];
            ud->u.nymph.soul_acc[i] = ud->u.nymph.soul_acc[last];
            continue;
        }
        ud->u.nymph.soul_acc[i] += dt;
        if (ud->u.nymph.soul_acc[i] + 1e-9 >= iv) {
            ud->u.nymph.soul_acc[i] -= iv;
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ELEMENTAL, ud->u.nymph.soul_scale[i]);
            o.bypass_dodge = true;
            o.is_talent = true;
            sh_kit_deal_damage(b, u->slot, es, &o);
        }
        i++;
    }
}

static void nymph_on_damaged(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !ctx || ctx->source_slot != u->slot || !t6_valid_slot(b, ctx->target_slot)) return;
    if (b->units[ctx->target_slot].side != SH_SIDE_ENEMY || !b->units[ctx->target_slot].alive) return;
    bool sk_on = sh_kit_skill_active(ud->rt, u->slot);
    nymph_attach_soul(b, u, ud, ctx->target_slot, sk_on ? ud->p[4] : ud->p[5]);
    if (sk_on && ud->skill_choice == 1) {
        if (ud->p[3] > 0.0 && ctx->amount > 0.0) {
            sh_kit_deal_elem(b, u->slot, ctx->target_slot, SH_ELEM_APOPTOSIS, ctx->amount * ud->p[3],
                             0.0, SH_DMG_ELEMENTAL, NULL);
        }
        if (ud->p[11] > 0.0 && t6_has_status(b, &b->units[ctx->target_slot], SH_STATUS_APOPTOSIS_BURST)) {
            const ShUnitStats *us = sh_unit_stats_fast(b, u);
            sh_kit_deal_elem(b, u->slot, ctx->target_slot, SH_ELEM_APOPTOSIS, us->atk * ud->p[11],
                             0.0, SH_DMG_ELEMENTAL, NULL);
        }
    }
}

static void nymph_on_hit(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !ctx || ctx->source_slot != u->slot || !t6_valid_slot(b, ctx->target_slot)) return;
    ShUnit *t = &b->units[ctx->target_slot];
    if (ud->p[10] > 1.0 && (sh_unit_stats_fast(b, t)->flags & SH_FLAG_BURST_LOCK)) {
        ctx->mul *= ud->p[10];
    }
    if (ud->skill_choice == 3 && sh_kit_skill_active(ud->rt, u->slot) &&
        t6_has_status(b, t, SH_STATUS_APOPTOSIS_BURST)) {
        if (ctx->dmg_type == SH_DMG_ARTS || ctx->dmg_type == SH_DMG_PHYS) {
            ctx->dmg_type = SH_DMG_ELEMENTAL;
        }
    }
}

static void nymph_on_elem_burst(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u) || !ctx || ctx->elem_id != SH_ELEM_APOPTOSIS) return;
    if (!t6_valid_slot(b, ctx->target_slot) || b->units[ctx->target_slot].side != SH_SIDE_ENEMY) return;
    bool field_wide = (ud->ip[1] != 0);
    if (!field_wide && !t6_enemy_in_unit_range(b, u, &b->units[ctx->target_slot])) return;
    if (ud->u.nymph.key_stacks < ud->ip[0]) ud->u.nymph.key_stacks++;
    ShKitBuffSpec kb;
    memset(&kb, 0, sizeof(kb));
    kb.atk_pct = ud->p[7] * (double)ud->u.nymph.key_stacks;
    if (field_wide && ud->u.nymph.key_stacks >= ud->ip[0]) kb.aspd = ud->p[8];
    kb.duration = INFINITY;
    sh_kit_add_buff(b, u->slot, u->slot, "nymph:key", &kb);
}

static void nymph_s3_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    t6_save_range(ud, b, u);
    t6_set_range(b, u, T6_GRID_3_3, 12);
}

static void nymph_s3_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                            ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (ud) t6_restore_range(ud, b, u);
}

static bool kit_nymph(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    T6UnitData *ud = t6_alloc_unit(ctx);
    if (!ud) return false;
    ud->skill_choice = t6_skill_choice(ctx, "skchr_nymph_1", "skchr_nymph_2", "skchr_nymph_3", 2);
    ud->is_default_skill = (ud->skill_choice == 2);

    ud->p[0]  = sh_kit_bb_lookup(ctx->skill_bb, "atk_scale", 2.2);
    ud->p[1]  = sh_kit_bb_lookup(ctx->skill_bb, "projectile_range", 1.5);
    ud->p[2]  = sh_kit_bb_lookup(ctx->skill_bb, "fear", 4.0);
    ud->p[3]  = sh_kit_bb_lookup(ctx->skill_bb, "ep_damage_ratio",
                                 sh_kit_bb_lookup(ctx->skill_bb, "attack@ep_damage_ratio", 0.55));
    ud->p[5]  = sh_kit_talent_bb(u, 0, "element_atk_scale", 0.30);
    ud->p[4]  = sh_kit_bb_lookup(ctx->skill_bb, "element_atk_scale", ud->p[5]);
    ud->p[6]  = fmax(0.1, sh_kit_talent_bb(u, 0, "nymph_t_1[ep_damage].interval", 1.0));
    ud->p[7]  = sh_kit_talent_bb(u, 1, "atk", 0.04);
    ud->p[8]  = sh_kit_talent_bb(u, 1, "attack_speed", 0.0);
    ud->ip[0] = (int32_t)floor(sh_kit_talent_bb(u, 1, "max_stack_cnt", 10.0));
    if (ud->ip[0] < 1) ud->ip[0] = 10;
    ud->ip[1] = (sh_kit_talent_bb(u, 1, "stack_cnt_check", -1.0) >= 0.0) ? 1 : 0;
    ud->p[10] = sh_kit_trait_bb(u, "damage_scale", 1.0);
    ud->p[11] = sh_kit_bb_lookup(ctx->skill_bb, "attack@extra_ep_damage_scale", 0.45);

    if (ud->skill_choice == 1) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb_lookup(ctx->skill_bb, "atk", 0.8);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 20.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 10.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "duration", 20.0),
                                    &sb, NULL, NULL, NULL, ud);
    } else if (ud->skill_choice == 3) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb_lookup(ctx->skill_bb, "atk", 1.1);
        sb.aspd = sh_kit_bb_lookup(ctx->skill_bb, "attack_speed", 30.0);
        sb.max_targets = sh_kit_bb_lookup(ctx->skill_bb, "attack@max_target", 2.0) - 1.0;
        sb.atk_scale_mul = sh_kit_bb_lookup(ctx->skill_bb, "attack@split_atk_scale", 1.0);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(
            ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 35.0),
            sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 20.0),
            t6_dur(ctx->skill_bb, 25.0),
            &sb, nymph_s3_on_start, nymph_s3_on_end, NULL, ud);
        t6_set_trig_range(sk, T6_GRID_3_3, 12);
    } else {
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                   sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 15.0),
                                   sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 10.0),
                                   2, false, nymph_s2_on_start, NULL, NULL, ud);
    }

    t6_hook_on(ctx->rt, u->slot, SH_HOOK_TICK, nymph_on_tick, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_DAMAGED, nymph_on_damaged, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_HIT, nymph_on_hit, ud, -10);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_ELEMENT_BURST, nymph_on_elem_burst, ud, 0);
    return true;
}

/* =========================================================================
 * 11. Muelsyse / Mlyss (chess_char_6_11_a / char_249_mlyss)
 *     Summon: Manifold Clone (token_10030_mlyss_wtrman) copies nearest ally op;
 *             melee steals ATK/DEF, ranged splits every N attacks, auto-respawns 25s;
 *     S1: Gradual DP gen + ATK/ASPD+ on self & Manifold;
 *     S2: +DP + ATK+ + melee regen/protect or ranged 2-hit random targets;
 *     S3: +DP + ATK+ + ranged full refresh/bind or melee pull+stun pulse;
 *     T2: Rhine Lab cost cut + module SP;
 *     Module TAC-D: Erosion rider (12%) + Erosion burst elemental dmg + Manifold SP.
 * ========================================================================= */

static bool mlyss_wtr_live(const ShBattle *b, const T6UnitData *ud) {
    if (!ud || ud->u.mlyss.wtr_slot < 0 || !t6_valid_slot(b, ud->u.mlyss.wtr_slot)) return false;
    const ShUnit *t = &b->units[ud->u.mlyss.wtr_slot];
    return t->id == ud->u.mlyss.wtr_id && sh_kit_unit_up(t);
}

static bool mlyss_is_mine_tok(const ShBattle *b, const T6UnitData *ud, int32_t slot) {
    if (!t6_valid_slot(b, slot)) return false;
    const ShUnit *t = &b->units[slot];
    if (t->kind != SH_KIND_TOKEN || t->owner_slot != ud->slot) return false;
    return true;
}

static void mlyss_buff_manifolds(ShBattle *b, ShUnit *u, T6UnitData *ud, double dur) {
    ShKitBuffSpec mb;
    memset(&mb, 0, sizeof(mb));
    mb.atk_pct = ud->p[0];
    mb.aspd = (ud->skill_choice == 1) ? ud->p[1] : 0.0;
    mb.refresh = SH_REFRESH_REPLACE;
    if (mlyss_wtr_live(b, ud)) {
        sh_kit_add_timed_buff(b, ud->u.mlyss.wtr_slot, u->slot, "mlyss:s3", dur, &mb);
    }
    for (int32_t i = 0; i < ud->u.mlyss.clone_cnt; i++) {
        int32_t cs = ud->u.mlyss.clone_slots[i];
        if (t6_valid_slot(b, cs) && b->units[cs].id == ud->u.mlyss.clone_ids[i] && sh_kit_unit_up(&b->units[cs])) {
            sh_kit_add_timed_buff(b, cs, u->slot, "mlyss:s3", dur, &mb);
        }
    }
}

static void mlyss_spawn_wtr(ShBattle *b, ShUnit *u, T6UnitData *ud, int32_t r, int32_t c) {
    int32_t uslot = ud->slot;
    ShDir udir = (ShDir)u->dir;
    ShTokenSpec sp;
    if (!sh_token_spec_from_official_id(&sp, "token_10030_mlyss_wtrman")) {
        sh_token_spec_init(&sp, SH_TOK_CLONE_COPY);
    }
    sp.auto_copy_on_deploy = true;
    int32_t tslot = sh_kit_spawn_token(ud->rt, uslot, "token_10030_mlyss_wtrman", r, c, udir, &sp);
    if (tslot >= 0) {
        u = &b->units[uslot];
        ud->u.mlyss.wtr_slot = tslot;
        ud->u.mlyss.wtr_id = b->units[tslot].id;
        ud->u.mlyss.wtr_home_r = b->units[tslot].tile_r;
        ud->u.mlyss.wtr_home_c = b->units[tslot].tile_c;
        ud->u.mlyss.wtr_last_atks = b->units[tslot].stat_attacks;
        ud->u.mlyss.respawn_pending = false;
        const ShTokenRuntime *tr = sh_token_find_runtime(&ud->rt->tokens, tslot);
        if (tr && tr->manifold_copied) {
            ud->u.mlyss.wtr_copied = true;
            ud->u.mlyss.wtr_ranged = tr->manifold_ranged;
            ud->u.mlyss.wtr_copied_id = tr->manifold_copied_id;
            if (ud->p[12] > 0.0) {
                for (int32_t i = 0; i < b->ally_count; i++) {
                    int32_t aslot = b->ally_slots[i];
                    if (b->units[aslot].id == tr->manifold_copied_id && t6_is_rhine(ud->rt, aslot)) {
                        sh_kit_grant_sp(ud->rt, uslot, ud->p[12], SH_SP_REASON_GRANT);
                        break;
                    }
                }
            }
        }
        ShSkillRuntime *sk = sh_kit_skill_rt(ud->rt, uslot);
        if (sk && sk->active) mlyss_buff_manifolds(b, u, ud, sk->time_left);
    }
}

static void mlyss_s1_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    sh_kit_begin_dp_gen(ud->rt, u->slot, ud->p[2], ud->ip[0], ud->p[3]);
    mlyss_buff_manifolds(b, u, ud, sk ? sk->time_left : 15.0);
}

static void mlyss_s1_on_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (ud) sh_kit_tick_dp_gen(ud->rt, b, u->slot, dt);
}

static void mlyss_s1_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                            ShSkillEndReason reason, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (ud) sh_kit_end_dp_gen(ud->rt, b, u->slot, reason);
}

static void mlyss_s2_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    sh_kit_add_dp(b, u->slot, ud->p[4]);
    mlyss_buff_manifolds(b, u, ud, sk ? sk->time_left : 15.0);
}

static void mlyss_s3_pulse_melee(ShBattle *b, ShUnit *u, T6UnitData *ud) {
    if (!mlyss_wtr_live(b, ud) || ud->u.mlyss.wtr_ranged) return;
    int32_t ws = ud->u.mlyss.wtr_slot;
    ShUnit *w = &b->units[ws];
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, ws, SH_KIT_GRID_AROUND8, 8, true, false, false, foes, SH_MAX_ENEMIES);
    for (int32_t i = 0; i < fn; i++) {
        sh_kit_pull_toward(b, ws, foes[i], 1, SH_PULL_STOP_RADIUS);
    }
    if (w->ally_idx >= 0 && b->ally_ranges) {
        const ShAllyRange *ar = &b->ally_ranges[w->ally_idx];
        for (int32_t i = 0; i < w->blocking_count; i++) {
            int32_t es = ar->blocking[i];
            if (t6_valid_slot(b, es) && b->units[es].alive) {
                sh_kit_apply_status(b, es, u->slot, SH_STATUS_STUN, ud->p[7] + 0.1, 0.0);
            }
        }
    }
}

static void mlyss_s3_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    sh_kit_add_dp(b, u->slot, ud->p[4]);
    mlyss_buff_manifolds(b, u, ud, sk ? sk->time_left : 15.0);
    if (ud->u.mlyss.wtr_ranged) {
        if (mlyss_wtr_live(b, ud)) {
            ShUnit *w = &b->units[ud->u.mlyss.wtr_slot];
            w->hp = sh_unit_stats_fast(b, w)->max_hp;
        }
        if (ud->u.mlyss.respawn_pending) {
            mlyss_spawn_wtr(b, u, ud, ud->u.mlyss.wtr_home_r, ud->u.mlyss.wtr_home_c);
            u = t6_unit_of(ud, b);
            if (!u) return;
        }
    }
    ud->u.mlyss.pulse_acc = 0.0;
    mlyss_s3_pulse_melee(b, u, ud);
}

static void mlyss_s3_on_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    ud->u.mlyss.pulse_acc += dt;
    if (ud->u.mlyss.pulse_acc + 1e-9 >= ud->p[7]) {
        ud->u.mlyss.pulse_acc -= ud->p[7];
        mlyss_s3_pulse_melee(b, u, ud);
    }
}

static void mlyss_on_tick(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u)) return;
    double dt = (ctx && ctx->dt > 0.0) ? ctx->dt : SH_TICK;

    /* Talent 2: Rhine Lab DP cost reduction once */
    if (!ud->u.mlyss.rhine_cost_done) {
        ud->u.mlyss.rhine_cost_done = true;
        bool first_done = false;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t aslot = b->ally_slots[i];
            ShUnit *a = &b->units[aslot];
            if (a->kind != SH_KIND_OP || a->player_idx != u->player_idx || !t6_is_rhine(ud->rt, aslot)) continue;
            if (a->ally_idx >= 0 && b->ally_ranges) {
                double cut = ud->p[9] + (!first_done ? ud->p[10] : 0.0);
                first_done = true;
                b->ally_ranges[a->ally_idx].base.cost = fmax(0.0, b->ally_ranges[a->ally_idx].base.cost + cut);
            }
        }
    }

    /* Ensure Manifold exists or manage 25s respawn (adopt pre-placed spec token if present) */
    if (ud->u.mlyss.wtr_slot < 0 && !ud->u.mlyss.respawn_pending) {
        int32_t existing = -1;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t aslot = b->ally_slots[i];
            if (mlyss_is_mine_tok(b, ud, aslot) && sh_kit_unit_up(&b->units[aslot])) {
                existing = aslot;
                break;
            }
        }
        if (existing >= 0) {
            ShUnit *t = &b->units[existing];
            ud->u.mlyss.wtr_slot = existing;
            ud->u.mlyss.wtr_id = t->id;
            ud->u.mlyss.wtr_home_r = t->tile_r;
            ud->u.mlyss.wtr_home_c = t->tile_c;
            ud->u.mlyss.wtr_last_atks = t->stat_attacks;
            ud->u.mlyss.respawn_pending = false;
            const ShTokenRuntime *tr = sh_token_find_runtime(&ud->rt->tokens, existing);
            if (tr && tr->manifold_copied) {
                ud->u.mlyss.wtr_copied = true;
                ud->u.mlyss.wtr_ranged = tr->manifold_ranged;
                ud->u.mlyss.wtr_copied_id = tr->manifold_copied_id;
            }
        } else {
            mlyss_spawn_wtr(b, u, ud, -1, -1);
            u = t6_unit_of(ud, b);
            if (!u || !sh_kit_unit_up(u)) return;
        }
    } else if (ud->u.mlyss.wtr_slot >= 0 && !mlyss_wtr_live(b, ud)) {
        ud->u.mlyss.wtr_slot = -1;
        ud->u.mlyss.respawn_pending = true;
        ud->u.mlyss.respawn_at = b->time + 25.0;
    } else if (ud->u.mlyss.respawn_pending && b->time + 1e-9 >= ud->u.mlyss.respawn_at) {
        if (!t6_is_reserved_tile(b, ud->u.mlyss.wtr_home_r, ud->u.mlyss.wtr_home_c)) {
            mlyss_spawn_wtr(b, u, ud, ud->u.mlyss.wtr_home_r, ud->u.mlyss.wtr_home_c);
            u = t6_unit_of(ud, b);
            if (!u || !sh_kit_unit_up(u)) return;
        } else {
            ud->u.mlyss.respawn_at = b->time + 1.0;
        }
    }

    /* Sync Manifold copy state & ranged bind during S3 */
    if (mlyss_wtr_live(b, ud)) {
        int32_t ws = ud->u.mlyss.wtr_slot;
        const ShTokenRuntime *tr = sh_token_find_runtime(&ud->rt->tokens, ws);
        if (tr && tr->manifold_copied) {
            ud->u.mlyss.wtr_copied = true;
            ud->u.mlyss.wtr_ranged = tr->manifold_ranged;
            ud->u.mlyss.wtr_copied_id = tr->manifold_copied_id;
        }
        ShUnit *w = &b->units[ws];
        if (ud->is_default_skill && sh_kit_skill_active(ud->rt, u->slot) &&
            ud->u.mlyss.wtr_ranged && ud->p[8] > 0.0 && w->stat_attacks > ud->u.mlyss.wtr_last_atks) {
            ud->u.mlyss.wtr_last_atks = w->stat_attacks;
            int32_t tgt = -1;
            if (sh_kit_pick_n_targets(b, ws, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, &tgt) > 0) {
                sh_kit_apply_status(b, tgt, u->slot, SH_STATUS_BIND, ud->p[8], 0.0);
            }
        }
        /* S2 melee eco regen/protect & ranged double-hit */
        if (ud->skill_choice == 2) {
            ud->u.mlyss.eco_acc += dt;
            if (ud->u.mlyss.eco_acc + 1e-9 >= 0.25) {
                ud->u.mlyss.eco_acc = 0.0;
                bool sk_on = sh_kit_skill_active(ud->rt, u->slot);
                if (w->ally_idx >= 0 && b->ally_ranges) {
                    b->ally_ranges[w->ally_idx].profile.multi_hit = (sk_on && ud->u.mlyss.wtr_ranged) ? 2 : 1;
                }
                if (sk_on && ud->u.mlyss.wtr_copied && !ud->u.mlyss.wtr_ranged) {
                    if (ud->p[5] > 0.0) {
                        ShKitBuffSpec eb; memset(&eb, 0, sizeof(eb));
                        eb.hp_regen_ratio = ud->p[5]; eb.refresh = SH_REFRESH_REPLACE;
                        sh_kit_add_timed_buff(b, ws, u->slot, "mlyss:eco", 0.4, &eb);
                    }
                    if (ud->p[6] > 0.0) sh_kit_apply_protect(b, ws, ud->p[6], 0.4, u->slot);
                }
            }
        }
    }
}

static void mlyss_on_damaged(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u) || !ctx || !t6_valid_slot(b, ctx->target_slot)) return;
    if (b->units[ctx->target_slot].side != SH_SIDE_ENEMY || !(ctx->amount > 0.0)) return;
    /* Module TAC-D: Erosion rider (12% of damage dealt by Muelsyse or Manifolds) */
    if (ud->p[14] > 0.0 && !ud->u.mlyss.in_erosion && ctx->dmg_type != SH_DMG_ELEMENTAL) {
        if (ctx->source_slot == u->slot || mlyss_is_mine_tok(b, ud, ctx->source_slot)) {
            ud->u.mlyss.in_erosion = true;
            sh_kit_deal_elem(b, ctx->source_slot, ctx->target_slot, SH_ELEM_EROSION,
                             ctx->amount * ud->p[14], 0.0, SH_DMG_ELEMENTAL, NULL);
            ud->u.mlyss.in_erosion = false;
        }
    }
}

static void mlyss_on_elem_burst(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u) || !ctx || ctx->elem_id != SH_ELEM_EROSION) return;
    if (!t6_valid_slot(b, ctx->target_slot) || b->units[ctx->target_slot].side != SH_SIDE_ENEMY) return;
    if (!(ud->p[15] > 0.0) && !(ud->p[16] > 0.0)) return;
    const ShUnit *e = &b->units[ctx->target_slot];
    bool in_r = t6_enemy_in_unit_range(b, u, e);
    if (!in_r && mlyss_wtr_live(b, ud)) in_r = t6_enemy_in_unit_range(b, &b->units[ud->u.mlyss.wtr_slot], e);
    if (!in_r) return;
    if (ud->p[15] > 0.0 && e->alive) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ELEMENTAL, ud->p[15]);
        o.bypass_dodge = true;
        o.is_talent = true;
        sh_kit_deal_damage(b, u->slot, ctx->target_slot, &o);
    }
}

static bool kit_mlyss(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    T6UnitData *ud = t6_alloc_unit(ctx);
    if (!ud) return false;
    ud->skill_choice = t6_skill_choice(ctx, "skchr_mlyss_1", "skchr_mlyss_2", "skchr_mlyss_3", 3);
    ud->is_default_skill = (ud->skill_choice == 3);

    ud->p[0]  = sh_kit_bb_lookup(ctx->skill_bb, "atk", 0.70);
    ud->p[1]  = sh_kit_bb_lookup(ctx->skill_bb, "attack_speed", 35.0);
    ud->p[2]  = fmax(0.1, sh_kit_bb_lookup(ctx->skill_bb, "interval", 1.364));
    ud->ip[0] = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "fake_cost", 11.0));
    ud->p[3]  = sh_kit_bb_lookup(ctx->skill_bb, "cost", 1.0);
    ud->p[4]  = sh_kit_bb_lookup(ctx->skill_bb, "cost", 15.0);
    ud->p[5]  = sh_kit_bb_lookup(ctx->skill_bb, "hp_recovery_per_sec_by_max_hp_ratio", 0.05);
    ud->p[6]  = sh_kit_bb_lookup(ctx->skill_bb, "damage_resistance", 0.15);
    ud->p[7]  = fmax(0.2, sh_kit_bb_lookup(ctx->skill_bb, "interval", 2.0));
    ud->p[8]  = ud->is_default_skill ? sh_kit_bb_lookup(ctx->skill_bb, "duration", 1.5) : 0.0;
    ud->p[9]  = sh_kit_talent_bb(u, 1, "cost", -1.0);
    ud->p[10] = sh_kit_talent_bb(u, 1, "runtime_cost", -1.0);
    ud->p[12] = sh_kit_module_bb(u, "sp", 0.0);
    ud->p[14] = sh_kit_module_bb(u, "ep_damage_ratio", 0.0);
    ud->p[15] = sh_kit_module_bb(u, "atk_scale", 0.0);
    ud->p[16] = sh_kit_module_bb(u, "burst_sp", 0.0);
    ud->u.mlyss.wtr_slot = -1;
    ud->u.mlyss.wtr_id = -1;

    if (ud->skill_choice == 1) {
        ShKitBuffSpec sb; memset(&sb, 0, sizeof(sb));
        sb.atk_pct = ud->p[0]; sb.aspd = ud->p[1];
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 30.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 15.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "duration", 15.0),
                                    &sb, mlyss_s1_on_start, mlyss_s1_on_end, mlyss_s1_on_tick, ud);
    } else if (ud->skill_choice == 2) {
        ShKitBuffSpec sb; memset(&sb, 0, sizeof(sb));
        sb.atk_pct = ud->p[0];
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 35.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 20.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "duration", 15.0),
                                    &sb, mlyss_s2_on_start, NULL, NULL, ud);
    } else {
        ShKitBuffSpec sb; memset(&sb, 0, sizeof(sb));
        sb.atk_pct = ud->p[0];
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 35.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 20.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "duration", 15.0),
                                    &sb, mlyss_s3_on_start, NULL, mlyss_s3_on_tick, ud);
    }

    t6_hook_on(ctx->rt, u->slot, SH_HOOK_TICK, mlyss_on_tick, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_DAMAGED, mlyss_on_damaged, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_ELEMENT_BURST, mlyss_on_elem_burst, ud, 0);
    return true;
}

/* =========================================================================
 * 12. Rosmontis / Rosmon (chess_char_6_12_a / char_391_rosmon)
 *     S1: Instant attack-SP extra Arts hit on main + splash;
 *     S2: Duration ATK+/BAT+, splash radius 1.5, extra aftershocks + stun proc (default);
 *     S3: Duration ATK+/BAT*0.5, 2 blocked targets + spawns 2 Tactical Equipment;
 *     T1: Annihilation Gear (permanent flat DEF ignore);
 *     T2: Stable Perception (deploy -> +ATK% to self and random Caster ally).
 * ========================================================================= */

static void rosmon_s1_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                                bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, &tgt) > 0) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, ud->p[0]);
        o.is_skill = true;
        sh_kit_deal_splash(b, u->slot, b->units[tgt].x, b->units[tgt].y, 0.9, &o, false, true, 0, NULL);
    }
}

static void rosmon_s2_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    t6_save_profile(ud, b, u);
    if (u->ally_idx >= 0 && b->ally_ranges) {
        double r = b->ally_ranges[u->ally_idx].profile.splash_radius;
        ud->u.rosmon.saved_r = r > 0.0 ? r : 0.9;
        b->ally_ranges[u->ally_idx].profile.splash_radius = fmax(ud->u.rosmon.saved_r, ROSMON_S2_SPLASH);
    }
    ud->u.rosmon.shock_times = 2 + ud->ip[0];
}

static void rosmon_s2_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                                bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, &tgt) <= 0) return;
    double tx = b->units[tgt].x, ty = b->units[tgt].y;
    double rad = ROSMON_S2_SPLASH;
    /* Extra aftershocks at 0.5x ATK each */
    int32_t shocks = ud->u.rosmon.shock_times;
    for (int32_t k = 0; k < shocks; k++) {
        int32_t foes[SH_MAX_ENEMIES];
        int32_t fn = sh_kit_enemies_in_radius(b, u->slot, tx, ty, rad, false, true, false, foes, SH_MAX_ENEMIES);
        for (int32_t i = 0; i < fn; i++) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 0.5);
            o.is_skill = true;
            o.is_splash = true;
            sh_kit_deal_damage(b, u->slot, foes[i], &o);
            if (b->units[foes[i]].alive && ud->p[2] > 0.0 && sh_rng_chance(&b->rng, ud->p[1])) {
                sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_STUN, ud->p[2], 0.0);
            }
        }
    }
}

static void rosmon_s2_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                             ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (ud) t6_restore_profile(ud, b, u);
}

static void rosmon_s3_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    t6_save_profile(ud, b, u);
    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.no_attack = true;
    }
    int32_t uslot = ud->slot;
    ShDir udir = (ShDir)u->dir;
    ud->u.rosmon.gear_cnt = 0;
    for (int32_t i = 0; i < 2; i++) {
        int32_t gs = sh_kit_spawn_token(ud->rt, uslot, "token_10012_rosmon_shield", -1, -1, udir, NULL);
        if (gs >= 0 && ud->u.rosmon.gear_cnt < 4) {
            ud->u.rosmon.gears[ud->u.rosmon.gear_cnt++] = gs;
        }
    }
}

static void rosmon_s3_on_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *user_data) {
    (void)sk; (void)dt;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u || !sh_kit_unit_up(u) || !t6_can_act(b, u)) return;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    if ((us->flags & SH_FLAG_DISARM) || u->atk_cd > 1e-9) return;
    /* S3: blocked enemies in range only, up to attack@max_target (2) */
    int32_t all[SH_MAX_ENEMIES];
    int32_t an = sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, SH_MAX_ENEMIES, false, true, all);
    int32_t picked[4];
    int32_t pn = 0;
    int32_t max_t = ud->ip[1] > 0 ? ud->ip[1] : 2;
    if (max_t > 4) max_t = 4;
    for (int32_t i = 0; i < an && pn < max_t; i++) {
        if (b->units[all[i]].blocked_by >= 0) picked[pn++] = all[i];
    }
    if (pn <= 0) return;
    u->atk_cd = us->interval;
    u->stat_attacks++;
    double rad = (u->ally_idx >= 0 && b->ally_ranges && b->ally_ranges[u->ally_idx].profile.splash_radius > 0.0)
                 ? b->ally_ranges[u->ally_idx].profile.splash_radius : 0.9;
    for (int32_t i = 0; i < pn; i++) {
        int32_t ts = picked[i];
        if (!b->units[ts].alive) continue;
        double tx = b->units[ts].x, ty = b->units[ts].y;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 1.0);
        o.is_attack = true;
        sh_kit_deal_splash(b, u->slot, tx, ty, rad, &o, false, true, 0, NULL);
        /* Flinger aftershock (0.5x ATK) */
        ShKitDmgOpts o2;
        sh_kit_dmg_opts_default(&o2, SH_DMG_PHYS, 0.5);
        o2.is_splash = true;
        sh_kit_deal_splash(b, u->slot, tx, ty, rad, &o2, false, true, 0, NULL);
    }
}

static void rosmon_s3_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                             ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (ud) t6_restore_profile(ud, b, u);
}

static void rosmon_on_tick(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    (void)ctx;
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u)) return;

    /* Talent 2: Stable Perception on first tick/deploy */
    if (!ud->u.rosmon.stable_done && ud->p[4] != 0.0) {
        ud->u.rosmon.stable_done = true;
        int32_t casters[SH_MAX_ALLIES];
        int32_t cn = 0;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t aslot = b->ally_slots[i];
            const ShUnit *a = &b->units[aslot];
            if (!sh_kit_unit_up(a) || a->kind != SH_KIND_OP || a->player_idx != u->player_idx) continue;
            if (aslot == u->slot) continue;
            const ShAttackProfile *ap = sh_unit_profile_ro(b, a);
            ShSubProf sp = ud->rt->states[aslot].subprof;
            bool is_caster = (sp == SH_SUBPROF_CHAIN || sp == SH_SUBPROF_DRONE || sp == SH_SUBPROF_MYSTIC) ||
                             (ap && ap->ranged && ap->dmg_type == SH_DMG_ARTS && !ap->is_heal);
            if (is_caster) casters[cn++] = aslot;
        }
        int32_t pick = sh_kit_pick_random_target(b, casters, cn);
        if (pick >= 0) {
            ShKitBuffSpec sb; memset(&sb, 0, sizeof(sb));
            sb.atk_pct = ud->p[4]; sb.duration = INFINITY;
            sh_kit_add_buff(b, u->slot, u->slot, "rosmon:stable", &sb);
            sh_kit_add_buff(b, pick, u->slot, "rosmon:stable", &sb);
        }
    }
}

static bool kit_rosmon(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T6UnitData *ud = t6_alloc_unit(ctx);
    if (!ud) return false;
    ud->skill_choice = t6_skill_choice(ctx, "skchr_rosmon_1", "skchr_rosmon_2", "skchr_rosmon_3", 2);
    ud->is_default_skill = (ud->skill_choice == 2);

    ud->p[0]  = sh_kit_bb_lookup(ctx->skill_bb, "extra_atk_scale", 1.8);
    ud->p[1]  = sh_kit_bb_lookup(ctx->skill_bb, "attack@prob", 0.20);
    ud->p[2]  = sh_kit_bb_lookup(ctx->skill_bb, "attack@stun", 1.5);
    ud->ip[0] = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "add_times", 2.0));
    ud->p[3]  = sh_kit_talent_bb(u, 0, "def_penetrate_fixed", 160.0);
    ud->p[4]  = sh_kit_talent_bb(u, 1, "atk", 0.08);

    if (ud->p[3] > 0.0) {
        ShKitBuffSpec pb; memset(&pb, 0, sizeof(pb));
        pb.def_ignore_flat = ud->p[3]; pb.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "rosmon:pierce", &pb);
    }

    if (ud->skill_choice == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                   sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 3.0),
                                   sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 0.0),
                                   true, NULL, rosmon_s1_on_attack, ud);
    } else if (ud->skill_choice == 3) {
        ud->ip[1] = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "attack@max_target", 2.0));
        if (ud->ip[1] < 1) ud->ip[1] = 2;
        ShKitBuffSpec sb; memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb_lookup(ctx->skill_bb, "atk", 0.75);
        sb.bat_pct = t6_bat_of(sh_kit_bb_lookup(ctx->skill_bb, "base_attack_time", -0.5), t6_unit_bat(b, u), true);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 60.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 30.0),
                                    t6_dur(ctx->skill_bb, 30.0),
                                    &sb, rosmon_s3_on_start, rosmon_s3_on_end, rosmon_s3_on_tick, ud);
    } else {
        ShKitBuffSpec sb; memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb_lookup(ctx->skill_bb, "atk", 0.55);
        sb.bat_pct = t6_bat_of(sh_kit_bb_lookup(ctx->skill_bb, "base_attack_time", 0.5), t6_unit_bat(b, u), false);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(
            ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 50.0),
            sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 30.0),
            sh_kit_bb_lookup(ctx->skill_bb, "duration", 40.0),
            &sb, rosmon_s2_on_start, rosmon_s2_on_end, NULL, ud);
        if (sk) sk->on_attack = rosmon_s2_on_attack;
    }

    t6_hook_on(ctx->rt, u->slot, SH_HOOK_TICK, rosmon_on_tick, ud, 0);
    return true;
}

/* =========================================================================
 * 13. Exusiai the New Covenant / Angel2 (chess_char_6_13_a / char_1041_angel2)
 *     S1: Ammo (8) priority fly; manual stop dumps remaining bullets randomly;
 *     S2: Ammo (10) steals ASPD from highest-aggro ally + decaying barrier + extra ammo (default);
 *     S3: Ammo (50) 5-hit burst consuming 5 ammo + Delivery Coordinate airstrike;
 *     T1: Firepower Radio (on any ally ammoUsed: self heal + prob airstrike bombardment);
 *     T2: Gun Covenant (aura +ATK% to ammo-skill ops, *mult for Laterano);
 *     Module: HP > 80% -> +SP/s.
 * ========================================================================= */

static void angel2_add_decay_shield(ShBattle *b, T6UnitData *ud, int32_t tgt_slot,
                                    double total, double dur) {
    if (!(total > 0.0) || !t6_valid_slot(b, tgt_slot)) return;
    sh_kit_add_shield(b, tgt_slot, ud->slot, "angel2:barrier", total, dur > 0.0 ? dur : INFINITY, 0u);
    if (dur > 0.0) {
        for (int32_t i = 0; i < 4; i++) {
            if (!ud->u.angel2.shields[i].active || ud->u.angel2.shields[i].unit_slot == tgt_slot) {
                ud->u.angel2.shields[i].active = true;
                ud->u.angel2.shields[i].unit_slot = tgt_slot;
                ud->u.angel2.shields[i].unit_id = b->units[tgt_slot].id;
                ud->u.angel2.shields[i].total = total;
                ud->u.angel2.shields[i].dur = dur;
                ud->u.angel2.shields[i].left = dur;
                ud->u.angel2.shields[i].acc = 0.0;
                break;
            }
        }
    }
}

static void angel2_fire_radio(ShBattle *b, ShUnit *u, T6UnitData *ud, int32_t consumer_slot) {
    if (!sh_kit_unit_up(u)) return;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    if (ud->p[6] > 0.0) {
        sh_heal_unit(b, u->slot, u->slot, us->max_hp * ud->p[6], true);
    }
    if (!(ud->p[7] > 0.0) || !(ud->p[8] > 0.0) || !sh_rng_chance(&b->rng, ud->p[7])) return;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, consumer_slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, &tgt) <= 0) return;
    double amt = us->atk * ud->p[8];
    /* Count already scheduled bombs this tick for 0.1s staggering */
    int32_t same_tick = 0;
    for (int32_t i = 0; i < 16; i++) {
        if (ud->u.angel2.bombs[i].active && ud->u.angel2.bombs[i].tgt_slot == tgt) same_tick++;
    }
    if (same_tick == 0) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 0.0);
        o.flat_amount = amt;
        o.is_skill = true;
        o.is_splash = true;
        sh_kit_deal_splash(b, u->slot, b->units[tgt].x, b->units[tgt].y,
                           ANGEL2_BOMB_RAD, &o, true, false, 0, NULL);
    } else {
        for (int32_t i = 0; i < 16; i++) {
            if (!ud->u.angel2.bombs[i].active) {
                ud->u.angel2.bombs[i].active = true;
                ud->u.angel2.bombs[i].at = b->time + (double)same_tick * ANGEL2_BOMB_GAP;
                ud->u.angel2.bombs[i].tgt_slot = tgt;
                ud->u.angel2.bombs[i].tgt_id = b->units[tgt].id;
                ud->u.angel2.bombs[i].x = b->units[tgt].x;
                ud->u.angel2.bombs[i].y = b->units[tgt].y;
                ud->u.angel2.bombs[i].amt = amt;
                break;
            }
        }
    }
}

static void angel2_s1_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                                bool *io_no_ammo, void *user_data) {
    (void)io_no_ammo;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !sk) return;
    ud->u.angel2.s1_left = sk->ammo_left - 1;
    t6_emit_ammo_used(b, ud->rt->bus, u->slot, ud->u.angel2.s1_left);
}

static void angel2_s1_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                             ShSkillEndReason reason, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    int32_t left = ud->u.angel2.s1_left;
    ud->u.angel2.s1_left = 0;
    if (reason != SH_SK_END_MANUAL || !u->alive || left <= 0) return;
    int32_t foes[SH_MAX_ENEMIES];
    for (int32_t i = 0; i < left; i++) {
        int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
        int32_t pick = sh_kit_pick_random_target(b, foes, fn);
        if (pick < 0) break;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, ud->p[0]);
        o.is_attack = true;
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, pick, &o);
        t6_emit_ammo_used(b, ud->rt->bus, u->slot, left - i - 1);
    }
}

static void angel2_s2_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    angel2_add_decay_shield(b, ud, u->slot, us->max_hp * ud->p[3], ud->p[4]);
    ud->u.angel2.victim_slot = -1;
    ud->u.angel2.victim_id = -1;
    if (ud->p[2] > 0.0) {
        int32_t allies[SH_MAX_ALLIES];
        int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, true, true, allies, SH_MAX_ALLIES);
        /* Highest aggro: highest taunt, then latest deploy_seq */
        int32_t best = -1;
        for (int32_t i = 0; i < an; i++) {
            ShUnit *a = &b->units[allies[i]];
            if (best < 0) { best = allies[i]; continue; }
            ShUnit *bv = &b->units[best];
            double ta = sh_unit_stats_fast(b, a)->taunt;
            double tb = sh_unit_stats_fast(b, bv)->taunt;
            if (ta > tb + 1e-9 || (fabs(ta - tb) <= 1e-9 && a->deploy_seq > bv->deploy_seq)) {
                best = allies[i];
            }
        }
        if (best >= 0) {
            ud->u.angel2.victim_slot = best;
            ud->u.angel2.victim_id = b->units[best].id;
            ShKitBuffSpec sb1; memset(&sb1, 0, sizeof(sb1));
            sb1.aspd = -ud->p[2]; sb1.duration = INFINITY; sb1.visible = true;
            sh_kit_add_buff(b, best, u->slot, "angel2:stolen", &sb1);
            ShKitBuffSpec sb2; memset(&sb2, 0, sizeof(sb2));
            sb2.aspd = ud->p[2]; sb2.duration = INFINITY;
            sh_kit_add_buff(b, u->slot, u->slot, "angel2:steal", &sb2);
            angel2_add_decay_shield(b, ud, best, sh_unit_stats_fast(b, &b->units[best])->max_hp * ud->p[3], ud->p[4]);
            if (ud->ip[0] > 0 && sk && sk->active && sk->kind == SH_SK_AMMO) sk->ammo_left += ud->ip[0];
        }
    }
}

static void angel2_s2_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                                bool *io_no_ammo, void *user_data) {
    (void)sk; (void)b; (void)u; (void)io_no_ammo; (void)user_data;
    /* Bullet 1 AMMO_USED is already emitted by kits_shared.c rt_on_attack */
}

static void angel2_s2_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                             ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    if (ud->u.angel2.victim_slot >= 0 && t6_valid_slot(b, ud->u.angel2.victim_slot)) {
        sh_kit_remove_buff_tag(b, ud->u.angel2.victim_slot, "angel2:stolen");
    }
    ud->u.angel2.victim_slot = -1;
    ud->u.angel2.victim_id = -1;
    sh_kit_remove_buff_tag(b, u->slot, "angel2:steal");
    if (sk && ud->ip[3] > 0) sk->ammo_max = ud->ip[3];
}

static void angel2_place_coord(ShBattle *b, ShUnit *u, T6UnitData *ud) {
    ud->u.angel2.want_coord = false;
    if (ud->u.angel2.coord_slot >= 0 && t6_valid_slot(b, ud->u.angel2.coord_slot) &&
        b->units[ud->u.angel2.coord_slot].id == ud->u.angel2.coord_id &&
        b->units[ud->u.angel2.coord_slot].alive) {
        return;
    }
    int32_t cs = sh_kit_spawn_token(ud->rt, u->slot, "token_10056_angel2_target", -1, -1, (ShDir)u->dir, NULL);
    if (cs >= 0) {
        ud->u.angel2.coord_slot = cs;
        ud->u.angel2.coord_id = b->units[cs].id;
    }
}

static void angel2_s3_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    t6_save_profile(ud, b, u);
    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.multi_hit = 5;
    }
    if (ud->u.angel2.want_coord) {
        angel2_place_coord(b, u, ud);
        u = t6_unit_of(ud, b);
        if (!u) return;
    }
    int32_t cs = ud->u.angel2.coord_slot;
    if (cs >= 0 && t6_valid_slot(b, cs) && b->units[cs].id == ud->u.angel2.coord_id && b->units[cs].alive) {
        double cx = (double)b->units[cs].tile_c, cy = (double)b->units[cs].tile_r;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, ud->p[5]);
        o.is_skill = true;
        o.is_splash = true;
        sh_kit_deal_splash(b, u->slot, cx, cy, ANGEL2_AIRSTRIKE_RAD, &o, true, false, 0, NULL);
    }
}

static void angel2_s3_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                                bool *io_no_ammo, void *user_data) {
    (void)io_no_ammo;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !sk) return;
    /* Bullet 1 AMMO_USED is emitted by kits_shared.c; emit bullets 2..5 here */
    for (int32_t i = 1; i < 5 && sk->ammo_left > 1; i++) {
        sk->ammo_left--;
        t6_emit_ammo_used(b, ud->rt->bus, u->slot, sk->ammo_left - 1);
    }
}

static void angel2_s3_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                             ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (ud) t6_restore_profile(ud, b, u);
}

static void angel2_on_ammo_used(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u) || !ctx || !t6_valid_slot(b, ctx->unit_slot)) return;
    if (b->units[ctx->unit_slot].side != SH_SIDE_ALLY) return;
    angel2_fire_radio(b, u, ud, ctx->unit_slot);
}

static void angel2_on_tick(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u)) return;
    double dt = (ctx && ctx->dt > 0.0) ? ctx->dt : SH_TICK;

    /* Scheduled staggered Firepower Radio bombs */
    for (int32_t i = 0; i < 16; i++) {
        if (!ud->u.angel2.bombs[i].active) continue;
        if (b->time + 1e-9 >= ud->u.angel2.bombs[i].at) {
            ud->u.angel2.bombs[i].active = false;
            int32_t ts = ud->u.angel2.bombs[i].tgt_slot;
            double x = ud->u.angel2.bombs[i].x, y = ud->u.angel2.bombs[i].y;
            if (t6_valid_slot(b, ts) && b->units[ts].id == ud->u.angel2.bombs[i].tgt_id && b->units[ts].alive) {
                x = b->units[ts].x; y = b->units[ts].y;
            }
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 0.0);
            o.flat_amount = ud->u.angel2.bombs[i].amt;
            o.is_skill = true;
            o.is_splash = true;
            sh_kit_deal_splash(b, u->slot, x, y, ANGEL2_BOMB_RAD, &o, true, false, 0, NULL);
        }
    }

    /* Decaying barriers */
    uint32_t bkh = sh_key_hash("angel2:barrier");
    for (int32_t i = 0; i < 4; i++) {
        if (!ud->u.angel2.shields[i].active) continue;
        ud->u.angel2.shields[i].left -= dt;
        ud->u.angel2.shields[i].acc += dt;
        int32_t uslot = ud->u.angel2.shields[i].unit_slot;
        if (ud->u.angel2.shields[i].left <= 0.0 || !t6_valid_slot(b, uslot) ||
            b->units[uslot].id != ud->u.angel2.shields[i].unit_id || !b->units[uslot].alive) {
            ud->u.angel2.shields[i].active = false;
            continue;
        }
        if (ud->u.angel2.shields[i].acc + 1e-9 >= 0.5) {
            ud->u.angel2.shields[i].acc -= 0.5;
            int32_t bidx = sh_unit_find_buff(b, &b->units[uslot], bkh);
            if (bidx >= 0) {
                ShBuff *bf = &b->buff_pool[b->units[uslot].buff_ids[bidx]];
                double dec = (ud->u.angel2.shields[i].total * 0.5) / ud->u.angel2.shields[i].dur;
                bf->shield = fmax(0.0, bf->shield - dec);
                sh_unit_mark_dirty(&b->units[uslot]);
            }
        }
    }

    /* S3 coordinate placement on first enemy in range */
    if (ud->skill_choice == 3 && ud->u.angel2.want_coord) {
        int32_t foes[8];
        if (sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, 8) > 0) {
            angel2_place_coord(b, u, ud);
            u = t6_unit_of(ud, b);
            if (!u || !sh_kit_unit_up(u)) return;
        }
    }

    /* Talent 2: Gun Covenant aura (0.5s) */
    if (ud->p[9] != 0.0) {
        ud->u.angel2.cov_acc += dt;
        if (ud->u.angel2.cov_acc + 1e-9 >= 0.5) {
            ud->u.angel2.cov_acc = 0.0;
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t aslot = b->ally_slots[i];
                const ShUnit *a = &b->units[aslot];
                if (!sh_kit_unit_up(a) || a->kind != SH_KIND_OP) continue;
                ShSkillRuntime *ask = sh_kit_skill_rt(ud->rt, aslot);
                if (!ask || ask->kind != SH_SK_AMMO) continue;
                ShKitBuffSpec cb; memset(&cb, 0, sizeof(cb));
                cb.atk_pct = ud->p[9] * (t6_is_laterano(b, ud->rt, aslot) ? ud->p[10] : 1.0);
                cb.refresh = SH_REFRESH_REPLACE;
                sh_kit_add_timed_buff(b, aslot, u->slot, "angel2:covenant", 0.75, &cb);
            }
        }
    }

    /* Module: HP > thr -> +SP/s */
    if (ud->p[12] > 0.0) {
        ud->u.angel2.calm_acc += dt;
        if (ud->u.angel2.calm_acc + 1e-9 >= 0.25) {
            ud->u.angel2.calm_acc = 0.0;
            const ShUnitStats *us = sh_unit_stats_fast(b, u);
            if (us->max_hp > 0.0 && (u->hp / us->max_hp) > ud->p[11]) {
                ShKitBuffSpec cb; memset(&cb, 0, sizeof(cb));
                cb.sp_recovery_flat = ud->p[12]; cb.refresh = SH_REFRESH_REPLACE;
                sh_kit_add_timed_buff(b, u->slot, u->slot, "angel2:calm", 0.4, &cb);
            }
        }
    }
}

static bool kit_angel2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T6UnitData *ud = t6_alloc_unit(ctx);
    if (!ud) return false;
    ud->skill_choice = t6_skill_choice(ctx, "skchr_angel2_1", "skchr_angel2_2", "skchr_angel2_3", 2);
    ud->is_default_skill = (ud->skill_choice == 2);

    ud->p[0]  = sh_kit_bb_lookup(ctx->skill_bb, "attack@atk_scale", 1.35);
    ud->p[2]  = sh_kit_bb_lookup(ctx->skill_bb, "steal", 35.0);
    ud->ip[0] = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "addtional_ammo_each", 6.0));
    ud->p[3]  = sh_kit_bb_lookup(ctx->skill_bb, "shield_max_hp_ratio", 0.80);
    ud->p[4]  = sh_kit_bb_lookup(ctx->skill_bb, "shield_max_duration", 30.0);
    ud->p[5]  = sh_kit_bb_lookup(ctx->skill_bb, "attack@cannon_atk_scale", 2.5);
    ud->p[6]  = sh_kit_talent_bb(u, 0, "hp_ratio", 0.03);
    ud->p[7]  = sh_kit_talent_bb(u, 0, "prob", 0.25);
    ud->p[8]  = sh_kit_talent_bb(u, 0, "aoe_atk_scale", sh_kit_talent_bb(u, 0, "damage_scale", 1.4));
    ud->p[9]  = sh_kit_talent_bb(u, 1, "atk", 0.12);
    ud->p[10] = sh_kit_talent_bb(u, 1, "mult", 1.5);
    ud->p[11] = sh_kit_trait_bb(u, "angel2_tr[e].hp_ratio", 0.80);
    ud->p[12] = sh_kit_trait_bb(u, "angel2_tr[e].sp_recovery_per_sec",
                                sh_kit_trait_bb(u, "sp_recovery_per_sec", 0.0));

    ud->u.angel2.victim_slot = -1;
    ud->u.angel2.coord_slot = -1;
    ud->u.angel2.want_coord = (ud->skill_choice == 3);

    if (ud->skill_choice == 1) {
        int32_t ammo = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "attack@trigger_time", 8.0));
        if (ammo < 1) ammo = 8;
        ShKitBuffSpec sb; memset(&sb, 0, sizeof(sb));
        sb.atk_scale_mul = ud->p[0];
        sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 18.0),
                                sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 10.0),
                                ammo, &sb, NULL, angel2_s1_on_end, angel2_s1_on_attack, ud);
    } else if (ud->skill_choice == 3) {
        int32_t ammo = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "attack@trigger_time", 50.0));
        if (ammo < 5) ammo = 50;
        ShKitBuffSpec sb; memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb_lookup(ctx->skill_bb, "atk", 0.90);
        sb.atk_scale_mul = ud->p[0];
        sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 40.0),
                                sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 25.0),
                                ammo, &sb, angel2_s3_on_start, angel2_s3_on_end, angel2_s3_on_attack, ud);
    } else {
        int32_t ammo = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "attack@trigger_time", 10.0));
        if (ammo < 1) ammo = 10;
        ud->ip[3] = ammo;
        ShKitBuffSpec sb; memset(&sb, 0, sizeof(sb));
        sb.bat_pct = t6_bat_of(sh_kit_bb_lookup(ctx->skill_bb, "base_attack_time", -0.2), t6_unit_bat(b, u), false);
        sb.atk_scale_mul = ud->p[0];
        sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 25.0),
                                sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 15.0),
                                ammo, &sb, angel2_s2_on_start, angel2_s2_on_end, angel2_s2_on_attack, ud);
    }

    t6_hook_on(ctx->rt, u->slot, SH_HOOK_TICK, angel2_on_tick, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_AMMO_USED, angel2_on_ammo_used, ud, 0);
    return true;
}

/* =========================================================================
 * 14. Lumen (chess_char_6_14_a / char_4042_lumen)
 *     S1: Instant heal + 1.5-radius HoT rain (4s);
 *     S2: 2-charge multi-heal; full-charge also cleanses abnormal statuses;
 *     S3: Ammo (4) ATK/ASPD+; heals & cleanses abnormal allies (even at full HP),
 *         consuming ammo ONLY on abnormal cleanses (default);
 *     T1: Mortal Wish (healed allies gain Resist, longer if HP > 75%);
 *     T2: Emergency Handling (ally gets abnormal in range -> instant heal, 12s CD);
 *     Module: taunt -1 & permanent Resist.
 * ========================================================================= */

static int32_t lumen_pick_abnormal_ally(const ShBattle *b, const ShUnit *u) {
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, false, allies, SH_MAX_ALLIES);
    int32_t best = -1;
    double best_r = 2.0;
    for (int32_t i = 0; i < an; i++) {
        const ShUnit *a = &b->units[allies[i]];
        if (!sh_kit_has_abnormal(b, a)) continue;
        double mhp = sh_unit_stats_fast(b, (ShUnit *)a)->max_hp;
        double r = mhp > 0.0 ? a->hp / mhp : 1.0;
        if (best < 0 || r < best_r - 1e-9 || (fabs(r - best_r) <= 1e-9 && a->deploy_seq < b->units[best].deploy_seq)) {
            best = allies[i];
            best_r = r;
        }
    }
    return best;
}

static void lumen_s1_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    int32_t healed_s[2];
    int32_t hn = 0;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    sh_kit_heal_lowest(b, u->slot, 0.0, true, 1, us->atk, false, 0.0, false, 1.0, healed_s, &hn);
    int32_t tgt = hn > 0 ? healed_s[0] : u->slot;
    int32_t near[SH_MAX_ALLIES];
    int32_t nn = sh_kit_allies_in_radius(b, u->slot, b->units[tgt].x, b->units[tgt].y, 1.5,
                                         false, false, near, SH_MAX_ALLIES);
    double amt = us->atk * ud->p[1];
    for (int32_t i = 0; i < nn; i++) {
        ShUnit *a = &b->units[near[i]];
        if (a->kind == SH_KIND_DEVICE || (sh_unit_stats_fast(b, a)->flags & SH_FLAG_NO_HEAL)) continue;
        for (int32_t k = 0; k < 16; k++) {
            if (!ud->u.lumen.rains[k].active || ud->u.lumen.rains[k].slot == near[i]) {
                ud->u.lumen.rains[k].active = true;
                ud->u.lumen.rains[k].slot = near[i];
                ud->u.lumen.rains[k].id = a->id;
                ud->u.lumen.rains[k].left = ud->p[2];
                ud->u.lumen.rains[k].iv = ud->p[3];
                ud->u.lumen.rains[k].acc = 0.0;
                ud->u.lumen.rains[k].amt = amt;
                break;
            }
        }
    }
}

static void lumen_s2_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    bool full = (sk && sk->max_charges > 1 && sk->charges >= sk->max_charges - 1);
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    int32_t max_t = ud->ip[0];
    int32_t healed[SH_MAX_ALLIES];
    int32_t hn = 0;
    sh_kit_heal_lowest(b, u->slot, 0.0, true, max_t, us->atk * ud->p[0], false, 0.0, false, 0.999999, healed, &hn);
    if (full) {
        for (int32_t i = 0; i < hn; i++) sh_kit_cleanse_abnormal(b, healed[i]);
        while (hn < max_t) {
            int32_t ab = lumen_pick_abnormal_ally(b, u);
            if (ab < 0) break;
            sh_kit_heal(b, u->slot, ab, us->atk * ud->p[0], false, 0.0, false);
            sh_kit_cleanse_abnormal(b, ab);
            hn++;
        }
    }
}

static void lumen_s3_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                               bool *io_no_ammo, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    int32_t ab = lumen_pick_abnormal_ally(b, u);
    if (ab >= 0) {
        sh_kit_cleanse_abnormal(b, ab);
        if (io_no_ammo) *io_no_ammo = false;
    } else {
        if (io_no_ammo) *io_no_ammo = true;
    }
}

static void lumen_on_tick(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u)) return;
    double dt = (ctx && ctx->dt > 0.0) ? ctx->dt : SH_TICK;

    /* Tick S1 Rain HoTs */
    for (int32_t k = 0; k < 16; k++) {
        if (!ud->u.lumen.rains[k].active) continue;
        ud->u.lumen.rains[k].left -= dt;
        int32_t as = ud->u.lumen.rains[k].slot;
        if (ud->u.lumen.rains[k].left <= 0.0 || !t6_valid_slot(b, as) ||
            b->units[as].id != ud->u.lumen.rains[k].id || !sh_kit_unit_up(&b->units[as])) {
            ud->u.lumen.rains[k].active = false;
            continue;
        }
        ud->u.lumen.rains[k].acc += dt;
        if (ud->u.lumen.rains[k].acc + 1e-9 >= ud->u.lumen.rains[k].iv) {
            ud->u.lumen.rains[k].acc -= ud->u.lumen.rains[k].iv;
            ShUnit *a = &b->units[as];
            if (a->hp < sh_unit_stats_fast(b, a)->max_hp) {
                sh_kit_heal(b, u->slot, as, ud->u.lumen.rains[k].amt, false, 0.0, false);
            }
        }
    }

    /* S3 forced heal on abnormal allies at full HP (only when no injured ally in range) */
    if (ud->is_default_skill && sh_kit_skill_active(ud->rt, u->slot) &&
        t6_can_act(b, u) && u->atk_cd <= 0.0 && !(sh_unit_stats_fast(b, u)->flags & SH_FLAG_DISARM)) {
        int32_t allies[SH_MAX_ALLIES];
        int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, false, allies, SH_MAX_ALLIES);
        bool has_inj = false;
        for (int32_t i = 0; i < an; i++) {
            ShUnit *a = &b->units[allies[i]];
            if (a->hp < sh_unit_stats_fast(b, a)->max_hp - 1e-9) { has_inj = true; break; }
        }
        if (!has_inj) {
            int32_t ab = lumen_pick_abnormal_ally(b, u);
            if (ab >= 0) {
                const ShUnitStats *us = sh_unit_stats_fast(b, u);
                sh_kit_heal(b, u->slot, ab, us->atk * ud->p[0], false, 0.0, false);
                sh_kit_cleanse_abnormal(b, ab);
                u->atk_cd = us->interval;
                sh_kit_consume_ammo(ud->rt, u->slot);
                ShSkillRuntime *sk = sh_kit_skill_rt(ud->rt, u->slot);
                t6_emit_ammo_used(b, ud->rt->bus, u->slot, sk ? sk->ammo_left : 0);
            }
        }
    }
}

static void lumen_on_heal(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !ctx || ctx->source_slot != u->slot || !t6_valid_slot(b, ctx->target_slot)) return;
    if (!(ud->p[6] > 0.0) || !(ud->p[4] > 0.0)) return;
    ShUnit *t = &b->units[ctx->target_slot];
    const ShUnitStats *ts = sh_unit_stats_fast(b, t);
    double after = fmin(ts->max_hp, t->hp + ctx->amount);
    double dur = (ts->max_hp > 0.0 && after / ts->max_hp > ud->p[7]) ? ud->p[5] : ud->p[4];
    sh_kit_apply_status(b, ctx->target_slot, u->slot, SH_STATUS_RESIST, dur, t6_clamp(ud->p[6], 0.0, 1.0));
}

static void lumen_on_status_applied(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u) || !ctx || !t6_valid_slot(b, ctx->target_slot)) return;
    if (!(ud->p[8] > 0.0) || b->time < ud->u.lumen.emerg_ready_at) return;
    ShUnit *t = &b->units[ctx->target_slot];
    if (t->side != SH_SIDE_ALLY || !t6_ally_in_unit_range(b, u, t)) return;
    if (!sh_kit_has_abnormal(b, t)) return;
    ud->u.lumen.emerg_ready_at = b->time + ud->p[9];
    sh_kit_heal(b, u->slot, ctx->target_slot, sh_unit_stats_fast(b, u)->atk * ud->p[8], false, 0.0, false);
}

static bool kit_lumen(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T6UnitData *ud = t6_alloc_unit(ctx);
    if (!ud) return false;
    ud->skill_choice = t6_skill_choice(ctx, "skchr_lumen_1", "skchr_lumen_2", "skchr_lumen_3", 3);
    ud->is_default_skill = (ud->skill_choice == 3);

    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.is_heal = true;
    }

    ud->p[0]  = sh_kit_bb_lookup(ctx->skill_bb, "heal_scale", 1.8);
    ud->p[1]  = sh_kit_bb_lookup(ctx->skill_bb, "aura.heal_scale", 0.55);
    ud->p[2]  = sh_kit_bb_lookup(ctx->skill_bb, "projectile_life_time", 4.0);
    ud->p[3]  = fmax(0.2, sh_kit_bb_lookup(ctx->skill_bb, "interval", 1.0));
    ud->ip[0] = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "max_target", 2.0));
    if (ud->ip[0] < 1) ud->ip[0] = 2;

    ud->p[4]  = sh_kit_talent_bb(u, 0, "status_resistance[limit]", 4.0);
    ud->p[5]  = sh_kit_talent_bb(u, 0, "lumen_t_1[special].status_resistance[limit]", ud->p[4] + 2.0);
    ud->p[6]  = sh_kit_resist_value(sh_kit_talent_bb(u, 0, "one_minus_status_resistance", -0.5));
    ud->p[7]  = sh_kit_talent_bb(u, 0, "hp_ratio", 0.75);
    ud->p[8]  = sh_kit_talent_bb(u, 1, "heal_scale", 1.3);
    ud->p[9]  = sh_kit_talent_bb(u, 1, "duration", 12.0);
    ud->u.lumen.emerg_ready_at = -INFINITY;

    /* Module: taunt -1 + permanent resist */
    double m_taunt = sh_kit_trait_bb(u, "taunt_level", 0.0);
    double m_res = sh_kit_resist_value(sh_kit_trait_bb(u, "one_minus_status_resistance", 0.0));
    if (m_taunt != 0.0) {
        ShKitBuffSpec tb; memset(&tb, 0, sizeof(tb));
        tb.taunt = m_taunt; tb.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "lumen:scope", &tb);
    }
    if (m_res > 0.0) {
        sh_kit_apply_status(b, u->slot, u->slot, SH_STATUS_RESIST, INFINITY, t6_clamp(m_res, 0.0, 1.0));
    }

    if (ud->skill_choice == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
                                   sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 6.0),
                                   sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 0.0),
                                   false, lumen_s1_on_start, NULL, ud);
    } else if (ud->skill_choice == 2) {
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
                                   sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 12.0),
                                   sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 6.0),
                                   2, false, lumen_s2_on_start, NULL, NULL, ud);
    } else {
        int32_t ammo = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "attack@trigger_time", 4.0));
        if (ammo < 1) ammo = 4;
        ShKitBuffSpec sb; memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb_lookup(ctx->skill_bb, "atk", 0.65);
        sb.aspd = sh_kit_bb_lookup(ctx->skill_bb, "attack_speed", 35.0);
        ShSkillRuntime *sk = sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
                                sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 30.0),
                                sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 20.0),
                                ammo, &sb, NULL, NULL, lumen_s3_on_attack, ud);
        if (sk) sk->manual = true;
    }

    t6_hook_on(ctx->rt, u->slot, SH_HOOK_TICK, lumen_on_tick, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_HEAL, lumen_on_heal, ud, -10);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_STATUS_APPLIED, lumen_on_status_applied, ud, 0);
    return true;
}

/* =========================================================================
 * 15. Qiubai (chess_char_6_15_a / char_4082_qiubai)
 *     S1: Instant attack-SP bind + delayed 1.2-radius Arts explosion;
 *     S2: Duration (attack-SP) start Arts burst + tick sluggish + end Phys burst;
 *     S3: Duration ATK+/3 targets/Arts attacks + per-attack ASPD stacks (default);
 *     T1: Entering the Gap (0.1s check for sluggish/bind -> bonus Arts dmg);
 *     T2: Falling Petals (prob bind; module Y: 100% first hit 3s bind);
 *     Modules: Lord Arts addition (10% ATK), crowd ASPD aura.
 * ========================================================================= */

static void qiubai_trigger_talents(ShBattle *b, ShUnit *u, T6UnitData *ud, int32_t tgt_slot) {
    if (!t6_valid_slot(b, tgt_slot)) return;
    ShUnit *t = &b->units[tgt_slot];
    if (t->side != SH_SIDE_ENEMY || !t->alive) return;

    /* T1: schedule 0.1s gap check (refresh=replace per target) */
    if (ud->p[4] > 0.0 && !ud->u.qiubai.in_gap) {
        int32_t slot_i = -1;
        for (int32_t i = 0; i < 16; i++) {
            if (ud->u.qiubai.gap_pend[i].active &&
                ud->u.qiubai.gap_pend[i].tgt_id == t->id) {
                slot_i = i;
                break;
            }
            if (slot_i < 0 && !ud->u.qiubai.gap_pend[i].active) slot_i = i;
        }
        if (slot_i >= 0) {
            ud->u.qiubai.gap_pend[slot_i].active = true;
            ud->u.qiubai.gap_pend[slot_i].at = b->time + 0.1;
            ud->u.qiubai.gap_pend[slot_i].tgt_slot = tgt_slot;
            ud->u.qiubai.gap_pend[slot_i].tgt_id = t->id;
        }
    }

    /* T2: Falling Petals bind (module firstBind 100% once per deploy, else prob) */
    bool first_used = false;
    if (ud->p[8] > 0.0) {
        for (int32_t i = 0; i < ud->u.qiubai.first_seen_cnt; i++) {
            if (ud->u.qiubai.first_seen_ids[i] == t->id) { first_used = true; break; }
        }
        if (!first_used) {
            if (ud->u.qiubai.first_seen_cnt < T6_MAX_TRACKED_FOES) {
                ud->u.qiubai.first_seen_ids[ud->u.qiubai.first_seen_cnt++] = t->id;
            }
            sh_kit_apply_status(b, tgt_slot, u->slot, SH_STATUS_BIND, ud->p[8], 0.0);
            return;
        }
    }
    if (ud->p[6] > 0.0 && ud->p[7] > 0.0 && sh_rng_chance(&b->rng, ud->p[6])) {
        sh_kit_apply_status(b, tgt_slot, u->slot, SH_STATUS_BIND, ud->p[7], 0.0);
    }
}

static void qiubai_s1_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                                bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, &tgt) <= 0) return;
    sh_kit_apply_status(b, tgt, u->slot, SH_STATUS_BIND, ud->p[0], 0.0);
    for (int32_t i = 0; i < 8; i++) {
        if (!ud->u.qiubai.s1_pops[i].active) {
            ud->u.qiubai.s1_pops[i].active = true;
            ud->u.qiubai.s1_pops[i].at = b->time + ud->p[0];
            ud->u.qiubai.s1_pops[i].tgt_slot = tgt;
            ud->u.qiubai.s1_pops[i].tgt_id = b->units[tgt].id;
            ud->u.qiubai.s1_pops[i].x = b->units[tgt].x;
            ud->u.qiubai.s1_pops[i].y = b->units[tgt].y;
            ud->u.qiubai.s1_pops[i].scale = ud->p[1];
            break;
        }
    }
}

static void qiubai_s2_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    t6_save_range(ud, b, u);
    t6_set_range(b, u, T6_GRID_4_1, 5);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, ud->p[2]);
    o.is_skill = true;
    sh_kit_deal_in_range(b, u->slot, NULL, 0, &o, false, true, 0, NULL);
}

static void qiubai_s2_on_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *user_data) {
    (void)sk; (void)dt; (void)user_data;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, false, true, false, foes, SH_MAX_ENEMIES);
    for (int32_t i = 0; i < fn; i++) {
        sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_SLUGGISH, 0.25, 0.0);
    }
}

static void qiubai_s2_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                             ShSkillEndReason reason, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    if (reason != SH_SK_END_DEATH && u->alive) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, ud->p[3]);
        o.is_skill = true;
        sh_kit_deal_in_range(b, u->slot, NULL, 0, &o, false, true, 0, NULL);
    }
    t6_restore_range(ud, b, u);
}

static void qiubai_s3_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    t6_save_range(ud, b, u);
    t6_set_range(b, u, T6_GRID_3_1, 10);
    t6_save_profile(ud, b, u);
    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.dmg_type = SH_DMG_ARTS;
        b->ally_ranges[u->ally_idx].profile.max_targets = 3;
        b->ally_ranges[u->ally_idx].profile.dmg_mul = 1.0;
    }
    ud->u.qiubai.snow_stacks = 0;
}

static void qiubai_s3_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                                bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    if (ud->u.qiubai.snow_stacks < ud->ip[0]) {
        ud->u.qiubai.snow_stacks++;
        ShKitBuffSpec sb; memset(&sb, 0, sizeof(sb));
        sb.aspd = ud->p[11] * (double)ud->u.qiubai.snow_stacks;
        sb.duration = INFINITY;
        sh_kit_add_buff(b, u->slot, u->slot, "qiubai:snow", &sb);
    }
}

static void qiubai_s3_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                             ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    t6_restore_range(ud, b, u);
    t6_restore_profile(ud, b, u);
    sh_kit_remove_buff_tag(b, u->slot, "qiubai:snow");
    ud->u.qiubai.snow_stacks = 0;
}

static void qiubai_on_tick(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u)) return;
    double dt = (ctx && ctx->dt > 0.0) ? ctx->dt : SH_TICK;

    if (u->deploy_seq != ud->deploy_seq) {
        ud->deploy_seq = u->deploy_seq;
        ud->u.qiubai.first_seen_cnt = 0;
    }

    /* S1 delayed bind explosions */
    for (int32_t i = 0; i < 8; i++) {
        if (!ud->u.qiubai.s1_pops[i].active) continue;
        if (b->time + 1e-9 >= ud->u.qiubai.s1_pops[i].at) {
            ud->u.qiubai.s1_pops[i].active = false;
            int32_t ts = ud->u.qiubai.s1_pops[i].tgt_slot;
            double x = ud->u.qiubai.s1_pops[i].x, y = ud->u.qiubai.s1_pops[i].y;
            if (t6_valid_slot(b, ts) && b->units[ts].id == ud->u.qiubai.s1_pops[i].tgt_id) {
                x = b->units[ts].x; y = b->units[ts].y;
            }
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, ud->u.qiubai.s1_pops[i].scale);
            o.is_skill = true;
            sh_kit_deal_splash(b, u->slot, x, y, 1.2, &o, true, false, 0, NULL);
        }
    }

    /* T1 pending 0.1s Entering the Gap checks */
    for (int32_t i = 0; i < 16; i++) {
        if (!ud->u.qiubai.gap_pend[i].active) continue;
        if (b->time + 1e-9 >= ud->u.qiubai.gap_pend[i].at) {
            ud->u.qiubai.gap_pend[i].active = false;
            int32_t ts = ud->u.qiubai.gap_pend[i].tgt_slot;
            if (!t6_valid_slot(b, ts) || b->units[ts].id != ud->u.qiubai.gap_pend[i].tgt_id || !b->units[ts].alive) {
                continue;
            }
            const ShUnit *e = &b->units[ts];
            bool slug = t6_has_status(b, e, SH_STATUS_SLUGGISH);
            bool bind = t6_has_status(b, e, SH_STATUS_BIND) || (sh_unit_stats_fast(b, (ShUnit *)e)->flags & SH_FLAG_BIND);
            if (!slug && !bind) continue;
            double sc = ud->p[4] * ((slug && bind) ? ud->p[5] : 1.0);
            ud->u.qiubai.in_gap = true;
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
            o.is_talent = true;
            sh_kit_deal_damage(b, u->slot, ts, &o);
            ud->u.qiubai.in_gap = false;
        }
    }

    /* Module Y crowd ASPD */
    if (ud->ip[1] > 0 && ud->p[9] != 0.0) {
        ud->u.qiubai.crowd_acc += dt;
        if (ud->u.qiubai.crowd_acc + 1e-9 >= 0.25) {
            ud->u.qiubai.crowd_acc = 0.0;
            int32_t foes[SH_MAX_ENEMIES];
            int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
            if (fn >= ud->ip[1]) {
                ShKitBuffSpec cb; memset(&cb, 0, sizeof(cb));
                cb.aspd = ud->p[9]; cb.refresh = SH_REFRESH_REPLACE;
                sh_kit_add_timed_buff(b, u->slot, u->slot, "qiubai:crowd", 0.4, &cb);
            }
        }
    }
}

static void qiubai_on_dmg_calc(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !ctx || ctx->source_slot != u->slot || ud->u.qiubai.in_gap || ud->u.qiubai.in_rider) return;
    int32_t ts = ctx->target_slot;
    qiubai_trigger_talents(b, u, ud, ts);
    /* Module LOR-X: hooked Arts addition (emits hit/damaged, skips recursive damageCalculate) */
    if (ud->p[10] > 0.0 && t6_valid_slot(b, ts) && b->units[ts].alive &&
        b->units[ts].side == SH_SIDE_ENEMY) {
        ud->u.qiubai.in_rider = true;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, ud->p[10]);
        sh_kit_deal_damage(b, u->slot, ts, &o);
        ud->u.qiubai.in_rider = false;
    }
}

static bool kit_qiubai(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    T6UnitData *ud = t6_alloc_unit(ctx);
    if (!ud) return false;
    ud->skill_choice = t6_skill_choice(ctx, "skchr_qiubai_1", "skchr_qiubai_2", "skchr_qiubai_3", 3);
    ud->is_default_skill = (ud->skill_choice == 3);

    ud->p[0]  = sh_kit_bb_lookup(ctx->skill_bb, "duration", 2.0);
    ud->p[1]  = sh_kit_bb_lookup(ctx->skill_bb, "aoe_scale", 2.2);
    ud->p[2]  = sh_kit_bb_lookup(ctx->skill_bb, "sword_begin_atk_scale", 2.0);
    ud->p[3]  = sh_kit_bb_lookup(ctx->skill_bb, "sword_end_atk_scale", 3.0);
    double g_t = sh_kit_talent_bb(u, 0, "atk_scale_t", -1.0);
    ud->p[4]  = g_t >= 0.0 ? g_t : sh_kit_talent_bb(u, 0, "atk_scale", 0.45);
    ud->p[5]  = g_t >= 0.0 ? sh_kit_talent_bb(u, 0, "value", 1.5) : 1.0;
    ud->p[6]  = sh_kit_talent_bb(u, 1, "prob", 0.25);
    ud->p[7]  = sh_kit_talent_bb(u, 1, "duration", 2.0);
    ud->p[8]  = sh_kit_talent_bb(u, 1, "duration_advanced", 0.0);
    ud->ip[1] = (int32_t)floor(sh_kit_talent_bb(u, 0, "cnt", 0.0));
    ud->p[9]  = sh_kit_talent_bb(u, 0, "attack_speed", 0.0);
    ud->p[10] = sh_kit_trait_bb(u, "atk_scale_m", 0.0);
    ud->p[11] = sh_kit_bb_lookup(ctx->skill_bb, "attack_speed", 12.0);
    ud->ip[0] = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "max_stack_cnt", 6.0));
    if (ud->ip[0] < 1) ud->ip[0] = 6;
    ud->last_attacks = u->stat_attacks;

    if (ud->skill_choice == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                   sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 4.0),
                                   sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 0.0),
                                   true, NULL, qiubai_s1_on_attack, ud);
    } else if (ud->skill_choice == 2) {
        ShKitBuffSpec sb; memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb_lookup(ctx->skill_bb, "atk", 0.8);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(
            ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_ATTACK,
            sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 12.0),
            sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 5.0),
            t6_dur(ctx->skill_bb, 5.0),
            &sb, qiubai_s2_on_start, qiubai_s2_on_end, qiubai_s2_on_tick, ud);
        t6_set_trig_range(sk, T6_GRID_4_1, 5);
    } else {
        ShKitBuffSpec sb; memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb_lookup(ctx->skill_bb, "atk", 0.85);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(
            ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 45.0),
            sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 30.0),
            t6_dur(ctx->skill_bb, 30.0),
            &sb, qiubai_s3_on_start, qiubai_s3_on_end, NULL, ud);
        t6_set_trig_range(sk, T6_GRID_3_1, 10);
        if (sk) sk->on_attack = qiubai_s3_on_attack;
    }

    t6_hook_on(ctx->rt, u->slot, SH_HOOK_TICK, qiubai_on_tick, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_DAMAGE_CALCULATE, qiubai_on_dmg_calc, ud, 0);
    return true;
}

/* =========================================================================
 * 16. Astgenne Alter / Halo2 (chess_char_6_16_a / char_1047_halo2)
 *     S1: Duration ATK+ + ping-pong chain bounces (never same foe twice in a row);
 *     S2: Instant attack-SP: farthest enemy Arts + Sluggish + links/pulls 2 near foes;
 *     S3: Duration ATK+/BAT+/persistent locks + Arts damage link transfer (default);
 *     T1: Data Modeling (ASPD stacks per sluggish applied, +ATK at max stacks);
 *     T2: Energy Analysis (Fragile aura scaling up after 7s in range);
 *     Module DEC-X: +SP/s while enemy in range, Arcane aura in N4.
 * ========================================================================= */

static void halo2_s1_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                               bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    int32_t tgt = -1;
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, &tgt) <= 0) return;
    int32_t prev = tgt;
    double px = b->units[tgt].x, py = b->units[tgt].y;
    double rad = ud->p[1];
    for (int32_t i = 0; i < ud->ip[0]; i++) {
        int32_t best = -1;
        double bd = INFINITY;
        for (int32_t k = 0; k < b->enemy_count; k++) {
            int32_t es = b->enemy_slots[k];
            if (es == prev) continue;
            const ShUnit *e = &b->units[es];
            if (!sh_kit_can_target_enemy(b, u, e, true, false, false)) continue;
            double d = sh_body_dist(e, px, py);
            if (d <= rad + 1e-9 && d < bd - 1e-9) { bd = d; best = es; }
        }
        if (best < 0) break;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 1.0);
        o.is_attack = true;
        o.is_skill = true;
        o.is_chain = true;
        sh_kit_deal_damage(b, u->slot, best, &o);
        if (b->units[best].alive) sh_kit_apply_status(b, best, u->slot, SH_STATUS_SLUGGISH, 0.8, 0.0);
        prev = best;
        px = b->units[best].x;
        py = b->units[best].y;
    }
}

static void halo2_s2_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                               bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
    if (fn <= 0) return;
    /* Pick farthest from goal */
    sh_kit_sort_targets(b, u->slot, foes, fn, SH_SORT_FARTHEST_SRC);
    int32_t tgt = foes[0];
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, ud->p[2]);
    o.is_attack = true;
    o.is_skill = true;
    sh_kit_deal_damage(b, u->slot, tgt, &o);
    if (b->units[tgt].alive && ud->p[3] > 0.0) {
        sh_kit_apply_status(b, tgt, u->slot, SH_STATUS_SLUGGISH, ud->p[3], 0.0);
    }
    double tx = b->units[tgt].x, ty = b->units[tgt].y;
    int32_t near[SH_MAX_ENEMIES];
    int32_t nn = sh_kit_enemies_in_radius(b, u->slot, tx, ty, ud->p[4], true, false, false, near, SH_MAX_ENEMIES);
    int32_t linked = 0;
    for (int32_t i = 0; i < nn && linked < ud->ip[1]; i++) {
        if (near[i] == tgt) continue;
        sh_kit_pull_toward_point(b, u->slot, near[i], tx, ty, ud->ip[2], 0.3);
        if (b->units[near[i]].alive) {
            ShKitDmgOpts lo;
            sh_kit_dmg_opts_default(&lo, SH_DMG_ARTS, ud->p[5]);
            lo.is_skill = true;
            sh_kit_deal_damage(b, u->slot, near[i], &lo);
        }
        linked++;
    }
}

static void halo2_s3_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    t6_save_range(ud, b, u);
    t6_set_range(b, u, T6_GRID_Y_4, 19);
    ud->u.halo2.lock_cnt = 0;
}

static void halo2_s3_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                            ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud) return;
    t6_restore_range(ud, b, u);
    ud->u.halo2.lock_cnt = 0;
}

static void halo2_on_tick(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u)) return;
    double dt = (ctx && ctx->dt > 0.0) ? ctx->dt : SH_TICK;

    if (u->deploy_seq != ud->deploy_seq) {
        ud->deploy_seq = u->deploy_seq;
        ud->u.halo2.model_stacks = 0;
    }

    /* Native attack -> apply Decel Binder sluggish + maintain S3 persistent locks */
    if (u->stat_attacks > ud->last_attacks) {
        ud->last_attacks = u->stat_attacks;
        int32_t max_t = (ud->is_default_skill && sh_kit_skill_active(ud->rt, u->slot)) ? ud->ip[3] : 1;
        if (max_t > 4) max_t = 4;
        int32_t foes[SH_MAX_ENEMIES];
        int32_t fn = sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, max_t, true, false, foes);
        if (ud->is_default_skill && sh_kit_skill_active(ud->rt, u->slot)) {
            /* Keep still-valid locks in range, fill up to ip[3] */
            int32_t keep[4], keep_ids[4], kcnt = 0;
            for (int32_t i = 0; i < ud->u.halo2.lock_cnt; i++) {
                int32_t ls = ud->u.halo2.locks[i];
                if (t6_valid_slot(b, ls) && b->units[ls].id == ud->u.halo2.lock_ids[i] &&
                    sh_kit_can_target_enemy(b, u, &b->units[ls], true, false, false) &&
                    t6_enemy_in_unit_range(b, u, &b->units[ls])) {
                    keep[kcnt] = ls;
                    keep_ids[kcnt] = ud->u.halo2.lock_ids[i];
                    kcnt++;
                }
            }
            for (int32_t i = 0; i < fn && kcnt < max_t; i++) {
                bool dup = false;
                for (int32_t j = 0; j < kcnt; j++) if (keep[j] == foes[i]) { dup = true; break; }
                if (!dup) { keep[kcnt] = foes[i]; keep_ids[kcnt] = b->units[foes[i]].id; kcnt++; }
            }
            ud->u.halo2.lock_cnt = kcnt;
            for (int32_t i = 0; i < kcnt; i++) {
                ud->u.halo2.locks[i] = keep[i];
                ud->u.halo2.lock_ids[i] = keep_ids[i];
            }
        }
    }

    /* 0.25s aura: Energy Analysis (Fragile) + DEC-X SP bonus + Arcane */
    ud->u.halo2.aura_acc += dt;
    if (ud->u.halo2.aura_acc + 1e-9 >= 0.25) {
        ud->u.halo2.aura_acc = 0.0;
        int32_t foes[SH_MAX_ENEMIES];
        int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
        /* Prune enemies no longer in range */
        for (int32_t i = 0; i < ud->u.halo2.stay_cnt; ) {
            bool found = false;
            for (int32_t j = 0; j < fn; j++) {
                if (b->units[foes[j]].id == ud->u.halo2.stay_ids[i]) { found = true; break; }
            }
            if (!found) {
                int32_t last = --ud->u.halo2.stay_cnt;
                ud->u.halo2.stay_ids[i] = ud->u.halo2.stay_ids[last];
                ud->u.halo2.stay_t[i] = ud->u.halo2.stay_t[last];
            } else {
                i++;
            }
        }
        for (int32_t j = 0; j < fn; j++) {
            int32_t eid = b->units[foes[j]].id;
            int32_t idx = -1;
            for (int32_t i = 0; i < ud->u.halo2.stay_cnt; i++) {
                if (ud->u.halo2.stay_ids[i] == eid) { idx = i; break; }
            }
            if (idx < 0 && ud->u.halo2.stay_cnt < T6_MAX_TRACKED_FOES) {
                idx = ud->u.halo2.stay_cnt++;
                ud->u.halo2.stay_ids[idx] = eid;
                ud->u.halo2.stay_t[idx] = 0.0;
            }
            double t = 0.25;
            if (idx >= 0) {
                ud->u.halo2.stay_t[idx] += 0.25;
                t = ud->u.halo2.stay_t[idx];
            }
            double v = (t > ud->p[12]) ? ud->p[11] : ud->p[10];
            if (v > 1.0) sh_kit_apply_status(b, foes[j], u->slot, SH_STATUS_FRAGILE, 0.4, v - 1.0);
        }
        /* DEC-X SP bonus */
        if (fn > 0 && ud->p[13] > 0.0) {
            ShKitBuffSpec spb; memset(&spb, 0, sizeof(spb));
            spb.sp_recovery_flat = ud->p[13]; spb.refresh = SH_REFRESH_REPLACE;
            sh_kit_add_timed_buff(b, u->slot, u->slot, "halo2:spMod", 0.4, &spb);
        }
        /* DEC-X Arcane aura in N4 + self */
        if (ud->p[14] > 0.0) {
            int32_t allies[SH_MAX_ALLIES];
            int32_t an = sh_kit_allies_in_range(b, u->slot, SH_KIT_GRID_X5, 5, false, true, allies, SH_MAX_ALLIES);
            for (int32_t i = 0; i < an; i++) {
                sh_kit_hold_arcane(b, allies[i], ud->p[14], 0.4, u->slot);
            }
        }
    }
}

static void halo2_on_hit(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !ctx || !ud->is_default_skill || !sh_kit_skill_active(ud->rt, u->slot)) return;
    if (!(ud->p[6] > 0.0) || ud->u.halo2.lock_cnt < 2 || ud->u.halo2.linking) return;
    if (ctx->dmg_type != SH_DMG_ARTS || !t6_valid_slot(b, ctx->target_slot)) return;
    bool in_locks = false;
    for (int32_t i = 0; i < ud->u.halo2.lock_cnt; i++) {
        if (ud->u.halo2.locks[i] == ctx->target_slot) { in_locks = true; break; }
    }
    if (!in_locks) return;
    ud->u.halo2.linking = true;
    double share_amt = ctx->amount * ud->p[6];
    int32_t src = t6_valid_slot(b, ctx->source_slot) ? ctx->source_slot : u->slot;
    for (int32_t i = 0; i < ud->u.halo2.lock_cnt; i++) {
        int32_t oslot = ud->u.halo2.locks[i];
        if (oslot == ctx->target_slot || !t6_valid_slot(b, oslot) || !b->units[oslot].alive) continue;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 0.0);
        o.flat_amount = share_amt;
        o.bypass_dodge = true;
        o.is_skill = true;
        sh_kit_deal_damage(b, src, oslot, &o);
    }
    ud->u.halo2.linking = false;
}

static void halo2_on_status_applied(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u) || !ctx) return;
    if (ctx->source_slot != u->slot || ctx->status != SH_STATUS_SLUGGISH) return;
    if (ud->u.halo2.model_stacks >= ud->ip[4]) return;
    ud->u.halo2.model_stacks++;
    ShKitBuffSpec mb; memset(&mb, 0, sizeof(mb));
    mb.aspd = ud->p[8] * (double)ud->u.halo2.model_stacks;
    if (ud->u.halo2.model_stacks >= ud->ip[4]) mb.atk_pct = ud->p[9];
    mb.duration = INFINITY;
    sh_kit_add_buff(b, u->slot, u->slot, "halo2:model", &mb);
}

static bool kit_halo2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T6UnitData *ud = t6_alloc_unit(ctx);
    if (!ud) return false;
    ud->skill_choice = t6_skill_choice(ctx, "skchr_halo2_1", "skchr_halo2_2", "skchr_halo2_3", 3);
    ud->is_default_skill = (ud->skill_choice == 3);

    ud->ip[0] = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "attack@chain.max_target", 3.0));
    ud->p[1]  = sh_kit_bb_lookup(ctx->skill_bb, "attack@projectile_range", 1.7);
    ud->p[2]  = sh_kit_bb_lookup(ctx->skill_bb, "atk_scale", 2.0);
    ud->p[3]  = sh_kit_bb_lookup(ctx->skill_bb, "sluggish", 3.0);
    ud->p[4]  = sh_kit_bb_lookup(ctx->skill_bb, "ability_range_radius", 2.0);
    ud->ip[1] = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "max_target", 2.0));
    ud->ip[2] = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "force", 1.0));
    ud->p[5]  = sh_kit_bb_lookup(ctx->skill_bb, "atk_scale_link", ud->p[2]);
    ud->ip[3] = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "attack@max_target", 3.0));
    if (ud->ip[3] < 1) ud->ip[3] = 2;
    ud->p[6]  = sh_kit_bb_lookup(ctx->skill_bb, "attack@atk_share", 0.35);

    ud->p[8]  = sh_kit_talent_bb(u, 0, "attack_speed", 3.0);
    ud->ip[4] = (int32_t)floor(sh_kit_talent_bb(u, 0, "max_stack_cnt", 18.0));
    if (ud->ip[4] < 1) ud->ip[4] = 18;
    ud->p[9]  = sh_kit_module_bb(u, "atk", 0.0);
    ud->p[10] = sh_kit_talent_bb(u, 1, "damage_scale", 1.12);
    ud->p[11] = sh_kit_talent_bb(u, 1, "damage_scale_max", 1.21);
    ud->p[12] = sh_kit_talent_bb(u, 1, "interval", 7.0);
    ud->p[13] = sh_kit_module_bb(u, "sp_recovery_per_sec", 0.0);
    ud->p[14] = sh_kit_module_bb(u, "damage_scale", 1.0) - 1.0;
    ud->last_attacks = u->stat_attacks;

    if (ud->skill_choice == 1) {
        ShKitBuffSpec sb; memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb_lookup(ctx->skill_bb, "atk", 0.70);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(
            ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 20.0),
            sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 10.0),
            sh_kit_bb_lookup(ctx->skill_bb, "duration", 20.0),
            &sb, NULL, NULL, NULL, ud);
        if (sk) sk->on_attack = halo2_s1_on_attack;
    } else if (ud->skill_choice == 2) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                   sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 5.0),
                                   sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 0.0),
                                   true, NULL, halo2_s2_on_attack, ud);
    } else {
        ShKitBuffSpec sb; memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb_lookup(ctx->skill_bb, "atk", 0.80);
        sb.bat_pct = t6_bat_of(sh_kit_bb_lookup(ctx->skill_bb, "base_attack_time", 0.2), t6_unit_bat(b, u), false);
        sb.max_targets = (double)(ud->ip[3] - 1);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(
            ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 40.0),
            sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 25.0),
            t6_dur(ctx->skill_bb, 25.0),
            &sb, halo2_s3_on_start, halo2_s3_on_end, NULL, ud);
        t6_set_trig_range(sk, T6_GRID_Y_4, 19);
    }

    t6_hook_on(ctx->rt, u->slot, SH_HOOK_TICK, halo2_on_tick, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_HIT, halo2_on_hit, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_STATUS_APPLIED, halo2_on_status_applied, ud, 0);
    return true;
}

/* =========================================================================
 * 17. Nearl the Radiant Knight / Nearl2 (chess_char_6_17_a / char_1014_nearl2)
 *     S1: Toggle ATK/ASPD+ & range+1;
 *     S2: Auto-deploy duration ATK+ & hit-shields, then retreats (Kazimierz respawn mul);
 *     S3: Duration ATK/DEF+/range+1 + Blazing Sun summon (N4 True burst+stun) + True dmg vs blocked (default);
 *     T1: Fearless of Darkness (deploy N4 True burst+stun; 2x if prev op was Kazimierz);
 *     T2: Daybreak (permanent DEF ignore %);
 *     Modules: blocked dmg amp, Knight Family fatal stand + burst.
 * ========================================================================= */

static void nearl2_sun_burst(ShBattle *b, ShUnit *u, int32_t r, int32_t c,
                             double scale, double stun_dur, int32_t times) {
    int32_t keys[16];
    int32_t kn = sh_absolute_range_keys(SH_KIT_GRID_X5, 5, r, c, SH_DIR_RIGHT, 0, keys, 16);
    uint64_t bits[(SH_TILES + 63) / 64];
    memset(bits, 0, sizeof(bits));
    for (int32_t i = 0; i < kn; i++) {
        if (keys[i] >= 0 && keys[i] < SH_TILES) bits[keys[i] >> 6] |= (UINT64_C(1) << (keys[i] & 63));
    }
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t es = b->enemy_slots[i];
        const ShUnit *e = &b->units[es];
        if (!e->alive || e->hidden || !t6_unit_in_bits(e, bits)) continue;
        for (int32_t t = 0; t < times && b->units[es].alive; t++) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_TRUE, scale);
            o.is_skill = true;
            sh_kit_deal_damage(b, u->slot, es, &o);
        }
        if (stun_dur > 0.0 && b->units[es].alive) {
            sh_kit_apply_status(b, es, u->slot, SH_STATUS_STUN, stun_dur, 0.0);
        }
    }
}

static bool nearl2_prev_kazimierz(const T6UnitData *ud, const ShUnit *u) {
    T6BattleData *bd = t6_get_battle_data(ud->rt, ud->b);
    if (!bd || u->player_idx < 0 || u->player_idx >= SH_MAX_PLAYERS) return false;
    int32_t ps = bd->last_op_slot[u->player_idx];
    return ps >= 0 && ps != u->slot && t6_is_kazimierz(ud->rt, ps);
}

static void nearl2_s1_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    t6_save_range(ud, b, u);
    t6_set_range(b, u, T6_GRID_2_2, 3);
}

static void nearl2_s1_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                             ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (ud) t6_restore_range(ud, b, u);
}

static void nearl2_s2_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    ud->u.nearl2.s2_combo = nearl2_prev_kazimierz(ud, u);
    if (ud->ip[0] > 0) {
        sh_kit_add_barrier(b, u->slot, u->slot, "nearl2:shield", ud->ip[0], sk ? sk->time_left : 22.0, 0u);
    }
}

static void nearl2_s2_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                             ShSkillEndReason reason, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    sh_kit_remove_buff_tag(b, u->slot, "nearl2:shield");
    if (reason == SH_SK_END_DURATION && sh_kit_unit_up(u)) {
        double mul = ud->u.nearl2.s2_combo ? ud->p[1] : ud->p[0];
        sh_kit_retreat_self(ud->rt, b, u->slot, mul);
    }
}

static void nearl2_s3_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    t6_save_range(ud, b, u);
    t6_set_range(b, u, T6_GRID_2_1, 9);
    int32_t uslot = ud->slot;
    ShDir udir = (ShDir)u->dir;
    int32_t rs[8], cs[8];
    int32_t fn = t6_free_tiles_in_grid(b, u, SH_KIT_GRID_X5, 5, false, true, rs, cs, 8);
    int32_t sr = u->tile_r, sc = u->tile_c;
    int32_t sslot = -1;
    if (t6_best_tile_near_enemy(b, rs, cs, fn, &sr, &sc)) {
        ShTokenSpec sp;
        if (!sh_token_spec_from_official_id(&sp, "token_10019_nearl2_sword")) {
            sh_token_spec_init(&sp, SH_TOK_SUMMON_MELEE);
        }
        sp.life_sec = sk ? sk->time_left : 25.0;
        sslot = sh_kit_spawn_token(ud->rt, uslot, "token_10019_nearl2_sword", sr, sc, udir, &sp);
    }
    ud->u.nearl2.sun_slot = sslot;
    ud->u.nearl2.sun_id = sslot >= 0 ? b->units[sslot].id : -1;
    nearl2_sun_burst(b, &b->units[uslot], sr, sc, ud->p[2], ud->p[3], 1);
}

static void nearl2_s3_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                             ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b) return;
    if (u) t6_restore_range(ud, b, u);
    if (ud->u.nearl2.sun_slot >= 0 && t6_valid_slot(b, ud->u.nearl2.sun_slot) &&
        b->units[ud->u.nearl2.sun_slot].id == ud->u.nearl2.sun_id &&
        b->units[ud->u.nearl2.sun_slot].alive) {
        sh_token_retreat(&ud->rt->tokens, b, ud->u.nearl2.sun_slot, true);
    }
    ud->u.nearl2.sun_slot = -1;
    ud->u.nearl2.sun_id = -1;
}

static void nearl2_on_tick(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    (void)ctx;
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u)) return;

    if (!ud->u.nearl2.deploy_burst_done || u->deploy_seq != ud->deploy_seq) {
        ud->deploy_seq = u->deploy_seq;
        ud->u.nearl2.deploy_burst_done = true;
        ud->u.nearl2.stood = false;
        ud->u.nearl2.dawn_times = nearl2_prev_kazimierz(ud, u) ? 2 : 1;
        if (ud->p[4] > 0.0) {
            nearl2_sun_burst(b, u, u->tile_r, u->tile_c, ud->p[4], ud->p[5], ud->u.nearl2.dawn_times);
        }
        if (ud->skill_choice == 2) {
            ShSkillRuntime *sk = sh_kit_skill_rt(ud->rt, u->slot);
            if (sk && !sk->active) sh_skill_rt_cast(sk, b, u);
        }
    }

    /* Update native profile dmg_type dynamically for S3 when attacking blocked target */
    if (ud->is_default_skill && sh_kit_skill_active(ud->rt, u->slot) && u->ally_idx >= 0 && b->ally_ranges) {
        int32_t tgt = -1;
        bool is_true = false;
        if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, &tgt) > 0) {
            int32_t blk = b->units[tgt].blocked_by;
            if (blk >= 0 && (blk == u->slot || (ud->u.nearl2.sun_slot >= 0 && blk == ud->u.nearl2.sun_slot))) {
                is_true = true;
            }
        }
        b->ally_ranges[u->ally_idx].profile.dmg_type = is_true ? SH_DMG_TRUE : SH_DMG_PHYS;
    } else if (ud->is_default_skill && u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.dmg_type = SH_DMG_PHYS;
    }
}

static void nearl2_on_hit(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !ctx || ctx->source_slot != u->slot || !t6_valid_slot(b, ctx->target_slot)) return;
    const ShUnit *t = &b->units[ctx->target_slot];
    if (t->blocked_by >= 0 && ud->p[7] > 1.0) ctx->mul *= ud->p[7];
    if (ud->is_default_skill && sh_kit_skill_active(ud->rt, u->slot)) {
        if (t->blocked_by >= 0 &&
            (t->blocked_by == u->slot || (ud->u.nearl2.sun_slot >= 0 && t->blocked_by == ud->u.nearl2.sun_slot))) {
            ctx->dmg_type = SH_DMG_TRUE;
        }
    }
}

static void nearl2_on_fatal(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !ctx || ctx->unit_slot != u->slot || ctx->prevented) return;
    if (!(ud->p[8] > 0.0) || ud->u.nearl2.stood) return;
    ctx->prevented = true;
    ud->u.nearl2.stood = true;
    ShKitBuffSpec sb; memset(&sb, 0, sizeof(sb));
    sb.hp_mul = fmax(0.05, 1.0 - ud->p[8]);
    sb.aspd = ud->p[9];
    sb.duration = INFINITY;
    sb.visible = true;
    sh_kit_add_buff(b, u->slot, u->slot, "nearl2:stand", &sb);
    u->hp = fmax(1.0, sh_unit_stats(b, u)->max_hp * ud->p[10]);
    if (ud->p[4] > 0.0) {
        nearl2_sun_burst(b, u, u->tile_r, u->tile_c, ud->p[4], ud->p[5],
                         ud->u.nearl2.dawn_times > 0 ? ud->u.nearl2.dawn_times : 1);
    }
}

static void nearl2_on_deploy_track(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    if (!ud || !b || !ctx || !t6_valid_slot(b, ctx->unit_slot)) return;
    const ShUnit *dep = &b->units[ctx->unit_slot];
    if (dep->kind != SH_KIND_OP || dep->player_idx < 0 || dep->player_idx >= SH_MAX_PLAYERS) return;
    T6BattleData *bd = t6_get_battle_data(ud->rt, b);
    if (bd) {
        bd->last_op_slot[dep->player_idx] = ctx->unit_slot;
        bd->last_op_id[dep->player_idx] = dep->id;
    }
}

static bool kit_nearl2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T6UnitData *ud = t6_alloc_unit(ctx);
    if (!ud) return false;
    ud->skill_choice = t6_skill_choice(ctx, "skchr_nearl2_1", "skchr_nearl2_2", "skchr_nearl2_3", 3);
    ud->is_default_skill = (ud->skill_choice == 3);

    ud->ip[0] = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "times", 4.0));
    ud->p[0]  = sh_kit_bb_lookup(ctx->skill_bb, "respawn_time", 1.25);
    ud->p[1]  = sh_kit_bb_lookup(ctx->skill_bb, "nearl2_s_2[withdraw][combo].respawn_time", 1.0);
    ud->p[2]  = sh_kit_bb_lookup(ctx->skill_bb, "value", 1.2);  /* S3 sword burst */
    ud->p[3]  = sh_kit_bb_lookup(ctx->skill_bb, "value2", 3.0); /* S3 sword stun */
    ud->p[4]  = sh_kit_talent_bb(u, 0, "atk_scale", 1.2);
    ud->p[5]  = sh_kit_talent_bb(u, 0, "stun", 2.5);
    ud->p[6]  = sh_kit_talent_bb(u, 1, "def_penetrate", 0.20);
    ud->p[7]  = sh_kit_trait_bb(u, "atk_scale", 1.0);
    ud->p[8]  = sh_kit_trait_bb(u, "value", 0.0);        /* Knight Family stand */
    ud->p[9]  = sh_kit_trait_bb(u, "attack_speed", 0.0);
    ud->p[10] = sh_kit_trait_bb(u, "hp_ratio", 1.0);
    ud->u.nearl2.sun_slot = -1;
    ud->u.nearl2.sun_id = -1;

    if (ud->p[6] > 0.0) {
        ShKitBuffSpec db; memset(&db, 0, sizeof(db));
        db.def_ignore_pct = ud->p[6]; db.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "nearl2:dawn", &db);
    }

    if (ud->skill_choice == 1) {
        ShKitBuffSpec sb; memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb_lookup(ctx->skill_bb, "atk", 0.85);
        sb.aspd = sh_kit_bb_lookup(ctx->skill_bb, "attack_speed", 40.0);
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                  sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 40.0),
                                  sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 20.0),
                                  0.0, &sb, nearl2_s1_on_start, nearl2_s1_on_end, NULL, ud);
    } else if (ud->skill_choice == 2) {
        ShKitBuffSpec sb; memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb_lookup(ctx->skill_bb, "atk", 1.6);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_NEVER, SH_SP_NONE,
                                    0.0, 0.0, t6_dur(ctx->skill_bb, 22.0),
                                    &sb, nearl2_s2_on_start, nearl2_s2_on_end, NULL, ud);
    } else {
        ShKitBuffSpec sb; memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb_lookup(ctx->skill_bb, "atk", 1.4);
        sb.def_pct = sh_kit_bb_lookup(ctx->skill_bb, "def", 1.0);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(
            ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 35.0),
            sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 20.0),
            t6_dur(ctx->skill_bb, 25.0),
            &sb, nearl2_s3_on_start, nearl2_s3_on_end, NULL, ud);
        t6_set_trig_range(sk, T6_GRID_2_1, 9);
    }

    t6_hook_on(ctx->rt, u->slot, SH_HOOK_TICK, nearl2_on_tick, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_HIT, nearl2_on_hit, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_FATAL, nearl2_on_fatal, ud, -60);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_DEPLOY, nearl2_on_deploy_track, ud, -100);
    return true;
}

/* =========================================================================
 * 18. Lappland the Decadenza / Whitw2 (chess_char_6_18_a / char_1038_whitw2)
 *     S1: Passive +1 drone; Toggle ATK+ global lock on non-moving enemies;
 *     S2: Duration ATK+ multi-drone random range lock + funnel ramp + Fear proc;
 *     S3: Duration ATK+/noAttack + virtual drones (3-phase flight: spread -> chase -> lock+fear)
 *         + per-drone funnel ramp attacks + aura slow & 1s Arts DoT (default);
 *     T1: Alpha Wolf (stages 1/2/3 every 20s: funnel cap+, 2s Silence on dmg, +1 drone);
 *     T2: Honor of Siracusa (+SP on deploy & +ASPD on first skill for Siracusa ops).
 * ========================================================================= */

static int32_t whitw2_drone_count(const T6UnitData *ud) {
    int32_t n = 1 + ud->ip[0] + (ud->u.whitw2.wolf_stage >= 3 ? 1 : 0);
    if (n > T6_MAX_DRONES) n = T6_MAX_DRONES;
    return n;
}

static void whitw2_release_drones(const ShUnit *u, T6UnitData *ud, int32_t k) {
    if (!u || !ud || k <= 0) return;
    int32_t dr = 0, dc = 0;
    sh_dir_vec((ShDir)u->dir, &dr, &dc);
    double a0 = sh_atan2((double)dr, (double)dc);
    const double pi2 = 6.28318530717958647692;
    for (int32_t i = 0; i < k && ud->u.whitw2.drone_cnt < T6_MAX_DRONES; i++) {
        double a = a0 + (pi2 * (double)i) / (double)k;
        T6Drone *d = &ud->u.whitw2.drones[ud->u.whitw2.drone_cnt++];
        memset(d, 0, sizeof(*d));
        d->active = true;
        d->x = u->x;
        d->y = u->y;
        d->hx = sh_cos(a);
        d->hy = sh_sin(a);
        d->v = WHITW2_SPREAD_V0;
        d->phase = 0; /* spread */
        d->tgt_slot = -1;
        d->tgt_id = -1;
        d->ramp_id = -1;
    }
}

static double whitw2_accel(T6Drone *d, double acc, double vmax, double dt) {
    double v1 = d->v + acc * dt;
    if (v1 > vmax) v1 = vmax;
    double s = ((d->v + v1) * 0.5) * dt;
    d->v = v1;
    return s;
}

static int32_t whitw2_pick_drone_target(const ShBattle *b, const ShUnit *u, const T6Drone *d) {
    int32_t best = -1;
    double bd = INFINITY, bh = INFINITY;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t es = b->enemy_slots[i];
        const ShUnit *e = &b->units[es];
        if (!sh_kit_can_target_enemy(b, u, e, true, false, false)) continue;
        double de = sh_hypot_fast(e->x - d->x, e->y - d->y);
        double dh = sh_hypot_fast(e->x - u->x, e->y - u->y);
        if (de < bd - 1e-9 || (de <= bd + 1e-9 && dh < bh - 1e-9)) {
            best = es; bd = de; bh = dh;
        }
    }
    return best;
}

static void whitw2_fly_drone(ShBattle *b, ShUnit *u, T6UnitData *ud, T6Drone *d, double dt) {
    d->cd = fmax(0.0, d->cd - dt);
    if (d->phase == 0) { /* spread */
        double s = whitw2_accel(d, WHITW2_SPREAD_ACC, WHITW2_SPREAD_MAX, dt);
        d->x += d->hx * s;
        d->y += d->hy * s;
        d->age += dt;
        if (d->age + 1e-9 < ud->p[0]) return;
        d->phase = 1;
    }
    bool tgt_ok = (d->tgt_slot >= 0 && t6_valid_slot(b, d->tgt_slot) &&
                   b->units[d->tgt_slot].id == d->tgt_id &&
                   sh_kit_can_target_enemy(b, u, &b->units[d->tgt_slot], true, false, false));
    if (d->phase == 3 && !tgt_ok) {
        double h = WHITW2_REAPPEAR_SIDE * 0.5;
        double ox = sh_rng_range(&b->rng, -h, h);
        double oy = sh_rng_range(&b->rng, -h, h);
        if (d->tgt_slot >= 0 && t6_valid_slot(b, d->tgt_slot)) {
            d->x = b->units[d->tgt_slot].x + ox;
            d->y = b->units[d->tgt_slot].y + oy;
        }
        d->tgt_slot = -1;
        d->tgt_id = -1;
        d->phase = 1;
    } else if (d->phase == 2 && !tgt_ok) {
        d->tgt_slot = -1;
        d->tgt_id = -1;
        d->phase = 1;
    }
    if (d->phase == 1) { /* seek */
        int32_t tslot = whitw2_pick_drone_target(b, u, d);
        if (tslot < 0) {
            if (!d->has_orbit) {
                d->has_orbit = true;
                d->ocx = d->x - d->hy * WHITW2_ORBIT_R;
                d->ocy = d->y + d->hx * WHITW2_ORBIT_R;
            }
            double a = sh_atan2(d->y - d->ocy, d->x - d->ocx) + (WHITW2_ORBIT_V / WHITW2_ORBIT_R) * dt;
            d->x = d->ocx + WHITW2_ORBIT_R * sh_cos(a);
            d->y = d->ocy + WHITW2_ORBIT_R * sh_sin(a);
            d->hx = -sh_sin(a);
            d->hy = sh_cos(a);
            return;
        }
        d->tgt_slot = tslot;
        d->tgt_id = b->units[tslot].id;
        d->phase = 2;
        d->v = WHITW2_CHASE_V0;
        d->has_orbit = false;
    }
    ShUnit *t = &b->units[d->tgt_slot];
    if (d->phase == 2) { /* chase */
        double s = whitw2_accel(d, WHITW2_CHASE_ACC, WHITW2_CHASE_MAX, dt);
        if (sh_body_dist(t, d->x, d->y) > s + 1e-9) {
            double dx = t->x - d->x, dy = t->y - d->y, L = sh_hypot_fast(dx, dy);
            if (L > 1e-9) { d->hx = dx / L; d->hy = dy / L; }
            d->x += d->hx * s;
            d->y += d->hy * s;
            return;
        }
        d->phase = 3;
        if (ud->p[3] > 0.0) sh_kit_apply_fear(ud->rt, b, u->slot, d->tgt_slot, ud->p[3], false);
    }
    d->x = t->x;
    d->y = t->y;
    if (d->cd > 1e-9 || !t->alive || !u->alive) return;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    d->cd = us->interval;
    double fmax_val = ud->u.whitw2.base_funnel_max * (ud->u.whitw2.wolf_stage >= 1 ? ud->p[7] : 1.0);
    d->ramp = (d->ramp_id == t->id) ? fmin(fmax_val, d->ramp + SH_FUNNEL_DELTA_DEFAULT) : SH_FUNNEL_INIT_DEFAULT;
    d->ramp_id = t->id;
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 0.0);
    o.flat_amount = us->atk * us->atk_scale_mul * d->ramp;
    sh_kit_deal_damage(b, u->slot, d->tgt_slot, &o);
}

static void whitw2_s1_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (ud) { ud->u.whitw2.lazy_slot = -1; ud->u.whitw2.lazy_id = -1; }
    if (u && u->ally_idx >= 0 && b && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.no_attack = true;
    }
}

static void whitw2_s1_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason; (void)user_data;
    if (u && u->ally_idx >= 0 && b && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.no_attack = false;
    }
}

static void whitw2_s2_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    t6_save_range(ud, b, u);
    t6_set_range(b, u, T6_GRID_3_18, 14);
    ud->u.whitw2.hunt_cnt = 0;
}

static void whitw2_s2_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                             ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (ud) t6_restore_range(ud, b, u);
}

static void whitw2_s2_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                                bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
    if (fn <= 0) return;
    int32_t n = whitw2_drone_count(ud);
    double fmax_val = ud->u.whitw2.base_funnel_max * (ud->u.whitw2.wolf_stage >= 1 ? ud->p[7] : 1.0);
    for (int32_t i = 0; i < n; i++) {
        int32_t pick = sh_kit_pick_random_target(b, foes, fn);
        if (pick < 0) continue;
        double sc = sh_kit_funnel_step(ud->rt, b, u->slot, b->units[pick].id,
                                       SH_FUNNEL_INIT_DEFAULT, SH_FUNNEL_DELTA_DEFAULT, fmax_val);
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
        o.is_attack = true;
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, pick, &o);
        if (b->units[pick].alive && ud->p[3] > 0.0 && sh_rng_chance(&b->rng, ud->p[5])) {
            sh_kit_apply_fear(ud->rt, b, u->slot, pick, ud->p[3], false);
        }
    }
}

static void whitw2_s3_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    t6_save_profile(ud, b, u);
    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.no_attack = true;
    }
    ud->u.whitw2.drone_cnt = 0;
    ud->u.whitw2.drone_dot_acc = 0.0;
    whitw2_release_drones(u, ud, whitw2_drone_count(ud));
}

static void whitw2_s3_on_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u || ud->u.whitw2.drone_cnt <= 0) return;

    int32_t need = whitw2_drone_count(ud) - ud->u.whitw2.drone_cnt;
    if (need > 0) whitw2_release_drones(u, ud, need);

    for (int32_t k = 0; k < ud->u.whitw2.drone_cnt; k++) {
        if (!u->alive) return;
        whitw2_fly_drone(b, u, ud, &ud->u.whitw2.drones[k], dt);
    }
    if (!u->alive) return;

    /* Collect unique enemies within attack@range_radius of any drone */
    int32_t near[SH_MAX_ENEMIES];
    int32_t nn = 0;
    double rad = ud->p[1];
    for (int32_t k = 0; k < ud->u.whitw2.drone_cnt; k++) {
        int32_t sub[SH_MAX_ENEMIES];
        int32_t sn = sh_kit_enemies_in_radius(b, u->slot, ud->u.whitw2.drones[k].x, ud->u.whitw2.drones[k].y,
                                              rad, true, false, false, sub, SH_MAX_ENEMIES);
        for (int32_t j = 0; j < sn; j++) {
            bool dup = false;
            for (int32_t m = 0; m < nn; m++) if (near[m] == sub[j]) { dup = true; break; }
            if (!dup && nn < SH_MAX_ENEMIES) near[nn++] = sub[j];
        }
    }
    if (ud->p[4] != 0.0) {
        double mm = fmax(0.0, 1.0 + ud->p[4]);
        for (int32_t i = 0; i < nn; i++) {
            ShKitBuffSpec sb; memset(&sb, 0, sizeof(sb));
            if (mm <= 0.0) sb.zero_move_mul = true; else sb.move_mul = mm;
            sb.refresh = SH_REFRESH_REPLACE;
            sh_kit_add_timed_buff(b, near[i], u->slot, "whitw2:slow", 0.2, &sb);
        }
    }
    ud->u.whitw2.drone_dot_acc += dt;
    if (ud->u.whitw2.drone_dot_acc + 1e-9 >= 1.0) {
        ud->u.whitw2.drone_dot_acc -= 1.0;
        for (int32_t i = 0; i < nn; i++) {
            if (!u->alive) return;
            if (b->units[near[i]].alive) {
                ShKitDmgOpts o;
                sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, ud->p[2]);
                o.is_skill = true;
                o.is_dot = true;
                sh_kit_deal_damage(b, u->slot, near[i], &o);
            }
        }
    }
}

static void whitw2_s3_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                             ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    t6_restore_profile(ud, b, u);
    ud->u.whitw2.drone_cnt = 0;
}

static void whitw2_on_tick(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u)) return;
    double dt = (ctx && ctx->dt > 0.0) ? ctx->dt : SH_TICK;

    if (u->deploy_seq != ud->deploy_seq) {
        ud->deploy_seq = u->deploy_seq;
        ud->u.whitw2.wolf_stage = 0;
        if (u->ally_idx >= 0 && b->ally_ranges) {
            b->ally_ranges[u->ally_idx].profile.multi_hit = ud->u.whitw2.base_hits;
        }
    }

    /* Talent 1: Alpha Wolf stage progression every t0.interval (20s) */
    ud->u.whitw2.wolf_acc += dt;
    if (ud->u.whitw2.wolf_acc + 1e-9 >= 1.0) {
        ud->u.whitw2.wolf_acc = 0.0;
        int32_t st = (int32_t)floor((b->time - u->deployed_at + 1e-6) / ud->p[6]);
        if (st > 3) st = 3;
        if (st > ud->u.whitw2.wolf_stage) {
            ud->u.whitw2.wolf_stage = st;
            if (st >= 3 && u->ally_idx >= 0 && b->ally_ranges) {
                b->ally_ranges[u->ally_idx].profile.multi_hit = ud->u.whitw2.base_hits + 1;
            }
        }
    }

    /* S1 toggle: whole-field lock on non-moving enemies (fallback: own range) */
    if (ud->skill_choice == 1 && sh_kit_skill_active(ud->rt, u->slot) &&
        t6_can_act(b, u) && u->atk_cd <= 0.0 && !(sh_unit_stats_fast(b, u)->flags & SH_FLAG_DISARM)) {
        int32_t ls = ud->u.whitw2.lazy_slot;
        bool ok = (ls >= 0 && t6_valid_slot(b, ls) && b->units[ls].id == ud->u.whitw2.lazy_id &&
                   sh_kit_can_target_enemy(b, u, &b->units[ls], true, false, false) &&
                   t6_is_still_enemy(b, &b->units[ls]));
        if (!ok) {
            int32_t cands[SH_MAX_ENEMIES];
            int32_t cn = 0;
            for (int32_t i = 0; i < b->enemy_count; i++) {
                int32_t es = b->enemy_slots[i];
                if (sh_kit_can_target_enemy(b, u, &b->units[es], true, false, false) &&
                    t6_is_still_enemy(b, &b->units[es])) {
                    cands[cn++] = es;
                }
            }
            ls = sh_kit_pick_random_target(b, cands, cn);
            ud->u.whitw2.lazy_slot = ls;
            ud->u.whitw2.lazy_id = ls >= 0 ? b->units[ls].id : -1;
        }
        int32_t tgt = ls;
        if (tgt < 0) {
            int32_t local_tgt = -1;
            if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, &local_tgt) > 0) {
                tgt = local_tgt;
            }
        }
        if (tgt >= 0) {
            const ShUnitStats *us = sh_unit_stats_fast(b, u);
            int32_t body_hits = (u->ally_idx >= 0 && b->ally_ranges && b->ally_ranges[u->ally_idx].profile.multi_hit > 0)
                                ? b->ally_ranges[u->ally_idx].profile.multi_hit : 2;
            ShKitDmgOpts bo;
            sh_kit_dmg_opts_default(&bo, SH_DMG_ARTS, 1.0);
            bo.is_attack = true;
            for (int32_t hi = 0; hi < body_hits && b->units[tgt].alive; hi++) {
                sh_kit_deal_damage(b, u->slot, tgt, &bo);
            }
            int32_t drones = (ud->u.whitw2.wolf_stage >= 3) ? 2 : 1;
            double fmax_val = ud->u.whitw2.base_funnel_max * (ud->u.whitw2.wolf_stage >= 1 ? ud->p[7] : 1.0);
            for (int32_t di = 0; di < drones && b->units[tgt].alive; di++) {
                double sc = sh_kit_funnel_step(ud->rt, b, u->slot, b->units[tgt].id,
                                               SH_FUNNEL_INIT_DEFAULT, SH_FUNNEL_DELTA_DEFAULT, fmax_val);
                ShKitDmgOpts fo;
                sh_kit_dmg_opts_default(&fo, SH_DMG_ARTS, sc);
                fo.is_attack = true;
                sh_kit_deal_damage(b, u->slot, tgt, &fo);
            }
            u->atk_cd = us->interval;
            u->last_attack_at = b->time;
            u->stat_attacks++;
            if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_ATTACK)) {
                ShHookCtx ac;
                sh_hook_ctx_init(&ac);
                ac.source_slot = u->slot;
                ac.unit_slot = u->slot;
                ac.target_slot = tgt;
                sh_hooks_emit(b->hooks, b, SH_HOOK_ATTACK, &ac);
            }
        }
    }
}

static void whitw2_on_damaged(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !ctx || ctx->source_slot != u->slot || ud->u.whitw2.wolf_stage < 2) return;
    if (!t6_valid_slot(b, ctx->target_slot) || !b->units[ctx->target_slot].alive ||
        b->units[ctx->target_slot].side != SH_SIDE_ENEMY) return;
    if (ud->p[8] > 0.0) {
        sh_kit_apply_status(b, ctx->target_slot, u->slot, SH_STATUS_SILENCE, ud->p[8], 0.0);
    }
}

static void whitw2_on_deploy(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !ctx || !t6_valid_slot(b, ctx->unit_slot)) return;
    const ShUnit *dep = &b->units[ctx->unit_slot];
    if (dep->kind != SH_KIND_OP || dep->player_idx != u->player_idx || !t6_is_siracusa(ud->rt, ctx->unit_slot)) return;
    if (ud->p[9] > 0.0) sh_kit_grant_sp(ud->rt, ctx->unit_slot, ud->p[9], SH_SP_REASON_GRANT);
}

static void whitw2_on_skill_start(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !ctx || !(ud->p[10] > 0.0) || !t6_valid_slot(b, ctx->unit_slot)) return;
    const ShUnit *dep = &b->units[ctx->unit_slot];
    if (dep->kind != SH_KIND_OP || dep->player_idx != u->player_idx || !t6_is_siracusa(ud->rt, ctx->unit_slot)) return;
    T6BattleData *bd = t6_get_battle_data(ud->rt, b);
    if (bd && dep->ally_idx >= 0 && dep->ally_idx < SH_MAX_ALLIES) {
        if (bd->sira_honored_seq[dep->ally_idx] == dep->deploy_seq) return;
        bd->sira_honored_seq[dep->ally_idx] = dep->deploy_seq;
    }
    ShKitBuffSpec hb; memset(&hb, 0, sizeof(hb));
    hb.aspd = ud->p[10]; hb.duration = INFINITY;
    sh_kit_add_buff(b, ctx->unit_slot, u->slot, "whitw2:honor", &hb);
}

static void whitw2_on_attack(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !ctx || (ctx->source_slot != u->slot && ctx->unit_slot != u->slot)) return;
    /* Mech-Accord base drone: 1 drone hit alongside each normal attack (not during S1/S2/S3, which handle their own drones) */
    if ((ud->skill_choice == 1 || ud->skill_choice == 2 || ud->skill_choice == 3) && sh_kit_skill_active(ud->rt, u->slot)) return;
    int32_t tgt = (t6_valid_slot(b, ctx->target_slot) && b->units[ctx->target_slot].side == SH_SIDE_ENEMY &&
                   b->units[ctx->target_slot].alive) ? ctx->target_slot : -1;
    if (tgt < 0 && sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, &tgt) <= 0) return;
    int32_t drones = (ud->u.whitw2.wolf_stage >= 3) ? 2 : 1;
    double fmax_val = ud->u.whitw2.base_funnel_max * (ud->u.whitw2.wolf_stage >= 1 ? ud->p[7] : 1.0);
    for (int32_t di = 0; di < drones && b->units[tgt].alive; di++) {
        double sc = sh_kit_funnel_step(ud->rt, b, u->slot, b->units[tgt].id,
                                       SH_FUNNEL_INIT_DEFAULT, SH_FUNNEL_DELTA_DEFAULT, fmax_val);
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
        sh_kit_deal_damage(b, u->slot, tgt, &o);
    }
}

static bool kit_whitw2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T6UnitData *ud = t6_alloc_unit(ctx);
    if (!ud) return false;
    ud->skill_choice = t6_skill_choice(ctx, "skchr_whitw2_1", "skchr_whitw2_2", "skchr_whitw2_3", 3);
    ud->is_default_skill = (ud->skill_choice == 3);

    ud->p[0]  = fmax(0.0, sh_kit_bb_lookup(ctx->skill_bb, "attack@times", 1.3));
    ud->p[1]  = sh_kit_bb_lookup(ctx->skill_bb, "attack@range_radius", 0.9);
    ud->p[2]  = sh_kit_bb_lookup(ctx->skill_bb, "attack@magic_atk_scale", 0.70);
    ud->p[3]  = sh_kit_bb_lookup(ctx->skill_bb, "attack@fear", 4.0);
    ud->p[4]  = sh_kit_bb_lookup(ctx->skill_bb, "attack@move_speed", -0.45);
    ud->p[5]  = sh_kit_bb_lookup(ctx->skill_bb, "attack@prob", 0.25);
    ud->ip[0] = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "attack@cnt", 3.0));
    if (ud->ip[0] < 0) ud->ip[0] = 0;

    ud->p[6]  = fmax(1.0, sh_kit_talent_bb(u, 0, "interval", 20.0));
    ud->p[7]  = sh_kit_talent_bb(u, 0, "scale", 1.10);
    ud->p[8]  = sh_kit_talent_bb(u, 0, "attack@silence_duration", 2.0);
    ud->p[9]  = sh_kit_talent_bb(u, 1, "sp", 5.0);
    ud->p[10] = sh_kit_talent_bb(u, 1, "attack_speed", 10.0);

    ud->u.whitw2.base_funnel_max = SH_FUNNEL_MAX_DEFAULT;
    ud->u.whitw2.base_hits = (ud->skill_choice == 1) ? 2 : 1;
    if (ud->skill_choice == 1 && u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.multi_hit = 2;
    }

    if (ud->skill_choice == 1) {
        ShKitBuffSpec sb; memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb_lookup(ctx->skill_bb, "atk", 0.55);
        ShSkillRuntime *sk = sh_kit_setup_skill_toggle(
            ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
            sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 40.0),
            sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 20.0),
            0.0, &sb, whitw2_s1_on_start, whitw2_s1_on_end, NULL, ud);
        if (sk) sk->manual = true;
    } else if (ud->skill_choice == 2) {
        ShKitBuffSpec sb; memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb_lookup(ctx->skill_bb, "atk", 0.90);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(
            ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
            sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 30.0),
            sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 15.0),
            t6_dur(ctx->skill_bb, 20.0),
            &sb, whitw2_s2_on_start, whitw2_s2_on_end, NULL, ud);
        t6_set_trig_range(sk, T6_GRID_3_18, 14);
        if (sk) sk->on_attack = whitw2_s2_on_attack;
    } else {
        ShKitBuffSpec sb; memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb_lookup(ctx->skill_bb, "atk", 0.95);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_GDGLOW_SKILL_2, SH_SP_TIME,
                                    sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 45.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 30.0),
                                    t6_dur(ctx->skill_bb, 40.0),
                                    &sb, whitw2_s3_on_start, whitw2_s3_on_end, whitw2_s3_on_tick, ud);
        if (sk) sk->manual = true;
    }

    t6_hook_on(ctx->rt, u->slot, SH_HOOK_ATTACK, whitw2_on_attack, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_TICK, whitw2_on_tick, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_DAMAGED, whitw2_on_damaged, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_DEPLOY, whitw2_on_deploy, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_SKILL_START, whitw2_on_skill_start, ud, 0);
    return true;
}

/* =========================================================================
 * 19. Degenbrecher / Blkkgt (chess_char_6_19_a / char_4116_blkkgt)
 *     S1: Instant attack-SP: 3x3 up to 5 ground foes, 2 hits at atk_scale_s1;
 *     S2: 2-charge attack-SP: front foes 2 slashes (3 if blocked) at dot_scale;
 *     S3: Duration (10 slashes every 0.3s, invulnerable + stun/freeze immune,
 *         can hit air + periodic pull) + finale blow + strong pull (default);
 *     T1: Born Warrior (prob crit dmg mul + Tremble; boosted during skill/finale);
 *     T2: Living Legend (DEF ignore % vs Tremble; module: +ATK%, flat DEF ign,
 *         first ground enter range -> 6s Tremble, +10% skill dmg).
 * ========================================================================= */

static void blkkgt_do_slash(ShBattle *b, ShUnit *u, T6UnitData *ud, double scale) {
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_pick_n_targets(b, u->slot, T6_STORM_GRID, 13, SH_SORT_NEAREST_GOAL,
                                       ud->ip[0], true, false, foes);
    for (int32_t i = 0; i < fn; i++) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, scale);
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, foes[i], &o);
    }
}

static void blkkgt_do_pull(ShBattle *b, ShUnit *u, int32_t force, bool toward_center) {
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, T6_STORM_GRID, 13, true, false, false, foes, SH_MAX_ENEMIES);
    for (int32_t i = 0; i < fn; i++) {
        if (toward_center) sh_kit_pull_toward(b, u->slot, foes[i], force, SH_PULL_STOP_RADIUS);
        else sh_kit_pull_to_front(b, u->slot, foes[i], force);
    }
}

static void blkkgt_s1_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                                bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_pick_n_targets(b, u->slot, SH_KIT_GRID_NINE, 9, SH_SORT_NEAREST_GOAL,
                                       ud->ip[0], false, true, foes);
    for (int32_t i = 0; i < fn; i++) {
        for (int32_t h = 0; h < 2 && b->units[foes[i]].alive; h++) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, ud->p[0]);
            o.is_attack = true;
            o.is_skill = true;
            sh_kit_deal_damage(b, u->slot, foes[i], &o);
        }
    }
}

static void blkkgt_s2_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_pick_n_targets(b, u->slot, T6_GRID_1_4, 6, SH_SORT_NEAREST_GOAL,
                                       ud->ip[0], false, true, foes);
    ud->u.blkkgt.dgb_finale = true; /* skill active prob boost */
    for (int32_t i = 0; i < fn; i++) {
        int32_t cnt = (b->units[foes[i]].blocked_by >= 0) ? ud->ip[2] : ud->ip[1];
        for (int32_t h = 0; h < cnt && b->units[foes[i]].alive; h++) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, ud->p[1]);
            o.is_skill = true;
            sh_kit_deal_damage(b, u->slot, foes[i], &o);
        }
    }
    ud->u.blkkgt.dgb_finale = false;
}

static void blkkgt_s3_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    t6_save_profile(ud, b, u);
    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.no_attack = true;
    }
    ud->u.blkkgt.dgb_active = true;
    ud->u.blkkgt.slash_done = 1;
    ud->u.blkkgt.slash_total = ud->ip[3];
    ud->u.blkkgt.slash_acc = 0.0;
    ud->u.blkkgt.pull_acc = 0.0;
    ShKitBuffSpec inv; memset(&inv, 0, sizeof(inv));
    inv.flags = SH_FLAG_INVULNERABLE;
    inv.visible = true;
    sh_kit_add_timed_buff(b, u->slot, u->slot, "blkkgt:slashes",
                          (double)ud->ip[3] * ud->p[2] + 1.0, &inv);
    blkkgt_do_slash(b, u, ud, ud->p[4]);
}

static void blkkgt_s3_on_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u || !ud->u.blkkgt.dgb_active) return;
    ud->u.blkkgt.slash_acc += dt;
    ud->u.blkkgt.pull_acc += dt;
    while (ud->u.blkkgt.slash_acc + 1e-9 >= ud->p[2] &&
           ud->u.blkkgt.slash_done < ud->u.blkkgt.slash_total) {
        ud->u.blkkgt.slash_acc -= ud->p[2];
        ud->u.blkkgt.slash_done++;
        blkkgt_do_slash(b, u, ud, ud->p[4]);
    }
    if (ud->u.blkkgt.pull_acc + 1e-9 >= ud->p[3]) {
        ud->u.blkkgt.pull_acc -= ud->p[3];
        blkkgt_do_pull(b, u, ud->ip[4], false);
    }
}

static void blkkgt_s3_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                             ShSkillEndReason reason, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    ud->u.blkkgt.dgb_active = false;
    sh_kit_remove_buff_tag(b, u->slot, "blkkgt:slashes");
    t6_restore_profile(ud, b, u);
    if (reason == SH_SK_END_DEATH || !u->alive) return;
    ud->u.blkkgt.dgb_finale = true;
    blkkgt_do_slash(b, u, ud, ud->p[5]);
    ud->u.blkkgt.dgb_finale = false;
    blkkgt_do_pull(b, u, ud->ip[5], true);
}

static void blkkgt_on_before_status(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !ctx || ctx->target_slot != u->slot || !ud->u.blkkgt.dgb_active) return;
    if (ctx->status == SH_STATUS_STUN || ctx->status == SH_STATUS_FREEZE) ctx->cancel = true;
}

static void blkkgt_on_tick(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    (void)ctx;
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u) || !(ud->p[12] > 0.0)) return;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, false, true, false, foes, SH_MAX_ENEMIES);
    for (int32_t i = 0; i < fn; i++) {
        int32_t eid = b->units[foes[i]].id;
        bool seen = false;
        for (int32_t k = 0; k < ud->u.blkkgt.seen_cnt; k++) {
            if (ud->u.blkkgt.seen_ids[k] == eid) { seen = true; break; }
        }
        if (seen) continue;
        if (ud->u.blkkgt.seen_cnt < T6_MAX_TRACKED_FOES) {
            ud->u.blkkgt.seen_ids[ud->u.blkkgt.seen_cnt++] = eid;
        }
        sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_TREMBLE, ud->p[12], 0.0);
    }
}

static void blkkgt_on_hit(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !ctx || ctx->source_slot != u->slot || !t6_valid_slot(b, ctx->target_slot)) return;
    const ShUnit *t = &b->units[ctx->target_slot];
    if (t->side != SH_SIDE_ENEMY) return;
    if (ud->p[9] > 0.0 && (t6_has_status(b, t, SH_STATUS_TREMBLE) ||
                           (sh_unit_stats_fast(b, (ShUnit *)t)->flags & SH_FLAG_TREMBLE))) {
        ctx->def_ign_pct += ud->p[9];
    }
    bool sk_boost = sh_kit_skill_active(ud->rt, u->slot) || ud->u.blkkgt.dgb_finale;
    double p = sk_boost ? ud->p[13] : ud->p[6];
    if (p > 0.0 && (p >= 1.0 || sh_rng_chance(&b->rng, p))) {
        ctx->amount *= ud->p[7];
        if (ud->p[8] > 0.0 && t->alive) {
            sh_kit_apply_status(b, ctx->target_slot, u->slot, SH_STATUS_TREMBLE, ud->p[8], 0.0);
        }
    }
    if (ud->p[10] > 1.0 && sk_boost) ctx->mul *= ud->p[10];
}

static bool kit_blkkgt(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T6UnitData *ud = t6_alloc_unit(ctx);
    if (!ud) return false;
    ud->skill_choice = t6_skill_choice(ctx, "skchr_blkkgt_1", "skchr_blkkgt_2", "skchr_blkkgt_3", 3);
    ud->is_default_skill = (ud->skill_choice == 3);

    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.multi_hit = 2;
    }

    ud->ip[0] = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "max_target", 5.0));
    if (ud->ip[0] < 1) ud->ip[0] = 5;
    ud->p[0]  = sh_kit_bb_lookup(ctx->skill_bb, "atk_scale_s1", 2.0);
    ud->p[1]  = sh_kit_bb_lookup(ctx->skill_bb, "dot_scale", 2.2);
    ud->ip[1] = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "blkkgt_s_2[not_blocked].trig_cnt", 2.0));
    ud->ip[2] = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "blkkgt_s_2[blocked].trig_cnt", 3.0));
    ud->ip[3] = 10; /* 10 slashes */
    ud->p[2]  = fmax(0.05, sh_kit_bb_lookup(ctx->skill_bb, "d_hit_interval", 0.3));
    ud->p[3]  = fmax(0.1, sh_kit_bb_lookup(ctx->skill_bb, "p_hit_interval", 1.0));
    ud->p[4]  = sh_kit_bb_lookup(ctx->skill_bb, "d_atk_scale", 1.6);
    ud->p[5]  = sh_kit_bb_lookup(ctx->skill_bb, "e_atk_scale_end", 3.8);
    ud->ip[4] = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "p_force", 1.0));
    ud->ip[5] = (int32_t)floor(sh_kit_bb_lookup(ctx->skill_bb, "e_force", 2.0));

    ud->p[6]  = sh_kit_talent_bb(u, 0, "prob", 0.25);
    ud->p[7]  = sh_kit_talent_bb(u, 0, "atk_scale", 1.45);
    ud->p[8]  = sh_kit_talent_bb(u, 0, "not_combat", 5.0);
    ud->p[9]  = sh_kit_talent_bb(u, 1, "def_penetrate", 0.25);
    ud->p[10] = sh_kit_trait_bb(u, "damage_scale", 1.0);
    ud->p[12] = sh_kit_talent_bb(u, 1, "not_combat", 0.0);
    ud->p[13] = sh_kit_bb_lookup(ctx->skill_bb, "prob", 1.0);

    double pen_flat = sh_kit_trait_bb(u, "def_penetrate_fixed", 0.0);
    double leg_atk = sh_kit_talent_bb(u, 1, "atk", 0.0);
    if (pen_flat > 0.0 || leg_atk != 0.0) {
        ShKitBuffSpec cb; memset(&cb, 0, sizeof(cb));
        cb.def_ignore_flat = pen_flat; cb.atk_pct = leg_atk; cb.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "blkkgt:contract", &cb);
    }

    if (ud->skill_choice == 1) {
        ShSkillRuntime *sk = sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_CUSTOM_RANGE, SH_SP_ATTACK,
                                   sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 5.0),
                                   sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 0.0),
                                   true, NULL, blkkgt_s1_on_attack, ud);
        if (sk) sk->manual = true;
        t6_set_trig_range(sk, SH_KIT_GRID_NINE, 9);
    } else if (ud->skill_choice == 2) {
        ShSkillRuntime *sk = sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_CUSTOM_RANGE, SH_SP_ATTACK,
                                   sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 8.0),
                                   sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 4.0),
                                   2, false, blkkgt_s2_on_start, NULL, NULL, ud);
        if (sk) sk->manual = true;
        t6_set_trig_range(sk, T6_GRID_1_4, 6);
    } else {
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_CUSTOM_RANGE, SH_SP_ATTACK,
                                    sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 20.0),
                                    sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 15.0),
                                    (double)ud->ip[3] * ud->p[2],
                                    NULL, blkkgt_s3_on_start, blkkgt_s3_on_end, blkkgt_s3_on_tick, ud);
        t6_set_trig_range(sk, T6_STORM_GRID, 13);
    }

    t6_hook_on(ctx->rt, u->slot, SH_HOOK_TICK, blkkgt_on_tick, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_HIT, blkkgt_on_hit, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_BEFORE_STATUS, blkkgt_on_before_status, ud, 0);
    return true;
}

/* =========================================================================
 * 20. Eyjafjalla the Hvit Aska / Agoat2 (chess_char_6_20_a / char_1016_agoat2)
 *     S1: Toggle (SP_FULL) ATK+/2 heal targets + 1s element gauge recovery aura;
 *     S2: Instant heal all allies in range + shared Elemental Veil pool (12s);
 *     S3: Duration global 5-shot heal burst + amplifies T2 by talent_scale (default);
 *     T1: Mist (normal heals stack 3x 6s HoT + element recovery with cached ATK);
 *     T2: Ash Healing (HP% aura + elemental injury reduction, boosted during S3);
 *     Module: +ASPD when ally in range has elemental load > 0.
 * ========================================================================= */

static void agoat2_add_mist(ShBattle *b, ShUnit *u, T6UnitData *ud, int32_t aslot) {
    if (!(ud->p[5] > 0.0) || !t6_valid_slot(b, aslot)) return;
    double cur_atk = sh_unit_stats_fast(b, u)->atk;
    int32_t aid = b->units[aslot].id;
    int32_t free_i = -1;
    for (int32_t i = 0; i < T6_MAX_MISTS; i++) {
        if (ud->u.agoat2.mists[i].active && ud->u.agoat2.mists[i].id == aid) {
            if (ud->u.agoat2.mists[i].stacks < ud->ip[0]) ud->u.agoat2.mists[i].stacks++;
            ud->u.agoat2.mists[i].left = ud->p[6];
            ud->u.agoat2.mists[i].cached_atk = cur_atk;
            return;
        }
        if (!ud->u.agoat2.mists[i].active && free_i < 0) free_i = i;
    }
    if (free_i >= 0) {
        ud->u.agoat2.mists[free_i].active = true;
        ud->u.agoat2.mists[free_i].slot = aslot;
        ud->u.agoat2.mists[free_i].id = aid;
        ud->u.agoat2.mists[free_i].stacks = 1;
        ud->u.agoat2.mists[free_i].left = ud->p[6];
        ud->u.agoat2.mists[free_i].acc = 0.0;
        ud->u.agoat2.mists[free_i].cached_atk = cur_atk;
    }
}

static void agoat2_s1_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk; (void)b; (void)u;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (ud) ud->u.agoat2.s1_acc = 0.0;
}

static void agoat2_s1_on_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    ud->u.agoat2.s1_acc += dt;
    if (ud->u.agoat2.s1_acc + 1e-9 < 1.0) return;
    ud->u.agoat2.s1_acc -= 1.0;
    double v = sh_unit_stats_fast(b, u)->atk * ud->p[1];
    if (v > 0.0) {
        int32_t allies[SH_MAX_ALLIES];
        int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, false, allies, SH_MAX_ALLIES);
        for (int32_t i = 0; i < an; i++) sh_heal_element(b, allies[i], SH_ELEM_COUNT, v);
    }
}

static void agoat2_s2_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, false, allies, SH_MAX_ALLIES);
    ud->u.agoat2.in_hot = true;
    for (int32_t i = 0; i < an; i++) {
        if (ud->p[4] > 0.0) sh_heal_element(b, allies[i], SH_ELEM_COUNT, us->atk * ud->p[4]);
        ShUnit *a = &b->units[allies[i]];
        if (a->hp < sh_unit_stats_fast(b, a)->max_hp) {
            sh_kit_heal(b, u->slot, allies[i], us->atk, false, 0.0, false);
        }
    }
    ud->u.agoat2.in_hot = false;
    /* Create / refresh Elemental Veil pool over her current range */
    ud->u.agoat2.veil_pool = us->atk * ud->p[2];
    ud->u.agoat2.veil_until = b->time + ud->p[3];
    if (u->ally_idx >= 0 && b->ally_ranges) {
        memcpy(ud->u.agoat2.veil_bits, b->ally_ranges[u->ally_idx].range_key_bits, sizeof(ud->u.agoat2.veil_bits));
    }
}

static void agoat2_s3_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u,
                                bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    T6UnitData *ud = (T6UnitData *)user_data;
    if (!ud || !b || !u) return;
    /* 5-shot global heal burst, cycling injured allies when fewer than 5 exist */
    int32_t inj[SH_MAX_ALLIES];
    int32_t in = 0;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t as = b->ally_slots[i];
        ShUnit *a = &b->units[as];
        if (!sh_kit_unit_up(a) || a->kind == SH_KIND_DEVICE || a->player_idx != u->player_idx) continue;
        if (a->hp < sh_unit_stats_fast(b, a)->max_hp - 1e-9 || sh_kit_elem_load(a) > 1e-9) {
            inj[in++] = as;
        }
    }
    if (in <= 0) return;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    double heal_amt = us->atk * ud->p[0];
    double elem_amt = us->atk * ud->p[4] * ud->p[0];
    for (int32_t shot = 0; shot < 5; shot++) {
        int32_t target = inj[shot % in];
        sh_kit_heal(b, u->slot, target, heal_amt, false, 0.0, false);
        if (elem_amt > 0.0) sh_heal_element(b, target, SH_ELEM_COUNT, elem_amt);
    }
}

static void agoat2_on_tick(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !sh_kit_unit_up(u)) return;
    double dt = (ctx && ctx->dt > 0.0) ? ctx->dt : SH_TICK;

    /* Tick Talent 1 Mist HoTs */
    for (int32_t i = 0; i < T6_MAX_MISTS; i++) {
        if (!ud->u.agoat2.mists[i].active) continue;
        ud->u.agoat2.mists[i].left -= dt;
        int32_t as = ud->u.agoat2.mists[i].slot;
        if (ud->u.agoat2.mists[i].left <= 0.0 || !t6_valid_slot(b, as) ||
            b->units[as].id != ud->u.agoat2.mists[i].id || !sh_kit_unit_up(&b->units[as])) {
            ud->u.agoat2.mists[i].active = false;
            continue;
        }
        ud->u.agoat2.mists[i].acc += dt;
        if (ud->u.agoat2.mists[i].acc + 1e-9 >= 1.0) {
            ud->u.agoat2.mists[i].acc -= 1.0;
            double amt = ud->u.agoat2.mists[i].cached_atk * ud->p[5] * (double)ud->u.agoat2.mists[i].stacks;
            sh_heal_element(b, as, SH_ELEM_COUNT, amt * ud->p[4]);
            ShUnit *a = &b->units[as];
            if (a->hp < sh_unit_stats_fast(b, a)->max_hp) {
                ud->u.agoat2.in_hot = true;
                sh_kit_heal(b, u->slot, as, amt, false, 0.0, false);
                ud->u.agoat2.in_hot = false;
            }
        }
    }

    /* Talent 2: Ash Healing aura (0.5s) */
    ud->u.agoat2.ash_acc += dt;
    if (ud->u.agoat2.ash_acc + 1e-9 >= 0.5) {
        ud->u.agoat2.ash_acc = 0.0;
        double f = (ud->is_default_skill && sh_kit_skill_active(ud->rt, u->slot)) ? ud->p[9] : 1.0;
        ud->u.agoat2.cur_ep_cut = fmin(1.0, ud->p[8] * f);
        int32_t allies[SH_MAX_ALLIES];
        int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, false, allies, SH_MAX_ALLIES);
        for (int32_t i = 0; i < an; i++) {
            ShKitBuffSpec ab; memset(&ab, 0, sizeof(ab));
            ab.hp_pct = ud->p[7] * f;
            ab.refresh = SH_REFRESH_REPLACE;
            sh_kit_add_timed_buff(b, allies[i], u->slot, "agoat2:ash", 0.75, &ab);
        }
    }

    /* Module: +ASPD when any ally in range has elem load > 0 */
    if (ud->p[10] != 0.0) {
        ud->u.agoat2.linger_acc += dt;
        if (ud->u.agoat2.linger_acc + 1e-9 >= 0.25) {
            ud->u.agoat2.linger_acc = 0.0;
            int32_t allies[SH_MAX_ALLIES];
            int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, false, allies, SH_MAX_ALLIES);
            bool any_load = false;
            for (int32_t i = 0; i < an; i++) {
                if (sh_kit_elem_load(&b->units[allies[i]]) > 0.0) { any_load = true; break; }
            }
            if (any_load) {
                ShKitBuffSpec lb; memset(&lb, 0, sizeof(lb));
                lb.aspd = ud->p[10]; lb.refresh = SH_REFRESH_REPLACE;
                sh_kit_add_timed_buff(b, u->slot, u->slot, "agoat2:linger", 0.4, &lb);
            }
        }
    }
}

static void agoat2_on_heal(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !ctx || ctx->source_slot != u->slot || ud->u.agoat2.in_hot) return;
    agoat2_add_mist(b, u, ud, ctx->target_slot);
    if (ud->p[4] > 0.0 && ctx->amount > 0.0) {
        sh_heal_element(b, ctx->target_slot, SH_ELEM_COUNT, ctx->amount * ud->p[4]);
    }
}

static void agoat2_on_elem_hit(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    T6UnitData *ud = (T6UnitData *)user_ctx;
    ShUnit *u = t6_unit_of(ud, b);
    if (!u || !ctx || !t6_valid_slot(b, ctx->target_slot)) return;
    const ShUnit *t = &b->units[ctx->target_slot];
    if (t->side != SH_SIDE_ALLY) return;

    /* Talent 2: Ash Healing elemental damage cut */
    if (ud->u.agoat2.cur_ep_cut > 0.0 && sh_kit_has_buff(b, ctx->target_slot, "agoat2:ash")) {
        ctx->mul *= fmax(0.0, 1.0 - ud->u.agoat2.cur_ep_cut);
    }

    /* S2 Elemental Veil barrier pool */
    if (ud->u.agoat2.veil_pool > 1e-9 && b->time < ud->u.agoat2.veil_until &&
        t6_unit_in_bits(t, ud->u.agoat2.veil_bits)) {
        double eff = ctx->amount * ctx->mul;
        if (eff > 0.0) {
            double take = fmin(ud->u.agoat2.veil_pool, eff);
            ud->u.agoat2.veil_pool -= take;
            if (take >= eff - 1e-9) {
                ctx->cancel = true;
            } else {
                ctx->mul *= (eff - take) / eff;
            }
        }
    }
}

static bool kit_agoat2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T6UnitData *ud = t6_alloc_unit(ctx);
    if (!ud) return false;
    ud->skill_choice = t6_skill_choice(ctx, "skchr_agoat2_1", "skchr_agoat2_2", "skchr_agoat2_3", 3);
    ud->is_default_skill = (ud->skill_choice == 3);

    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.is_heal = true;
    }

    ud->p[0]  = sh_kit_bb_lookup(ctx->skill_bb, "attack@heal_scale", 0.50);
    ud->p[1]  = sh_kit_bb_lookup(ctx->skill_bb, "ep_heal_ratio", 0.25);
    ud->p[2]  = sh_kit_bb_lookup(ctx->skill_bb, "agoat2_s_2[shield].atk_scale",
                                 sh_kit_bb_lookup(ctx->skill_bb, "atk_scale", 5.0));
    ud->p[3]  = sh_kit_bb_lookup(ctx->skill_bb, "duration", 12.0);
    ud->p[4]  = sh_kit_trait_bb(u, "ep_heal_ratio", 0.50);
    ud->p[5]  = sh_kit_talent_bb(u, 0, "heal_scale", 0.10);
    ud->p[6]  = sh_kit_talent_bb(u, 0, "duration", 6.0);
    ud->ip[0] = (int32_t)floor(sh_kit_talent_bb(u, 0, "max_stack_cnt", 3.0));
    if (ud->ip[0] < 1) ud->ip[0] = 3;
    ud->p[7]  = sh_kit_talent_bb(u, 1, "max_hp", 0.08);
    ud->p[8]  = sh_kit_talent_bb(u, 1, "ep_damage_resistance", 0.15);
    ud->p[9]  = sh_kit_bb_lookup(ctx->skill_bb, "talent_scale", 2.0);
    ud->p[10] = sh_kit_trait_bb(u, "attack_speed", 0.0);
    ud->last_attacks = u->stat_attacks;

    if (ud->skill_choice == 1) {
        ShKitBuffSpec sb; memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb_lookup(ctx->skill_bb, "atk", 0.40);
        sb.max_targets = 1.0;
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
                                  sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 40.0),
                                  sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 20.0),
                                  0.0, &sb, agoat2_s1_on_start, NULL, agoat2_s1_on_tick, ud);
    } else if (ud->skill_choice == 2) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
                                   sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 20.0),
                                   sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 10.0),
                                   false, agoat2_s2_on_start, NULL, ud);
    } else {
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(
            ctx->rt, u->slot, SH_TRIG_GDGLOW_SKILL_2, SH_SP_TIME,
            sh_kit_bb_lookup(ctx->skill_bb, "sp_cost", 45.0),
            sh_kit_bb_lookup(ctx->skill_bb, "init_sp", 30.0),
            sh_kit_bb_lookup(ctx->skill_bb, "duration", 45.0),
            NULL, NULL, NULL, NULL, ud);
        if (sk) { sk->manual = true; sk->on_attack = agoat2_s3_on_attack; }
    }

    t6_hook_on(ctx->rt, u->slot, SH_HOOK_TICK, agoat2_on_tick, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_HEAL, agoat2_on_heal, ud, 0);
    t6_hook_on(ctx->rt, u->slot, SH_HOOK_ELEMENT_HIT, agoat2_on_elem_hit, ud, 20);
    return true;
}

/* =========================================================================
 * Tier 6 Registry Entry Table (ALL 20 Tier 6 Flagship Operators)
 * Registers BOTH char_* AND chess_char_6_* IDs via sh_opkit_register_batch.
 * ========================================================================= */

static const ShOpKitEntry k_tier6_entries[20] = {
    { "char_4193_lemuen", "chess_char_6_01_a", 6, kit_lemuen, "skchr_lemuen_3" },
    { "char_1046_sbell2", "chess_char_6_02_a", 6, kit_sbell2, "skchr_sbell2_3" },
    { "char_2026_yu",     "chess_char_6_03_a", 6, kit_yu,     "skchr_yu_3"     },
    { "char_1012_skadi2", "chess_char_6_04_a", 6, kit_skadi2, "skchr_skadi2_3" },
    { "char_472_pasngr",  "chess_char_6_05_a", 6, kit_pasngr, "skchr_pasngr_3" },
    { "char_4058_pepe",   "chess_char_6_06_a", 6, kit_pepe,   "skchr_pepe_3"   },
    { "char_1019_siege2", "chess_char_6_07_a", 6, kit_siege2, "skchr_siege2_3" },
    { "char_1020_reed2",  "chess_char_6_08_a", 6, kit_reed2,  "skchr_reed2_3"  },
    { "char_245_cello",   "chess_char_6_09_a", 6, kit_cello,  "skchr_cello_1"  },
    { "char_4146_nymph",  "chess_char_6_10_a", 6, kit_nymph,  "skchr_nymph_2"  },
    { "char_249_mlyss",   "chess_char_6_11_a", 6, kit_mlyss,  "skchr_mlyss_3"  },
    { "char_391_rosmon",  "chess_char_6_12_a", 6, kit_rosmon, "skchr_rosmon_2" },
    { "char_1041_angel2", "chess_char_6_13_a", 6, kit_angel2, "skchr_angel2_2" },
    { "char_4042_lumen",  "chess_char_6_14_a", 6, kit_lumen,  "skchr_lumen_3"  },
    { "char_4082_qiubai", "chess_char_6_15_a", 6, kit_qiubai, "skchr_qiubai_3" },
    { "char_1047_halo2",  "chess_char_6_16_a", 6, kit_halo2,  "skchr_halo2_3"  },
    { "char_1014_nearl2", "chess_char_6_17_a", 6, kit_nearl2, "skchr_nearl2_3" },
    { "char_1038_whitw2", "chess_char_6_18_a", 6, kit_whitw2, "skchr_whitw2_3" },
    { "char_4116_blkkgt", "chess_char_6_19_a", 6, kit_blkkgt, "skchr_blkkgt_3" },
    { "char_1016_agoat2", "chess_char_6_20_a", 6, kit_agoat2, "skchr_agoat2_3" },
};

static void t6_reset_battle(const ShBattle *b, const ShKitRuntime *rt) {
    for (int32_t i = 0; i < T6_UNIT_POOL_CAP; i++) {
        if (g_t6_units[i].in_use && ((b && g_t6_units[i].b == b) || (rt && g_t6_units[i].rt == rt))) {
            g_t6_units[i].in_use = false;
        }
    }
    for (int32_t i = 0; i < T6_BATTLE_POOL_CAP; i++) {
        if (g_t6_battles[i].in_use && ((b && g_t6_battles[i].b == b) || (rt && g_t6_battles[i].rt == rt))) {
            g_t6_battles[i].in_use = false;
        }
    }
}

SH_API void sh_opkits_register_tier6(ShOpKitRegistry *reg) {
    sh_kit_register_reset_cb(t6_reset_battle);
    sh_opkit_register_batch(reg, k_tier6_entries, 20);
}
