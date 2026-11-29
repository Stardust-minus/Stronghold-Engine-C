#ifndef STRONGHOLD_SH_MECHANICS_H
#define STRONGHOLD_SH_MECHANICS_H

#include "sh_sim.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Additional Displacement Immunities, Flags & Geometry Constants
 * (exact match to Stronghold-Protocol constants.js / displacement.js /
 *  fear.js / ai.js / content/devices.js)
 * ========================================================================= */

/* Extended immunity bits on ShUnitBase.immunities (bits 0..7 in sh_types.h) */
#define SH_IMMUNE_DISPLACE      (UINT32_C(1) << 8)
#define SH_IMMUNE_PUSH          (UINT32_C(1) << 9)
#define SH_IMMUNE_PULL          (UINT32_C(1) << 10)
#define SH_IMMUNE_STATIC_BODY   (UINT32_C(1) << 11)

/* Extended unit flag bits on ShBuff.flags / ShUnitStats.flags (bits 0..35 in sh_types.h) */
#define SH_FLAG_UNSTOPPABLE     (UINT64_C(1) << 36)
#define SH_FLAG_STATIC_BODY     (UINT64_C(1) << 37)

/* Exact IEEE-754 Math.SQRT1_2 (0x1.6a09e667f3bccp-1) */
#define SH_SQRT1_2              0.707106781186547524400844362104849039

/* Fear controller constants (fear.js) */
#define SH_FEAR_RADIUS          10.0
#define SH_FEAR_HALF_COS        SH_SQRT1_2
#define SH_FEAR_REACH           5
#define SH_FEAR_JITTER          0.5
#define SH_FEAR_MAX_REACHABLE   128

/* Portal teleport wait duration (ai.js PORTAL_WAIT) */
#define SH_PORTAL_WAIT          3.0

/* =========================================================================
 * 1. Displacement: Push / Pull / Raw Shift (src/core/displacement.c)
 * ========================================================================= */

typedef enum ShDisplaceMode {
    SH_DISPLACE_PUSH = 0,
    SH_DISPLACE_PULL = 1,
    SH_DISPLACE_RAW  = 2
} ShDisplaceMode;

typedef struct ShDisplaceOpts {
    ShDisplaceMode mode;
    int32_t strength;        /* Force strength: -1 (tiny) .. 5 (massive) */
    bool has_from;           /* Explicit push origin (else src unit position) */
    double from_x;
    double from_y;
    bool has_dir;            /* Directional push vector (else radial) */
    double dir_x;
    double dir_y;
    bool has_to;             /* Pull destination point (else src unit position) */
    double to_x;
    double to_y;
    bool has_center;         /* Pull stop-circle center (else to point) */
    double center_x;
    double center_y;
    bool use_src_as_center;  /* Check blocked_by == src_slot guard on pull */
    bool has_stop_radius;    /* Explicit stop radius (else SH_PULL_STOP_RADIUS) */
    double stop_radius;
    bool fixed;              /* Waives both <0.25-tile and >45-deg directional penalties */
    bool fixed_angle;        /* Waives >45-deg penalty only (<0.25-tile still applies) */
    bool inward;             /* Radial push toward origin, stopped at SH_PULL_STOP_RADIUS */
    bool effect;             /* Use PUSH_TILES_EFFECT table instead of PUSH_TILES */
    bool static_body;        /* Treat target as static rigid body (0 movement, 0.1s floor) */
    bool keep_facing;        /* Display metadata: preserve pre-hit facing */
    double raw_distance;     /* Distance in tiles for SH_DISPLACE_RAW */
    double raw_dur;          /* Unbalance duration for SH_DISPLACE_RAW */
} ShDisplaceOpts;

/* Exact force level = strength - mass (rounded via JS Math.round) */
SH_API int32_t sh_force_level(int32_t strength, double mass);

/* Official push distance tables (PUSH_TILES / PUSH_TILES_EFFECT) */
SH_API double sh_push_tiles(int32_t level, bool effect);

/* Official unbalance durations (PUSH_UNBALANCE / PULL_UNBALANCE) */
SH_API double sh_push_unbalance(int32_t level);
SH_API double sh_pull_unbalance(int32_t level);

/* Passability check for displacement stepping (FLY: inRect, GROUND: groundPassable) */
SH_API bool sh_grid_can_pass(const ShGrid *g, int32_t r, int32_t c, ShMotion motion);

/* Query open-ground push distance for a target unit (0 if immune/non-displaceable) */
SH_API double sh_push_distance(const ShBattle *b, int32_t dst_slot, int32_t strength, bool effect);

/* Core displacement entry point: returns tiles actually moved */
SH_API double sh_displace_unit(ShBattle *b, int32_t src_slot, int32_t dst_slot, const ShDisplaceOpts *opts);

/* Convenience helpers matching Battle.push / Battle.pull / Battle.pullToFront */
SH_API double sh_push_unit(ShBattle *b, int32_t src_slot, int32_t dst_slot,
                           int32_t strength, bool directional, bool effect);
SH_API double sh_pull_unit(ShBattle *b, int32_t src_slot, int32_t dst_slot,
                           int32_t strength, double to_x, double to_y);
SH_API double sh_pull_to_front(ShBattle *b, int32_t src_slot, int32_t dst_slot, int32_t strength);

/* =========================================================================
 * 2. Fear & Attract Movement (src/core/fear.c)
 * ========================================================================= */

typedef struct ShFearState {
    bool active;
    bool has_target;
    bool self_fear;
    bool has_attract;
    bool attract_plan_valid;
    double src_x;
    double src_y;
    double hit_x;
    double hit_y;
    double target_x;
    double target_y;
    double fear_px;
    double fear_py;
    double attract_px;
    double attract_py;
    uint32_t seq;
    uint32_t built_seq;
    uint32_t fear_grid_ver;
    uint32_t attract_grid_ver;
    int16_t target_k;
    int16_t attract_r;
    int16_t attract_c;
    int16_t plan_len;
    int16_t plan_idx;
    int16_t reach_count;
    int16_t plan_r[32];
    int16_t plan_c[32];
    int16_t reach_tiles[SH_FEAR_MAX_REACHABLE];
} ShFearState;

SH_API void sh_fear_state_init(ShFearState *fs);

/* Stamp fear application (hit position, source position, self-fear flag) */
SH_API void sh_fear_stamp(ShBattle *b, ShUnit *e, ShFearState *fs,
                          double src_x, double src_y, bool self_fear);
SH_API void sh_fear_stamp_unit(ShBattle *b, ShUnit *e, ShFearState *fs, const ShUnit *src);
SH_API void sh_fear_end(ShBattle *b, ShUnit *e, ShFearState *fs);

/* 10-tile 90-degree away-fan reachable tiles in deterministic row-major order */
SH_API int32_t sh_fear_reachable_tiles(ShBattle *b, const ShUnit *e, const ShFearState *fs,
                                       int16_t *out_keys, int32_t max_keys);

/* 4-neighbor BFS path steps over open tiles up to limit (-1 if beyond limit or unreachable) */
SH_API int32_t sh_fear_steps_between(const ShGrid *g, ShMotion motion,
                                     int32_t from_k, int32_t to_k, int32_t limit);

/* Advance one tick of fear movement */
SH_API void sh_fear_step(ShBattle *b, ShUnit *e, ShFearState *fs, double dt);

/* Attract movement (ai.js moveAttracted) */
SH_API void sh_attract_set(ShFearState *fs, int32_t r, int32_t c);
SH_API void sh_attract_end(ShBattle *b, ShUnit *e, ShFearState *fs);
SH_API void sh_attract_step(ShBattle *b, ShUnit *e, ShFearState *fs, double dt);

/* =========================================================================
 * 3. Portal Teleport, 6 Stage Terrains & Destructible Crates (src/core/terrains.c)
 * ========================================================================= */

typedef struct ShTerrainConfig {
    /* Mire (SH_TERRAIN_MIRE) */
    double mire_interval;
    double mire_aspd_per_stack;
    double mire_move_mul_per_stack;
    int32_t mire_max_stacks;
    double mire_heavy_weight;

    /* Deep sea (SH_TERRAIN_DEEPSEA) */
    double deepsea_damage;
    double deepsea_aspd;
    double deepsea_move_mul;

    /* Active originium (SH_TERRAIN_INFECTION) */
    double infection_damage;
    double infection_atk;
    double infection_aspd;
    double infection_duration;

    /* Speedup pad (SH_TERRAIN_SPEEDUP) */
    double speedup_aspd;
    double speedup_move_mul;

    /* Duel grassland (SH_TERRAIN_DUEL_GRASS) */
    double duel_grass_restore_sec;
} ShTerrainConfig;

typedef struct ShUnitTerrainState {
    int32_t unit_id;
    int32_t deploy_seq;
    uint8_t terrain;
    bool was_blocked;
    double terrain_since;
    int32_t mire_stacks;
    int32_t mire_triggers;
    double deepsea_acc;
    double infection_acc;
    double stealth_restore_left;
    double crate_block_acc;
} ShUnitTerrainState;

typedef struct ShTerrainState {
    ShTerrainConfig cfg;
    double last_time;
    ShUnitTerrainState units[SH_MAX_UNITS];
} ShTerrainState;

/* Portal teleport pickup on SH_SPECIAL_TELIN: appends DISAPPEAR -> WAIT(3.0) -> APPEAR(farthest telout) -> MOVE(nearest end) */
SH_API bool sh_portal_pickup(ShBattle *b, ShUnit *e);

/* Advances hidden portal WAIT/APPEAR legs and checks telin arrival on active enemies */
SH_API void sh_portal_tick(ShBattle *b, double dt);

/* Stage tile terrains (all 6 official terrains from content/devices.js) */
SH_API void sh_terrain_config_default(ShTerrainConfig *cfg);
SH_API void sh_terrain_state_init(ShTerrainState *ts, const ShTerrainConfig *cfg);
SH_API void sh_terrains_tick_ex(ShBattle *b, ShTerrainState *ts, double dt);
SH_API void sh_terrains_tick(ShBattle *b, double dt);

/* Destructible crate obstacle helpers */
SH_API int32_t sh_crate_spawn(ShBattle *b, int32_t player_idx, int32_t r, int32_t c, double hp);
SH_API bool sh_crate_damage_blocked(ShBattle *b, int32_t crate_slot, int32_t enemy_slot, double damage);

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_MECHANICS_H */
