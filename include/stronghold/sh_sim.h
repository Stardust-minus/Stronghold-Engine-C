#ifndef STRONGHOLD_SH_SIM_H
#define STRONGHOLD_SH_SIM_H

#include "sh_types.h"
#include "sh_detmath.h"
#include "sh_rng.h"
#include "sh_grid.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Pool Capacities (zero-malloc deterministic tick execution)
 * ========================================================================= */

#define SH_MAX_PLAYERS        8
#define SH_MAX_UNITS          1024
#define SH_MAX_ALLIES         128
#define SH_MAX_ENEMIES        640
#define SH_MAX_BUFFS_PER_UNIT 32
#define SH_MAX_BLOCKING       16
#define SH_MAX_PROJECTILES    512
#define SH_MAX_SPAWNS         512
#define SH_MAX_ROUTE_LEGS     12
#define SH_MAX_ROUTE_PTS      32
#define SH_MAX_SCHED          256
#define SH_MAX_TILE_ENEMIES   32

/* =========================================================================
 * Buffs & Modifiers (exact match to server/sim/buffs.js)
 * ========================================================================= */

typedef enum ShAddMod {
    SH_ADD_ATK_FLAT = 0,
    SH_ADD_ATK_PCT,
    SH_ADD_ATK_FINAL,
    SH_ADD_DEF_FLAT,
    SH_ADD_DEF_PCT,
    SH_ADD_HP_FLAT,
    SH_ADD_HP_PCT,
    SH_ADD_RES_FLAT,
    SH_ADD_ASPD,
    SH_ADD_BAT_PCT,
    SH_ADD_BLOCK_CNT,
    SH_ADD_RANGE_EXTEND,
    SH_ADD_ARTS_ATTACK_ADDITION,
    SH_ADD_DEF_IGNORE_FLAT,
    SH_ADD_DEF_IGNORE_PCT,
    SH_ADD_RES_IGNORE_FLAT,
    SH_ADD_RES_IGNORE_PCT,
    SH_ADD_DODGE_PHYS,
    SH_ADD_DODGE_ARTS,
    SH_ADD_SP_RECOVERY_FLAT,
    SH_ADD_MAX_TARGETS,
    SH_ADD_TAUNT,
    SH_ADD_HP_REGEN,
    SH_ADD_HP_REGEN_RATIO,
    SH_ADD_SP_COST_FLAT,
    SH_ADD_MOVE_FLAT,
    SH_ADD_MASS_FLAT,
    SH_ADD_BLOCK_RADIUS_SCALE,
    SH_ADD_COUNT
} ShAddMod;

typedef enum ShMulMod {
    SH_MUL_ATK = 0,
    SH_MUL_DEF,
    SH_MUL_HP,
    SH_MUL_RES,
    SH_MUL_MOVE,
    SH_MUL_DMG_DEALT,
    SH_MUL_DMG_TAKEN,
    SH_MUL_PHYS_TAKEN,
    SH_MUL_ARTS_TAKEN,
    SH_MUL_TRUE_TAKEN,
    SH_MUL_ELEM_TAKEN,
    SH_MUL_ELEMENTAL_TAKEN,
    SH_MUL_HEALING_DEALT,
    SH_MUL_HEALING_TAKEN,
    SH_MUL_SP_RECOVERY,
    SH_MUL_REDEPLOY,
    SH_MUL_ATK_SCALE,
    SH_MUL_PHYS_DEALT,
    SH_MUL_ARTS_DEALT,
    SH_MUL_COST,
    SH_MUL_COUNT
} ShMulMod;

typedef struct ShBuff {
    uint32_t key_hash;
    uint32_t seq;
    int32_t source_uid;          /* unit index or -1 */
    double duration;             /* INFINITY for permanent */
    double time_left;
    int32_t stacks;
    int32_t max_stacks;
    uint8_t refresh;             /* ShRefreshMode */
    uint8_t status;              /* ShStatusId */
    uint8_t shield_type_mask;    /* 0 = all, bit (1<<ShDmgType) */
    bool persist;
    bool keep_empty_shield;
    bool visible;
    double interval;
    double acc;
    double shield;
    int32_t shield_hits;
    double damage_reduction;     /* 0..1 */
    uint32_t reduction_group;
    double value;                /* valued status strength ("同名效果取最高") */
    double elem_dps;             /* apoptosis / necrosis DoT */
    uint8_t elem_dps_type;       /* ShDmgType */
    double sp_loss_per_sec;
    uint32_t add_mask;           /* bitmask of active ShAddMod entries */
    uint32_t mul_mask;           /* bitmask of active ShMulMod entries */
    double add_vals[SH_ADD_COUNT];
    double mul_vals[SH_MUL_COUNT];
    uint64_t flags;              /* SH_FLAG_* bitmask */
    /* Stealth-restore metadata */
    double stealth_restore;      /* default SH_STEALTH_RESTORE (3.0) */
    uint32_t stealth_target_key; /* for stealthOff:<sourceKey> */
} ShBuff;

/* =========================================================================
 * Unit Base, Aggregated Stats, Profile, Skill & Route
 * ========================================================================= */

typedef struct ShUnitBase {
    double max_hp;
    double atk;
    double def;
    double res;
    double aspd;
    double bat;
    double block_cnt;
    double move_speed;
    double sp_recovery;
    double taunt_level;
    double mass_level;
    double hp_recovery_per_sec;
    double cost;
    double respawn_time;
    double range_radius;
    double ep_damage_resistance;
    double attack_windup;
    double attack_clip;
    uint32_t immunities;         /* SH_IMMUNE_* */
    bool melee_apply;            /* enemy def.applyWay === 'MELEE' */
    uint8_t rank;                /* ShEnemyRank */
} ShUnitBase;

typedef struct ShUnitStats {
    /* Cache-hot stats (first 2 cache lines: read every tick) */
    uint64_t flags;
    double move_speed;
    double atk;
    double interval;
    double max_hp;
    double def;
    double res;
    double atk_scale_mul;
    double taunt;
    double max_targets;
    int32_t block_cnt;
    int32_t range_extend;
    int32_t base_range_extend;
    int32_t _pad_hot;
    /* Cold stats */
    double aspd;
    double bat;
    double block_radius_scale;
    double mass_level;
    double dodge_phys;
    double dodge_arts;
    double def_ignore_flat;
    double def_ignore_pct;
    double res_ignore_flat;
    double res_ignore_pct;
    double dmg_dealt_mul;
    double phys_dealt_mul;
    double arts_dealt_mul;
    double dmg_taken_mul;
    double phys_taken_mul;
    double arts_taken_mul;
    double arts_attack_addition;
    double true_taken_mul;
    double elem_taken_mul;
    double elemental_taken_mul;
    double healing_dealt_mul;
    double healing_taken_mul;
    double sp_recovery;
    double sp_cost_flat;
    double redeploy_mul;
    double cost_mul;
    double hp_regen;
    double shield;
} ShUnitStats;

typedef struct ShAttackProfile {
    uint8_t dmg_type;            /* ShDmgType */
    uint8_t priority;            /* ShPriority */
    bool ranged;
    bool can_hit_fly;
    bool ground_only;
    bool hit_sleep;
    bool block_free;
    bool no_attack;
    bool no_attack_unless_skill;
    bool all_in_range;
    bool range_aoe;
    bool is_heal;
    bool heal_all;
    bool no_stop_move;
    int32_t max_targets;         /* default 1 */
    int32_t multi_hit;           /* default 1 */
    double dmg_mul;              /* default 1.0 */
    double splash_radius;        /* 0 = no splash */
    double splash_mul;           /* default 1.0 */
    double projectile_speed;     /* 0 = instant */
    double def_ignore_flat;
    double def_ignore_pct;
    double res_ignore_flat;
    double res_ignore_pct;
    int32_t elem_id;             /* -1 = none, else ShElemId */
    double elem_ratio;           /* fraction of atk/dmg applied as elem */
} ShAttackProfile;

typedef struct ShSkill {
    bool enabled;
    bool active;
    bool auto_cast;              /* true = AUTO, false = MANUAL (with op_cooldown) */
    uint8_t sp_type;             /* 0 = time, 1 = onAttack, 2 = onHit */
    double sp;
    double sp_cost;
    double init_sp;
    double duration;             /* 0 = instant cast */
    double active_left;
    int32_t ammo_max;            /* mirrored from ShSkillRuntime for wire SP/ammo bar */
    int32_t ammo_left;
    double op_ready_at;
    double atk_pct_bonus;
    double def_pct_bonus;
    double aspd_bonus;
    double dmg_mul_override;
    int32_t dmg_type_override;   /* -1 = keep base */
    int32_t max_targets_override;/* 0 = keep base */
    int32_t range_extend_bonus;
    bool can_hit_fly_override;
    bool has_can_hit_fly_override;
} ShSkill;

typedef enum ShLegType {
    SH_LEG_MOVE = 0,
    SH_LEG_WAIT = 1,
    SH_LEG_DISAPPEAR = 2,
    SH_LEG_APPEAR = 3
} ShLegType;

typedef struct ShRouteLeg {
    uint8_t type;                /* ShLegType */
    int16_t r;
    int16_t c;
    double wait_time;
    double reach_offset_x;
    double reach_offset_y;
} ShRouteLeg;

typedef struct ShRouteSpec {
    bool allow_diagonal;
    int32_t leg_count;
    ShRouteLeg legs[SH_MAX_ROUTE_LEGS];
} ShRouteSpec;

typedef struct ShRoute {
    /* Compact active route (~216 B): integer tile waypoints + exact FP64 final waypoint */
    bool plan_valid;
    bool finished;
    bool allow_diagonal;
    uint8_t cur_leg_type;
    int16_t spawn_idx;           /* index into shared_wave->entries[] or battle->spawns[] */
    int16_t leg_count;
    int16_t leg_idx;             /* also intrusive free-list next index when freed */
    int16_t pt_count;
    int16_t pt_idx;
    int16_t plan_dest;
    uint32_t plan_version;
    uint32_t tail_version;
    double wait_left;
    double end_x;                /* exact FP64 coordinates of final waypoint (includes reach_offset) */
    double end_y;
    uint8_t pts_c[SH_MAX_ROUTE_PTS];
    uint8_t pts_r[SH_MAX_ROUTE_PTS];
    double leg_tail[SH_MAX_ROUTE_LEGS + 1];
} ShRoute;

typedef struct ShAllyRange {
    int8_t rel_range_rc[SH_MAX_RANGE_CELLS * 2];
    uint16_t range_keys[SH_MAX_RANGE_CELLS];
    uint64_t range_key_bits[(SH_TILES + 63) / 64];
    int16_t rel_range_count;
    int16_t range_key_count;
    int16_t cached_range_extend;
    int16_t cached_base_extend;
    int16_t blocking[SH_MAX_BLOCKING];
    int16_t commit_targets[SH_MAX_BLOCKING];
    ShUnitBase base;
    ShAttackProfile profile;
    ShSkill skill;
} ShAllyRange;

typedef struct ShUnit {
    /* ---- Cache line 0 (64 B): ultra-hot movement, HP & cooldown fields ---- */
    double x;
    double y;
    double cur_tx;               /* mirrored from routes[route_idx] current waypoint (avoids touching ShRoute!) */
    double cur_ty;               /* mirrored from routes[route_idx] current waypoint */
    double hp;
    double atk_cd;
    double move_hold_until;      /* max(unbalance_until, atk_stand_until, pause_until) for 1-cmp check */
    double cached_rem_dist;      /* cached enemy_remaining_distance for stationary/blocked enemies */

    /* ---- Cache line 1 (64 B): hot indices, state flags & walk validation ---- */
    uint32_t last_block_gen;     /* skips redundant pre-move check_block when blockers unchanged */
    uint32_t plan_grid_ver;      /* mirrored grid version for fast SIMD walk validation */
    int16_t slot;                /* index in battle->units[] */
    int16_t blocked_by;          /* ally slot or -1 */
    int16_t ally_idx;            /* index into battle->ally_ranges[] or -1 */
    int16_t route_idx;           /* index into battle->routes[] or -1 */
    int16_t tile_r;
    int16_t tile_c;
    int16_t block_used;          /* sum of block_weight of currently blocked enemies (O(1) capacity check) */
    int16_t blocking_count;
    int16_t buff_count;
    int16_t commit_target_count;
    uint8_t side;                /* ShSide */
    uint8_t kind;                /* ShUnitKind */
    uint8_t dir;                 /* ShDir */
    uint8_t motion;              /* ShMotion */
    bool alive;
    bool deployed;
    bool removed;
    bool hidden;
    bool moving;
    bool dirty;
    bool has_stats;
    bool ground;
    bool is_ranged_enemy;        /* precomputed: base.range_radius > 0 && !base.melee_apply */
    bool fast_walk_ready;        /* true when ground enemy has valid MOVE plan with active waypoint */
    bool rem_dist_valid;         /* true when cached_rem_dist is up to date */
    bool has_skill;              /* true when ally_ranges[ally_idx].skill.enabled */
    bool swing_active;
    bool swing_ranged;
    bool had_target;
    bool is_boss;
    int32_t id;                  /* 1-based monotonic unit id (matches JS u.id) */
    int32_t spawn_seq;
    int16_t player_idx;          /* index in battle->players[], or -1 */
    int16_t block_weight;        /* default 1 */
    int16_t lpr;                 /* life point reduction on leak (default 1) */
    int16_t swing_target_count;

    /* ---- Cache line 2+: aggregated stats (flags & move_speed right at offset 128!) ---- */
    ShUnitStats s;
    ShHitArea hit_area;

    double cult_atk;             /* 1.0 default */
    double cult_def;
    double cult_hp;
    double move_speed_floor;

    int16_t buff_ids[SH_MAX_BUFFS_PER_UNIT];
    int16_t swing_targets[SH_MAX_BLOCKING];

    int32_t def_id;              /* integer def registry id */
    uint32_t match_uid;          /* inventory piece uid from ShMatchUnit (0 if enemy/summon) */
    int8_t skill_index;          /* 0-based equipped skill index, or -1 if unknown */
    uint8_t proj_vis;            /* ShAtkVisKind from chess.json projectile, or 0 for auto */
    int32_t deploy_seq;
    int32_t aggro_seq;
    int16_t spawn_idx;           /* index into shared_wave/spawns for enemies, or -1 */
    int16_t owner_slot;          /* summoner slot for tokens, or -1 */
    int16_t home_r;
    int16_t home_c;
    int16_t body_r;
    int16_t body_c;
    bool in_total;
    bool counted;
    bool no_leak;
    bool defer_deploy;
    bool down_at_home;
    bool has_body;

    double last_attack_at;
    double last_hit_at;
    double deployed_at;
    double death_at;
    double respawn_at;
    double pause_until;
    double atk_stand_until;
    double unbalance_until;
    double regen_acc;
    double persist_redeploy_mul;
    int32_t persist_free_redeploys;

    double swing_strike_at;

    double elem[SH_ELEM_COUNT];
    uint8_t burst_pending_mask;

    /* Combat counters */
    double stat_dmg;
    double stat_boss_dmg;
    int32_t stat_kills;
    double stat_heal;
    double stat_taken;
    int32_t stat_attacks;
} ShUnit;

typedef struct ShProjectile {
    uint32_t id;
    double x;
    double y;
    double tx;
    double ty;
    int32_t source_slot;
    int32_t target_slot;         /* -1 for point shot */
    int32_t target_deploy_seq;
    double speed;
    double age;
    double max_age;
    bool hit_dead;
    bool alive;
    /* Payload */
    uint8_t dmg_type;            /* ShDmgType */
    double amount;
    double mul;
    double def_ignore_flat;
    double def_ignore_pct;
    double res_ignore_flat;
    double res_ignore_pct;
    double splash_radius;
    double splash_mul;
    int32_t elem_id;
    double elem_amount;
} ShProjectile;

typedef struct ShSpawnEntry {
    double time;
    int32_t player_idx;
    int32_t def_id;
    double x;
    double y;
    uint8_t motion;              /* ShMotion */
    bool is_boss;
    bool precounted;
    bool spawned;
    int32_t block_weight;
    int32_t lpr;
    ShUnitBase base;
    ShAttackProfile profile;
    ShHitArea hit_area;
    ShRouteSpec route;
} ShSpawnEntry;

/* Immutable, thread-safe shared enemy wave template (0 B per-battle spawn allocation!) */
typedef struct ShWaveTemplate {
    ShSpawnEntry *entries;       /* immutable spawn definitions */
    int32_t *order;              /* stable time-sorted indices into entries[] */
    double *times;               /* sorted spawn times (parallel to order[]) */
    int32_t count;
    int32_t precounted_total;    /* count of entries with precounted == true */
} ShWaveTemplate;

typedef struct ShPlayerState {
    int32_t id;
    int32_t col_offset;
    bool mirror;
    bool coords_field;
    double dp;
    int32_t leaked;
    int32_t leak_lpr;
    int32_t killed;
    double boss_dmg;
} ShPlayerState;

typedef struct ShBattleConfig {
    uint32_t seed;
    uint8_t kind;                /* ShBattleKind */
    ShRect rect;
    double time_limit;           /* default 180.0 */
    double dp_init;              /* default 10.0 */
    double dp_per_sec;           /* default 1.0 */
    double dp_max;               /* default 99.0 */
    double start_op_cooldown;    /* default SH_AUTO_OP_COOLDOWN (3.0) */
    bool auto_finish;            /* default true */
    bool row_bottom_up_deploy;   /* act1 deploy order */
    bool has_shared_boss;
    double shared_boss_hp;
    double shared_boss_max_hp;
} ShBattleConfig;

typedef struct ShBattleResult {
    double time;
    int32_t tick_count;
    uint8_t reason;              /* ShEndReason */
    int32_t killed;
    int32_t total;
    int32_t leaked_count;
    int32_t unspawned_count;
    uint32_t state_hash;
    uint32_t rng_state;
    double total_ally_dmg;
    double total_ally_heal;
    double shared_boss_hp;
} ShBattleResult;

struct ShHookBus;

typedef struct ShBattle {
    /* ---- Cache-hot simulation pointers & per-tick state (first cache lines) ---- */
    double dt;
    double time;
    int32_t tick_count;
    bool started;
    bool finished;
    bool stepping;
    uint8_t reason;              /* ShEndReason */
    uint8_t end_req;             /* deferred ShEndReason */
    bool enemies_dirty;
    bool enemy_index_dirty;
    bool block_zone_dirty;
    bool spawns_sorted;

    const ShGrid *shared_grid;   /* optional lock-free shared prewarmed stage grid (Copy-on-Write on mutation) */
    ShGrid *owned_grid;          /* lazily allocated only on grid mutation or when no shared_grid is attached */
    const ShWaveTemplate *shared_wave; /* optional lock-free shared immutable wave template (CoW on add_spawn) */

    ShUnit *units;
    ShAllyRange *ally_ranges;    /* allocated lazily per ally (keeps ShUnit compact for enemies!) */
    ShRoute *routes;             /* recycled via route_free_head (only simultaneously alive enemies hold one) */
    ShBuff *buff_pool;
    ShProjectile *projectiles;

    uint32_t block_gen;          /* bumped on any blocker deploy/death/capacity-free */
    uint32_t clamp_grid_ver;
    uint64_t ws_gen;             /* bumped on any enemy index invalidation (syncs thread-local workspace) */

    int32_t ally_count;
    int32_t enemy_count;
    int32_t pending_spawns;
    int32_t spawn_cursor;
    int32_t active_buff_units;   /* units currently holding >= 1 buff */
    int32_t active_regen_units;  /* units with hp_regen > 0 */
    int32_t active_skill_allies; /* allies with skill.enabled == true */
    int32_t down_op_count;
    int32_t projectile_count;
    int32_t player_count;

    /* Precomputed field clamp bounds (avoids int->double & adds per enemy per tick) */
    double clamp_x0;
    double clamp_x1;
    double clamp_y0;
    double clamp_y1;

    ShRng rng;
    ShBattleConfig cfg;

    int32_t next_unit_id;
    int32_t deploy_seq;
    int32_t spawn_seq;
    uint32_t buff_seq;
    uint32_t proj_seq;

    int32_t killed;
    int32_t total;
    int32_t leaked_count;
    int32_t unspawned_count;
    double shared_boss_hp;
    double shared_boss_max_hp;

    int32_t unit_cap;
    int32_t unit_count;
    int32_t buff_pool_cap;
    int32_t buff_pool_count;
    int32_t ally_range_cap;
    int32_t route_cap;
    int32_t route_count;
    int32_t projectile_cap;
    int16_t route_free_head;     /* head of intrusive ShRoute free-list (-1 = empty) */

    /* Owned spawn table (NULL when using shared_wave; CoW-materialized if sh_battle_add_spawn is called) */
    ShSpawnEntry *spawns;
    int32_t *spawn_order;
    double *spawn_times;
    int32_t spawn_cap;
    int32_t spawn_count;

    ShPlayerState players[SH_MAX_PLAYERS];

    int16_t ally_slots[SH_MAX_ALLIES];
    int16_t enemy_slots[SH_MAX_ENEMIES];

    /* Per-tile occupant slot for allies/devices (-1 = empty) */
    int16_t occ[SH_TILES];
    /* 5-bit mask of which orthogonal neighbor (0..4) of tile k holds a live ground blocker */
    uint8_t ground_block_mask[SH_TILES];

    /* Optional hook bus & terrain subsystem (NULL/false on zero-overhead fast path) */
    struct ShHookBus *hooks;
    bool terrains_enabled;

    ShBattleResult last_result;
} ShBattle;

/* =========================================================================
 * Core Simulation Functions
 * ========================================================================= */

/* Sync hash (exact port of server/sim/syncHash.js stateHash) */
SH_API uint32_t sh_state_hash(const ShBattle *b);
SH_API bool sh_is_sync_tick(const ShBattle *b);

/* Unit & Buff operations */
static inline const ShUnitBase *sh_unit_base_ro(const ShBattle *b, const ShUnit *u) {
    if (!b || !u) return NULL;
    if (u->ally_idx >= 0 && b->ally_ranges) return &b->ally_ranges[u->ally_idx].base;
    if (u->spawn_idx >= 0) {
        if (b->shared_wave && u->spawn_idx < b->shared_wave->count)
            return &b->shared_wave->entries[u->spawn_idx].base;
        if (b->spawns && u->spawn_idx < b->spawn_count)
            return &b->spawns[u->spawn_idx].base;
    }
    return NULL;
}

static inline const ShAttackProfile *sh_unit_profile_ro(const ShBattle *b, const ShUnit *u) {
    if (!b || !u) return NULL;
    if (u->ally_idx >= 0 && b->ally_ranges) return &b->ally_ranges[u->ally_idx].profile;
    if (u->spawn_idx >= 0) {
        if (b->shared_wave && u->spawn_idx < b->shared_wave->count)
            return &b->shared_wave->entries[u->spawn_idx].profile;
        if (b->spawns && u->spawn_idx < b->spawn_count)
            return &b->spawns[u->spawn_idx].profile;
    }
    return NULL;
}

SH_API void sh_unit_init_defaults(ShUnit *u);
SH_API const ShUnitStats *sh_unit_stats(const ShBattle *b, ShUnit *u);
static inline const ShUnitStats *sh_unit_stats_fast(const ShBattle *b, ShUnit *u) {
    return (!u->dirty && u->has_stats) ? &u->s : sh_unit_stats(b, u);
}
SH_API bool sh_unit_is_flying(const ShBattle *b, ShUnit *u);
static inline bool sh_unit_is_flying_fast(const ShBattle *b, ShUnit *u) {
    if (u->side != SH_SIDE_ENEMY) return u->motion == SH_MOTION_FLY;
    const ShUnitStats *s = sh_unit_stats_fast(b, u);
    if (s->flags & SH_FLAG_LEVITATE) return true;
    if (s->flags & SH_FLAG_GROUNDBIND) return false;
    return u->motion == SH_MOTION_FLY || (s->flags & SH_FLAG_FLOAT) != 0u;
}
SH_API void sh_unit_mark_dirty(ShUnit *u);
SH_API int32_t sh_unit_find_buff(const ShBattle *b, const ShUnit *u, uint32_t key_hash);
SH_API bool sh_unit_add_buff(ShBattle *b, ShUnit *u, const ShBuff *buff);
SH_API bool sh_unit_remove_buff_idx(ShBattle *b, ShUnit *u, int32_t idx);
SH_API bool sh_unit_apply_status(ShBattle *b, ShUnit *u, ShStatusId status, double duration, double value, int32_t source_slot);
SH_API void sh_unit_refresh_range(ShBattle *b, ShUnit *u);
SH_API void sh_battle_free_pools(ShBattle *b);

/* Body geometry (exact port of server/sim/body.js) */
SH_API int32_t sh_body_keys(const ShUnit *u, int32_t *out_keys, int32_t max_keys);
SH_API int32_t sh_collider_keys(const ShUnit *u, int32_t *out_keys, int32_t max_keys);
SH_API bool sh_body_on_tile(const ShUnit *u, int32_t r, int32_t c);
SH_API double sh_body_dist(const ShUnit *u, double x, double y);

/* Pure attack / damage calculation (exact port of server/sim/attack/calculation.js) */
SH_API double sh_mitigate(double amount, ShDmgType type, double def, double res,
                          double def_ign_flat, double def_ign_pct,
                          double res_ign_flat, double res_ign_pct,
                          double elem_res);
SH_API double sh_deal_damage(ShBattle *b, int32_t src_slot, int32_t dst_slot,
                             double amount, ShDmgType type, double mul,
                             double def_ign_flat, double def_ign_pct,
                             double res_ign_flat, double res_ign_pct,
                             bool ignore_select);
SH_API double sh_heal_unit(ShBattle *b, int32_t src_slot, int32_t dst_slot, double amount, bool ignore_no_heal);
SH_API void sh_apply_element(ShBattle *b, int32_t src_slot, int32_t dst_slot, ShElemId elem, double amount);

/* Battle lifecycle */
SH_API void sh_battle_config_default(ShBattleConfig *cfg);
SH_API ShBattle *sh_battle_create(const ShBattleConfig *cfg);
SH_API void sh_battle_destroy(ShBattle *b);
SH_API void sh_battle_init(ShBattle *b, const ShBattleConfig *cfg);
SH_API bool sh_battle_reserve(ShBattle *b, int32_t units, int32_t allies, int32_t routes, int32_t spawns);
SH_API void sh_battle_attach_shared_grid(ShBattle *b, const ShGrid *shared_tpl);
SH_API ShGrid *sh_battle_grid_mut(ShBattle *b);
SH_API const ShGrid *sh_battle_grid_ro(const ShBattle *b);

/* Shared immutable enemy wave templates (zero per-battle spawn allocation, lock-free across threads) */
SH_API ShWaveTemplate *sh_wave_template_create(const ShSpawnEntry *entries, int32_t count);
SH_API void sh_wave_template_destroy(ShWaveTemplate *wt);
SH_API void sh_battle_attach_shared_wave(ShBattle *b, const ShWaveTemplate *wt);
SH_API void sh_battle_attach_hooks(ShBattle *b, struct ShHookBus *hooks);
SH_API void sh_battle_enable_terrains(ShBattle *b, bool enabled);

/* Zero-malloc battle reset for RL/Bot rehearsal:
 * Resets clock, RNG (new_seed), spawns (spawn_cursor=0), enemies, projectiles, buffs, routes,
 * tile occupancy, player DP/counters, and ally HP/CD/SP/stats back to post-config pre-start state
 * while preserving shared_grid/owned_grid, shared_wave/spawns, players, initial allies, and all
 * previously allocated pool buffers without calling malloc/free. */
SH_API void sh_battle_reset(ShBattle *b, uint32_t new_seed);

SH_API int32_t sh_battle_add_player(ShBattle *b, int32_t player_id, int32_t col_offset, bool mirror, bool coords_field);
SH_API int32_t sh_battle_add_ally(ShBattle *b, int32_t player_idx, ShUnitKind kind,
                                  int32_t board_r, int32_t board_c, ShDir dir, bool ground,
                                  const ShUnitBase *base, const ShAttackProfile *profile,
                                  const ShSkill *skill, const int32_t *rel_range_rc, int32_t rel_range_count);
SH_API int32_t sh_battle_add_spawn(ShBattle *b, const ShSpawnEntry *entry);
SH_API void sh_battle_start(ShBattle *b);
SH_API void sh_battle_step(ShBattle *b);
SH_API int32_t sh_battle_advance(ShBattle *b, int32_t max_ticks);
SH_API ShBattleResult sh_battle_run_to_end(ShBattle *b, double max_seconds);
SH_API ShBattleResult sh_battle_result(const ShBattle *b);

/* Helper hash for string buff keys (FNV-1a 32-bit) */
SH_API uint32_t sh_key_hash(const char *str);

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_SIM_H */
