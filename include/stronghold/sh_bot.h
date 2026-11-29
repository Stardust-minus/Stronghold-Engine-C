#ifndef STRONGHOLD_SH_BOT_H
#define STRONGHOLD_SH_BOT_H

#include "sh_sim.h"
#include "sh_pool.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Constants & Bitmask Capacity
 * ========================================================================= */

#define SH_BOT_COVER_WORDS    7    /* ceil(SH_TILES / 64) == ceil(399 / 64) == 7 */
#define SH_BOT_MAX_ROUTES     16
#define SH_BOT_MAX_UNITS      64
#define SH_BOT_MAX_UNIT_CANDS 512
#define SH_REHEARSAL_MAX_CANDS 16

/* =========================================================================
 * O(1) 399-Tile Coverage Bitmask Primitives
 * ========================================================================= */

static inline void sh_cover_clear(uint64_t cover[SH_BOT_COVER_WORDS]) {
    for (int32_t i = 0; i < SH_BOT_COVER_WORDS; i++) cover[i] = UINT64_C(0);
}

static inline void sh_cover_set(uint64_t cover[SH_BOT_COVER_WORDS], int32_t key) {
    if ((uint32_t)key < (uint32_t)SH_TILES) {
        cover[key >> 6] |= (UINT64_C(1) << (key & 63));
    }
}

static inline void sh_cover_unset(uint64_t cover[SH_BOT_COVER_WORDS], int32_t key) {
    if ((uint32_t)key < (uint32_t)SH_TILES) {
        cover[key >> 6] &= ~(UINT64_C(1) << (key & 63));
    }
}

static inline bool sh_cover_has(const uint64_t cover[SH_BOT_COVER_WORDS], int32_t key) {
    if ((uint32_t)key >= (uint32_t)SH_TILES) return false;
    return ((cover[key >> 6] >> (key & 63)) & UINT64_C(1)) != UINT64_C(0);
}

static inline int32_t sh_cover_and_popcount(const uint64_t a[SH_BOT_COVER_WORDS],
                                            const uint64_t b[SH_BOT_COVER_WORDS]) {
    return (int32_t)(
        __builtin_popcountll(a[0] & b[0]) +
        __builtin_popcountll(a[1] & b[1]) +
        __builtin_popcountll(a[2] & b[2]) +
        __builtin_popcountll(a[3] & b[3]) +
        __builtin_popcountll(a[4] & b[4]) +
        __builtin_popcountll(a[5] & b[5]) +
        __builtin_popcountll(a[6] & b[6])
    );
}

static inline int32_t sh_tile_key(int32_t r, int32_t c) {
    return r * SH_COLS + c;
}

static inline int32_t sh_tile_row(int32_t key) {
    return key / SH_COLS;
}

static inline int32_t sh_tile_col(int32_t key) {
    return key % SH_COLS;
}

/* =========================================================================
 * Part A: Pure-C Bitmask Formation Contact Repair (botFormationCandidates)
 * ========================================================================= */

typedef struct ShBotRoute {
    bool fly;
    double n;                           /* enemy count / route weight (<= 0 treated as 1.0) */
    int32_t tile_count;
    int16_t tiles[SH_TILES];            /* ordered route tile keys (start -> goal) */
    uint64_t tile_mask[SH_BOT_COVER_WORDS]; /* precomputed bitmask of tiles[] */
} ShBotRoute;

typedef struct ShBotModel {
    int32_t route_count;
    ShBotRoute routes[SH_BOT_MAX_ROUTES];
} ShBotModel;

typedef struct ShBotUnit {
    int32_t uid;
    int16_t key;                        /* tile key (r * SH_COLS + c) */
    uint8_t dir;                        /* ShDir */
    uint8_t kind;                       /* ShUnitKind */
    bool is_heal;
    bool attacks;
    bool blocks;
    bool air;
    bool ground;
    double dps;
    uint64_t cover[SH_BOT_COVER_WORDS];
} ShBotUnit;

typedef struct ShBotRelations {
    int8_t contacts[SH_BOT_MAX_UNITS][SH_BOT_MAX_ROUTES]; /* -1=null, 0=false, 1=true */
    uint8_t active[SH_BOT_MAX_UNITS];
    uint8_t healed[SH_BOT_MAX_UNITS];
    uint8_t held[SH_BOT_MAX_ROUTES];
    double air[SH_BOT_MAX_ROUTES];
    int32_t missing;
    int32_t inactive_attackers;
    double exposure;
    double rank[3];                     /* { -missing, -inactive_attackers, exposure } */
} ShBotRelations;

typedef struct ShBotUnitCand {
    int16_t key;
    uint8_t dir;
    uint64_t cover[SH_BOT_COVER_WORDS];
} ShBotUnitCand;

/* Candidate generator callback for sh_bot_refine_formation.
 * Populates up to `max_cands` legal (key, dir, cover) options for unit `unit_idx`
 * and returns the number written. */
typedef int32_t (*ShBotCandFn)(void *ctx, int32_t unit_idx, const ShBotUnit *unit,
                               ShBotUnitCand *out_cands, int32_t max_cands);

typedef struct ShBotPlanEntry {
    int32_t uid;
    int16_t key;
    uint8_t dir;
} ShBotPlanEntry;

typedef struct ShBotPlan {
    int32_t count;
    ShBotPlanEntry entries[SH_BOT_MAX_UNITS];
} ShBotPlan;

/* Helper: initialize an ShBotRoute and precompute its tile_mask[]. */
SH_API void sh_bot_route_init(ShBotRoute *route, bool fly, double n,
                              const int16_t *tiles, int32_t tile_count);

/* Helper: build a 399-tile cover bitmask from relative range cells using sh_absolute_range_keys. */
SH_API int32_t sh_bot_build_cover(const int32_t *rel_rc, int32_t rel_count,
                                  int32_t r, int32_t c, ShDir dir, int32_t extend,
                                  uint64_t out_cover[SH_BOT_COVER_WORDS]);

/* Exact port of formationRelations(model, units). */
SH_API void sh_bot_formation_relations(const ShBotModel *model,
                                       const ShBotUnit *units, int32_t unit_count,
                                       ShBotRelations *out_rel);

/* Exact 5-invariant check: contacts, active, held, air[ri] >= before.air[ri], healed. */
SH_API bool sh_bot_preserves_formation(const ShBotRelations *before,
                                       const ShBotRelations *after,
                                       int32_t unit_count, int32_t route_count);

/* Exact lexicographic comparison on rank[0..2] with 1e-9 tolerance. */
SH_API bool sh_bot_better_formation(const ShBotRelations *a, const ShBotRelations *b);

/* Exact Gauss-Seidel contact-repair refinement (0 <= passes <= 2, early exit on stall).
 * Returns total number of accepted unit moves (0 if unchanged). */
SH_API int32_t sh_bot_refine_formation(const ShBotModel *model,
                                       const ShBotUnit *original, int32_t unit_count,
                                       ShBotCandFn cand_fn, void *cand_ctx,
                                       int32_t passes, ShBotUnit *out_units);

/* Deterministic 64-bit plan signature (sorts entries by uid ASC). */
SH_API uint64_t sh_bot_plan_signature(const ShBotPlanEntry *entries, int32_t count);

/* Deduplicates candidate plans preserving first occurrence.
 * Writes kept indices into `out_indices` (optional) and/or kept plans into `out_plans` (optional).
 * Returns number of distinct plans written (<= max_out). */
SH_API int32_t sh_bot_distinct_plans(const ShBotPlan *plans, int32_t plan_count,
                                     int32_t *out_indices, ShBotPlan *out_plans,
                                     int32_t max_out);

/* =========================================================================
 * Part B: Zero-IPC High-Speed Rehearsal Runner & Scorer (rehearsal + trial)
 * ========================================================================= */

typedef enum ShRehearsalStopReason {
    SH_STOP_DONE = 0,
    SH_STOP_ZERO = 1,
    SH_STOP_BUDGET = 2
} ShRehearsalStopReason;

typedef struct ShRehearsalMetrics {
    int32_t index;
    int32_t leaks;
    double boss;
    double gain;
    int32_t killed;
    double score;
    bool valid;
    bool cleared;
} ShRehearsalMetrics;

typedef struct ShBotPlacement {
    int32_t ally_idx;                   /* index into battle->ally_slots[] (0..ally_count-1) */
    int16_t board_r;
    int16_t board_c;
    uint8_t dir;                        /* ShDir */
} ShBotPlacement;

typedef struct ShRehearsalUnitSpec {
    int32_t player_idx;
    ShUnitKind kind;
    int32_t board_r;
    int32_t board_c;
    ShDir dir;
    bool ground;
    ShUnitBase base;
    ShAttackProfile profile;
    ShSkill skill;
    bool has_skill;
    const int32_t *rel_range_rc;        /* borrowed pointer to [dr0, dc0, ...] */
    int32_t rel_range_count;
} ShRehearsalUnitSpec;

/* Candidate formation description (supports placement overrides, ShBotPlan, or full unit specs).
 * Precedence:
 *   1. If unit_specs != NULL && unit_spec_count > 0: rebuilds battle allies in-place (zero-malloc if reserved).
 *   2. Else if placements != NULL && placement_count > 0: updates ally home_r/home_c/dir in-place.
 *   3. Else if plan != NULL && plan->count > 0: maps entry.uid -> ally_idx, key -> (r, c), dir -> dir.
 *   4. Else: runs battle's existing ally placements as-is. */
typedef struct ShRehearsalCandidate {
    const ShBotPlacement *placements;
    int32_t placement_count;
    const ShBotPlan *plan;
    const ShRehearsalUnitSpec *unit_specs;
    int32_t unit_spec_count;
    double base_gain;
} ShRehearsalCandidate;

typedef double (*ShRehearsalGainFn)(const ShBattle *b, int32_t cand_idx, void *ctx);

typedef struct ShRehearsalConfig {
    uint32_t seed;
    int32_t player_idx;                 /* target player index (default 0; <0 uses battle totals) */
    int32_t max_ticks;                  /* cap per candidate (<=0 derives from battle cfg.time_limit) */
    bool boss_field;                    /* auto-enabled if battle cfg.kind is BOSS or HIDDEN */
    bool enable_prune;                  /* 64-tick early pruning on non-boss fields (default true) */
    bool adaptive;                      /* enables adaptive limits (stage=3, tick_budget=6*cap) */
    int32_t stage;                      /* minimum candidates before tick_budget stops (default 3) */
    int32_t tick_budget;                /* 0 with adaptive=true => 6*cap; <0 => unlimited; >0 => explicit */
    bool zero_complete;                 /* stop with SH_STOP_ZERO on 0-leak clear (non-boss only) */
    ShRehearsalGainFn gain_fn;          /* optional per-candidate post-battle gain callback */
    void *gain_ctx;
} ShRehearsalConfig;

typedef struct ShRehearsalResult {
    int32_t winner_index;               /* -1 if no valid candidate */
    ShRehearsalMetrics best;
    ShRehearsalMetrics metrics[SH_REHEARSAL_MAX_CANDS];
    int32_t ticks[SH_REHEARSAL_MAX_CANDS];
    bool pruned[SH_REHEARSAL_MAX_CANDS];
    int32_t cand_count;
    int32_t evaluated;
    int32_t pruned_count;
    int32_t total_ticks;
    ShRehearsalStopReason stop_reason;
} ShRehearsalResult;

typedef struct ShBotRehearsalJob {
    const ShBattleConfig *battle_cfg;   /* optional: overrides worker battle cfg if non-NULL */
    const ShGrid *shared_grid;          /* optional: attaches shared prewarmed grid */
    const ShWaveTemplate *shared_wave;  /* optional: attaches shared immutable wave */
    const ShRehearsalUnitSpec *base_units; /* optional: populates worker battle base allies */
    int32_t base_unit_count;
    ShRehearsalConfig cfg;
    const ShRehearsalCandidate *cands;
    int32_t cand_count;
} ShBotRehearsalJob;

/* Initialize ShRehearsalConfig with standard adaptive defaults. */
SH_API void sh_rehearsal_config_default(ShRehearsalConfig *cfg);

/* Exact rehearsal score: -leaks * 1000.0 + killed - index * 0.01. */
SH_API double sh_rehearsal_score(int32_t leaks, int32_t killed, int32_t index);

/* Exact port of beatsCandidate(cand, best, bossField). */
SH_API bool sh_rehearsal_beats(const ShRehearsalMetrics *cand,
                               const ShRehearsalMetrics *best,
                               bool boss_field);

/* Serial zero-malloc rehearsal over up to SH_REHEARSAL_MAX_CANDS candidates on a reusable ShBattle. */
SH_API void sh_rehearsal_run_serial(ShBattle *b, const ShRehearsalConfig *cfg,
                                    const ShRehearsalCandidate *cands, int32_t cand_count,
                                    ShRehearsalResult *out);

/* Parallel single-bot candidate rehearsal across ShBattlePool with thread-private worker_battles.
 * Guarantees the exact same winner as sh_rehearsal_run_serial. */
SH_API void sh_rehearsal_run_batch_pool(ShBattlePool *pool,
                                        ShBattle *const *worker_battles, int32_t worker_battle_count,
                                        const ShRehearsalConfig *cfg,
                                        const ShRehearsalCandidate *cands, int32_t cand_count,
                                        ShRehearsalResult *out);

/* Massive multi-bot parallel rehearsal (e.g. 1,000 bots x 8-16 candidates) across ShBattlePool.
 * If worker_battles is non-NULL with >= sh_pool_threads(pool) pre-reserved battles, executes with
 * zero heap allocations. If worker_battles is NULL, allocates one reusable battle per worker thread. */
SH_API void sh_rehearsal_run_bots_pool(ShBattlePool *pool,
                                       const ShBotRehearsalJob *jobs, int32_t job_count,
                                       ShBattle *const *worker_battles, int32_t worker_battle_count,
                                       ShRehearsalResult *out_results);

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_BOT_H */
