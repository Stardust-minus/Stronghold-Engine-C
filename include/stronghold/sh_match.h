#ifndef STRONGHOLD_SH_MATCH_H
#define STRONGHOLD_SH_MATCH_H

#include "stronghold/sh_types.h"
#include "stronghold/sh_rng.h"
#include "stronghold/sh_detmath.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Constants & Limits
 * ========================================================================= */

#define SH_MAX_SEATS              4
#define SH_MAX_PLAYER_CAPACITY    20
#define SH_MAX_POOL_SCALE         5.0   /* pool_scale(SH_MAX_PLAYER_CAPACITY) */

#define SH_MAX_CHESS_DEFS         256
#define SH_MAX_ITEM_DEFS          256
#define SH_MAX_BOND_DEFS          64
#define SH_MAX_TIERS              6

#define SH_MATCH_SHOP_SLOTS       8
#define SH_MATCH_HAND_SLOTS       16
#define SH_MATCH_BENCH_SLOTS      16
#define SH_MATCH_BOARD_SLOTS      32
#define SH_MATCH_MAX_BONDS        32
#define SH_MATCH_MAX_EQUIP        3

/* Deployable own-board region (rows 9..12, cols 2..10) */
#define SH_BOARD_R0               9
#define SH_BOARD_R1               12
#define SH_BOARD_C0               2
#define SH_BOARD_C1               10

/* Item pool sentinel for uncapped / effect-only equipment */
#define SH_ITEM_UNCAPPED          (-1)

/* Binary checkpoint header magic ("SHMC") and format version */
#define SH_MATCH_CHECKPOINT_MAGIC   UINT32_C(0x53484D43)
#define SH_MATCH_CHECKPOINT_VERSION UINT32_C(1)

/* =========================================================================
 * Status / Error Codes
 * ========================================================================= */

typedef enum ShMatchErr {
    SH_MATCH_OK = 0,
    SH_MATCH_ERR_INVALID_ARG = -1,
    SH_MATCH_ERR_INVALID_SEAT = -2,
    SH_MATCH_ERR_ELIMINATED = -3,
    SH_MATCH_ERR_BAD_SLOT = -4,
    SH_MATCH_ERR_SOLD_OUT = -5,
    SH_MATCH_ERR_NO_GOLD = -6,
    SH_MATCH_ERR_HAND_FULL = -7,
    SH_MATCH_ERR_MAX_LEVEL = -8,
    SH_MATCH_ERR_BAD_TARGET = -9,
    SH_MATCH_ERR_ILLEGAL_TILE = -10,
    SH_MATCH_ERR_DEPLOY_CAP = -11,
    SH_MATCH_ERR_BUF_TOO_SMALL = -12,
    SH_MATCH_ERR_CORRUPT = -13
} ShMatchErr;

typedef enum ShSlotKind {
    SH_SLOT_EMPTY = 0,
    SH_SLOT_CHESS = 1,
    SH_SLOT_ITEM  = 2
} ShSlotKind;

typedef enum ShPieceKind {
    SH_PIECE_EMPTY = 0,
    SH_PIECE_CHESS = 1,
    SH_PIECE_ITEM  = 2
} ShPieceKind;

typedef enum ShBondCountMode {
    SH_BOND_MODE_BOARD           = 0, /* distinct base chess on board */
    SH_BOND_MODE_BOARD_AND_DECK  = 1, /* distinct base chess on board + hand */
    SH_BOND_MODE_BOARD_ALL_ELITE = 2  /* every elite (star >= 2) on board, duplicates included */
} ShBondCountMode;

/* =========================================================================
 * Section 1: Per-Match Disabled Bond Draw & Chess Banning
 * ========================================================================= */

typedef struct ShBondMeta {
    int32_t id;          /* unique integer bond id */
    uint8_t is_core;     /* 1 = core bond, 0 = add-on bond */
    uint8_t weight;      /* >0 eligible for ban draw */
    uint8_t static_off;  /* 1 = mode-level statically inactive bond */
    uint8_t _pad;
} ShBondMeta;

typedef struct ShChessBonds {
    int32_t chess_id;
    int32_t bond_count;
    int32_t bonds[4];
} ShChessBonds;

typedef struct ShDisabledBondsResult {
    int32_t drawn[SH_MAX_BOND_DEFS];
    int32_t drawn_count;
    int32_t static_off[SH_MAX_BOND_DEFS];
    int32_t static_off_count;
    int32_t banned[SH_MAX_CHESS_DEFS];
    int32_t banned_count;

    /* Regulation solo split-choice mode */
    bool    has_choice;
    int32_t choice_group_len;
    int32_t choice_groups[2][SH_MAX_BOND_DEFS];
    int32_t choice_picked; /* -1 = unpicked, 0 or 1 = picked group */
} ShDisabledBondsResult;

/* Bit-exact port of drawDisabledBonds(gd, rng) from server/match/pool.js.
 * Always calls sh_rng_shuffle_i32 on eligible core then addon arrays in exact order. */
SH_API void sh_draw_disabled_bonds(const ShBondMeta *bonds, int32_t num_bonds,
                                   const ShChessBonds *chess_list, int32_t num_chess,
                                   int32_t n_core, int32_t n_addon,
                                   bool regulation_bond_draw, bool is_solo,
                                   ShRng *rng, ShDisabledBondsResult *out);

/* Bit-exact port of bannedChessForBonds(gd, drawn, staticOff). Consumes 0 RNG. */
SH_API int32_t sh_banned_chess_for_bonds(const ShBondMeta *bonds, int32_t num_bonds,
                                         const ShChessBonds *chess_list, int32_t num_chess,
                                         const int32_t *drawn, int32_t drawn_count,
                                         const int32_t *static_off, int32_t static_off_count,
                                         bool regulation_bond_draw,
                                         int32_t *out_banned, int32_t max_banned);

/* =========================================================================
 * Section 2: Pool Group Sizing (shared/poolPlan.js)
 * ========================================================================= */

/* pool_scale(n) = (n > 4) ? ((double)n / 4.0) : 1.0 */
SH_API double sh_pool_scale(int32_t n);

/* Exact port of autoPoolSizes(count, opts).
 * Returns true if the resulting single group is enlarged (count == 5, or count == 6 && legacy_six). */
SH_API bool sh_auto_pool_sizes(int32_t count, bool experimental, bool independent,
                               bool fixed_chunks, bool legacy_six,
                               int32_t *out_sizes, int32_t *out_groups, double *out_scale);

/* Canonicalize a room seat->pool plan so pools are numbered 0..k-1 by first appearance. */
SH_API int32_t sh_canonical_pool_plan(const int32_t *plan, int32_t capacity, int32_t *out_plan);

/* =========================================================================
 * Section 3: Compact Flat-Array ShSharedPool & ShPoolShare
 * ========================================================================= */

typedef struct ShPoolEntry {
    int32_t id;
    int32_t cap;
    int32_t left;
    uint8_t tier;
    uint8_t active;
} ShPoolEntry;

typedef struct ShSharedPool {
    ShPoolEntry          entries[SH_MAX_CHESS_DEFS];
    struct ShSharedPool *parent;         /* NULL for group pool; parent group pool for ShPoolShare */
    double               scale;
    int32_t              num_chess;
    int32_t              seat_player_id; /* valid for ShPoolShare */
} ShSharedPool;

typedef ShSharedPool ShPoolShare;

typedef struct ShExtraPoolEntry {
    int32_t id;
    int32_t left;
    uint8_t tier;
    uint8_t tier_exempt; /* 1 = bypass max_tier gate only (never exact_tier) */
} ShExtraPoolEntry;

typedef bool (*ShPoolFilterFn)(int32_t id, const ShPoolEntry *entry, void *ctx);

/* Optional tilt reweighting callback over eligible candidates (matches pool.js opts.tilt(el)).
 * Receives parallel arrays of length `count` and writes reweighted values into `weights[0..count-1]`. */
typedef void (*ShPoolTiltFn)(const int32_t *ids, double *weights, const uint8_t *tiers,
                             int32_t count, void *ctx);

typedef struct ShPoolRollOpts {
    int32_t                 max_tier;           /* <= 0 defaults to 6 */
    int32_t                 exact_tier;         /* -1 = none; 1..6 = exact tier match */
    ShPoolFilterFn          filter;
    void                   *filter_ctx;
    const ShExtraPoolEntry *extra;              /* optional private DIY stock */
    int32_t                 extra_count;
    bool                    ignore_counts;
    const double           *tilt_weights;       /* optional per-chess_idx weight override [0..num_chess-1] */
    const double           *extra_tilt_weights; /* optional per-extra weight override [0..extra_count-1] */
    ShPoolTiltFn            tilt_fn;            /* optional general tilt callback (takes precedence over tilt_weights) */
    void                   *tilt_ctx;
} ShPoolRollOpts;

/* Initialize a SharedPool from dense base copy counts and tiers in insertion order.
 * `ids` may be NULL (defaults to 0..num_chess-1). `banned_flags` may be NULL (none banned).
 * Returns true on valid scale (1.0 .. SH_MAX_POOL_SCALE) and count (0 .. SH_MAX_CHESS_DEFS). */
SH_API bool sh_shared_pool_init(ShSharedPool *pool, int32_t num_chess,
                                const int32_t *ids, const int32_t *base_copies,
                                const uint8_t *tiers, const uint8_t *banned_flags,
                                double scale);

/* Initialize a PoolShare linked to `parent_group_pool` (all caps/lefts start at 0 until dealt). */
SH_API void sh_pool_share_init(ShPoolShare *share, ShSharedPool *parent_group_pool, int32_t seat_player_id);

SH_API bool    sh_pool_has(const ShSharedPool *pool, int32_t chess_idx);
SH_API int32_t sh_pool_cap(const ShSharedPool *pool, int32_t chess_idx);
SH_API int32_t sh_pool_left(const ShSharedPool *pool, int32_t chess_idx);     /* clamped >= 0 */
SH_API int32_t sh_pool_raw_left(const ShSharedPool *pool, int32_t chess_idx); /* signed raw left */
SH_API int32_t sh_pool_total_left(const ShSharedPool *pool);

/* Take up to `n` copies (overdraw=true permits negative raw left).
 * Propagates `-k` to `pool->parent` when `pool` is a ShPoolShare. Returns actual taken `k`. */
SH_API int32_t sh_shared_pool_take(ShSharedPool *pool, int32_t chess_idx, int32_t n, bool overdraw);

/* Return up to `n` copies, paying off negative debt first, clamped at `cap`.
 * Propagates `+k` to `pool->parent` when `pool` is a ShPoolShare. Returns actual returned `k`. */
SH_API int32_t sh_shared_pool_give(ShSharedPool *pool, int32_t chess_idx, int32_t n);

/* Copy-weighted roll: consumes exactly 1 RNG draw when total > 0, and 0 RNG draws when total <= 0.
 * Returns selected entry id (or chess_idx), or -1 if no eligible candidate. */
SH_API int32_t sh_shared_pool_roll(const ShSharedPool *pool, ShRng *rng, const ShPoolRollOpts *opts);

/* Compute tier shares [1..SH_MAX_TIERS] from remaining pool copies with tier <= max_tier.
 * Returns number of non-empty tiers (0 if total remaining copies == 0). */
SH_API int32_t sh_shared_pool_tier_shares(const ShSharedPool *pool, int32_t max_tier,
                                          double out_shares[SH_MAX_TIERS + 1]);

/* =========================================================================
 * Section 4: Compact ShSharedItemPool & rollItem
 * ========================================================================= */

typedef struct ShSharedItemPool {
    int16_t base_cap[SH_MAX_ITEM_DEFS];      /* SH_ITEM_UNCAPPED (-1) for uncapped items */
    int16_t held[SH_MAX_ITEM_DEFS];          /* O(1) incrementally maintained ownership copies */
    int16_t debt[SH_MAX_ITEM_DEFS];          /* copies taken past cap via already-displayed cards */
    int16_t base_item_idx[SH_MAX_ITEM_DEFS]; /* base item index (golden -> normal base) */
    int16_t give_bond_id[SH_MAX_ITEM_DEFS];  /* -1 if none, 0..63 bond id */
    uint8_t is_golden[SH_MAX_ITEM_DEFS];     /* 0 -> need 1, 1 -> need 2 */
    uint8_t tier[SH_MAX_ITEM_DEFS];          /* 1..6 */
    uint8_t shop_eligible[SH_MAX_ITEM_DEFS]; /* 1 if in shopItemsByTier */
    double  scale;
    int32_t num_items;
    uint8_t has_custom_caps;                 /* 1 for split-pool per-seat dealt caps */
} ShSharedItemPool;

typedef struct ShItemRollOpts {
    uint64_t      bias_bond_mask;        /* 0 = no bias; bit b set = active bond b */
    const double *tier_shares_override;  /* optional [SH_MAX_TIERS+1] shifted tier shares (tilt) */
    const double *item_weights;          /* optional per-item_idx weights [0..num_items-1] (tilt) */
} ShItemRollOpts;

/* Initialize ShSharedItemPool.
 * `base_item_idx` may be NULL (defaults to identity i -> i).
 * `give_bond_id` may be NULL (defaults to -1).
 * `is_golden` may be NULL (defaults to 0).
 * `shop_eligible` may be NULL (defaults to 1). */
SH_API bool sh_item_pool_init(ShSharedItemPool *pool, int32_t num_items,
                              const int32_t *base_caps, const uint8_t *tiers,
                              const uint8_t *is_golden, const int16_t *base_item_idx,
                              const int16_t *give_bond_id, const uint8_t *shop_eligible,
                              double scale);

SH_API int32_t sh_item_pool_need(const ShSharedItemPool *pool, int32_t item_idx);
SH_API bool    sh_item_pool_has_cap(const ShSharedItemPool *pool, int32_t item_idx);
SH_API int32_t sh_item_pool_cap(const ShSharedItemPool *pool, int32_t item_idx);
SH_API int32_t sh_item_pool_held(const ShSharedItemPool *pool, int32_t item_idx);
SH_API int32_t sh_item_pool_raw_left(const ShSharedItemPool *pool, int32_t item_idx);
SH_API int32_t sh_item_pool_left(const ShSharedItemPool *pool, int32_t item_idx);
SH_API bool    sh_item_pool_can_gain(const ShSharedItemPool *pool, int32_t item_idx);
SH_API int32_t sh_item_pool_debt_of(const ShSharedItemPool *pool, int32_t item_idx);

/* O(1) incremental held count updates on acquire/equip/remove/destroy/sell */
SH_API int32_t sh_item_pool_on_add(ShSharedItemPool *pool, int32_t item_idx);
SH_API int32_t sh_item_pool_on_remove(ShSharedItemPool *pool, int32_t item_idx);

SH_API int32_t sh_item_pool_owe(ShSharedItemPool *pool, int32_t item_idx, int32_t copies);
SH_API int32_t sh_item_pool_repay(ShSharedItemPool *pool, int32_t item_idx, int32_t copies);

/* Exact port of SharedItemPool.pick(rng, ids, weights):
 * Deduplicates `ids` preserving first-seen order, filters by can_gain, consumes 1 RNG draw when total > 0,
 * and 0 RNG draws when total <= 0. `weights` (optional) is indexed by item_idx. Returns picked item_idx or -1. */
SH_API int32_t sh_item_pool_pick(const ShSharedItemPool *pool, ShRng *rng,
                                 const int32_t *ids, int32_t id_count,
                                 const double *weights);

/* Exact 2-draw RNG port of SharedPool.rollItem(rng, maxTier, stock, bias, tilt):
 * Draw #1 picks tier from sorted ascending tier_shares (or 1 + floor(rng * max(1, max_tier)) if empty).
 * Scans fallback tiers tier..1 then tier+1..6, applies optional bond-bias filter.
 * Draw #2 picks item via stock (or uniform/weighted if stock == NULL). Returns item_idx or -1. */
SH_API int32_t sh_shared_pool_roll_item(const ShSharedPool *chess_pool,
                                        const ShSharedItemPool *item_pool,
                                        ShRng *rng, int32_t max_tier,
                                        const ShItemRollOpts *opts);

/* =========================================================================
 * Section 5: Static Pool Split (dealByTier / splitPoolGroup)
 * ========================================================================= */

typedef struct ShDealCard {
    int32_t id;
    int32_t tier;
    int32_t count;
} ShDealCard;

typedef struct ShPoolGroup {
    int32_t          id;
    int32_t          num_seats;
    int32_t          seat_player_ids[SH_MAX_PLAYER_CAPACITY];
    double           scale;
    ShSharedPool     pool;
    ShSharedItemPool group_item_pool;
    bool             is_split;
    ShPoolShare     *shares;          /* [num_seats] when is_split */
    ShSharedItemPool *seat_item_pools; /* [num_seats] when is_split */
    bool             owns_split_mem;
} ShPoolGroup;

/* Exact port of dealByTier(cards, hands, rng).
 * `out_counts` must have length `num_cards * hands`; entry `out_counts[card_idx * hands + hand_idx]`
 * receives the count of card `card_idx` dealt to hand `hand_idx`. */
SH_API void sh_deal_by_tier(const ShDealCard *cards, int32_t num_cards,
                            int32_t hands, ShRng *rng, int32_t *out_counts);

/* Initialize a pool group from its base chess/item pools and ordered seat player ids. */
SH_API bool sh_pool_group_init(ShPoolGroup *group, int32_t group_id,
                               const int32_t *seat_player_ids, int32_t num_seats,
                               const ShSharedPool *base_chess_pool,
                               const ShSharedItemPool *base_item_pool);

/* Free split-pool memory if allocated by sh_split_pool_group. */
SH_API void sh_pool_group_destroy(ShPoolGroup *group);

/* Exact port of dealChessShares(g, active_seats, rng).
 * `active_seat_ids` lists player ids still playing in seat order. */
SH_API void sh_deal_chess_shares(ShPoolGroup *group, const int32_t *active_seat_ids,
                                 int32_t num_active, ShRng *rng);

/* Exact port of dealItemShares(gd, g, active_seats, rng, stockOf). Clamps per-seat item debt. */
SH_API void sh_deal_item_shares(ShPoolGroup *group, const int32_t *active_seat_ids,
                                int32_t num_active, ShRng *rng);

/* Exact port of splitPoolGroup(gd, g, rng): allocates shares/seat_item_pools (if num_seats >= 2)
 * and, when rng != NULL, calls sh_deal_chess_shares THEN sh_deal_item_shares in exact order. */
SH_API bool sh_split_pool_group(ShPoolGroup *group, ShRng *rng);

/* Zero-malloc variant using caller-provided buffers of length `group->num_seats`. */
SH_API bool sh_split_pool_group_into(ShPoolGroup *group, ShPoolShare *shares_buf,
                                     ShSharedItemPool *item_pools_buf, ShRng *rng);

SH_API ShSharedPool     *sh_pool_group_pool_for(ShPoolGroup *group, int32_t seat_idx);
SH_API ShSharedItemPool *sh_pool_group_item_pool_for(ShPoolGroup *group, int32_t seat_idx);

/* =========================================================================
 * Section 6: Compact ShMatchPlayer & ShMatchState Economy / Prep Engine
 * ========================================================================= */

typedef struct ShChessDef {
    uint8_t tier;         /* 1..6 */
    uint8_t price;        /* shop buy cost */
    uint8_t sell_price;   /* normal (star 1) sell refund */
    uint8_t elite_sell;   /* elite (star >= 2) sell refund */
    uint8_t pool_copies;  /* base shared pool copy count */
    uint8_t merge_count;  /* copies to merge into next star (default 3) */
    uint8_t position;     /* 0=MELEE, 1=RANGED, 2=ALL */
    uint8_t bond_count;   /* 0..4 */
    uint8_t bonds[4];     /* bond indices 0..SH_MATCH_MAX_BONDS-1 */
} ShChessDef;

typedef struct ShBondDef {
    uint8_t is_core;       /* 1 = core, 0 = add-on */
    uint8_t weight;        /* >0 eligible for ban draw */
    uint8_t count_mode;    /* ShBondCountMode */
    uint8_t threshold_cnt; /* 1..4 */
    uint8_t thresholds[4]; /* ascending activation thresholds */
} ShBondDef;

typedef struct ShMatchCatalog {
    ShChessDef chess[SH_MAX_CHESS_DEFS];
    ShBondDef  bonds[SH_MATCH_MAX_BONDS];
    int32_t    num_chess;
    int32_t    num_bonds;

    /* Economy configuration */
    int32_t refresh_price;
    int32_t xp_cost;
    int32_t xp_per_buy;
    int32_t xp_to_level[SH_MAX_TIERS + 1];
    int32_t upgrade_prices[SH_MAX_TIERS + 1];
    uint8_t shop_chess_by_level[SH_MAX_TIERS + 1];
    uint8_t shop_item_by_level[SH_MAX_TIERS + 1];
    int32_t base_income;
    int32_t interest_step;
    int32_t interest_cap;
    int32_t streak_bonus[6];
    int32_t default_hp;
    int32_t default_deploy_cap;
    uint8_t item_prices[SH_MAX_ITEM_DEFS];
} ShMatchCatalog;

typedef struct ShShopSlot {
    int16_t chess_idx; /* chess_idx or item_idx, -1 if empty */
    int16_t price;
    uint8_t kind;      /* ShSlotKind */
    uint8_t bought;    /* 0 or 1 */
    uint8_t locked;    /* 0 or 1 (frozen) */
    uint8_t _pad;
} ShShopSlot;

typedef struct ShMatchUnit {
    uint32_t uid;
    int16_t  chess_idx;              /* chess_idx or item_idx, -1 if empty */
    int16_t  items[SH_MATCH_MAX_EQUIP]; /* equipped item indices, -1 if empty */
    int8_t   r;                      /* board row (9..12), -1 off-board */
    int8_t   c;                      /* board col (2..10), -1 off-board */
    uint8_t  star;                   /* 1 = normal, 2 = elite (golden), 3 = max */
    uint8_t  dir;                    /* ShDir (default SH_DIR_RIGHT) */
    uint8_t  pool_copies;            /* copies held from pool (conserved on merge/sell) */
    uint8_t  kind;                   /* ShPieceKind */
    uint8_t  item_count;             /* 0..SH_MATCH_MAX_EQUIP */
    uint8_t  active;                 /* 1 if occupied */
} ShMatchUnit;

typedef struct ShMatchPlayer {
    int32_t     seat;
    uint32_t    player_id;
    int32_t     hp;             /* LP */
    int32_t     gold;
    int32_t     level;          /* 1..6 */
    int32_t     xp;
    int32_t     upgrade_price;
    int32_t     win_streak;
    int32_t     lose_streak;
    int32_t     free_refreshes;
    int32_t     deploy_cap;
    uint32_t    refresh_seq;
    uint32_t    bond_active_mask;
    uint8_t     ready;
    uint8_t     eliminated;
    uint8_t     is_bot;
    uint8_t     shop_frozen;
    uint8_t     shop_chess_slots;
    uint8_t     shop_item_slots;
    uint8_t     pool_group_idx;
    uint8_t     _pad;

    ShShopSlot  shop[SH_MATCH_SHOP_SLOTS];
    ShMatchUnit hand[SH_MATCH_HAND_SLOTS];
    ShMatchUnit bench[SH_MATCH_BENCH_SLOTS];
    ShMatchUnit board[SH_MATCH_BOARD_SLOTS];
    uint8_t     bond_counts[SH_MATCH_MAX_BONDS];
} ShMatchPlayer;

typedef struct ShMatchState {
    uint32_t              match_id;
    int32_t               round;
    uint32_t              phase;
    uint32_t              next_uid;
    int32_t               num_players;
    uint32_t              disabled_bond_mask;
    double                pool_scale;

    ShRng                 rng_shop;
    ShRng                 rng_pool;
    ShRng                 rng_misc;

    const ShMatchCatalog *catalog;

    ShSharedPool          pool;
    ShSharedItemPool      item_pool;
    bool                  static_pool_split;
    ShPoolGroup           pool_group;
    ShMatchPlayer         players[SH_MAX_PLAYER_CAPACITY];
} ShMatchState;

/* Initialize catalog with standard Stronghold economy defaults. */
SH_API void sh_match_catalog_default(ShMatchCatalog *cat);

/* Initialize a match state with `num_players` (1..SH_MAX_PLAYER_CAPACITY) and seed. */
SH_API ShMatchErr sh_match_init(ShMatchState *m, const ShMatchCatalog *catalog,
                                uint32_t match_id, uint32_t seed,
                                int32_t num_players, const uint32_t *player_ids,
                                const uint8_t *is_bot_flags,
                                const ShSharedItemPool *init_item_pool,
                                const uint8_t *banned_chess_flags);

/* Enable 卡池静态初始化 (staticPoolSplit) on an initialized match (deals per-seat shares). */
SH_API bool       sh_match_enable_static_pool_split(ShMatchState *m);
SH_API void       sh_match_deinit(ShMatchState *m);
SH_API ShSharedPool     *sh_match_pool_for(ShMatchState *m, int32_t seat_idx);
SH_API ShSharedItemPool *sh_match_item_pool_for(ShMatchState *m, int32_t seat_idx);

/* Deterministic prep operations */
SH_API ShMatchErr sh_match_shop_refresh(ShMatchState *m, int32_t seat_idx,
                                        bool keep_frozen, bool is_free);
SH_API ShMatchErr sh_match_shop_buy(ShMatchState *m, int32_t seat_idx, int32_t slot_idx);
SH_API ShMatchErr sh_match_sell(ShMatchState *m, int32_t seat_idx, uint32_t uid);
SH_API ShMatchErr sh_match_buy_xp(ShMatchState *m, int32_t seat_idx);
SH_API ShMatchErr sh_match_place_unit(ShMatchState *m, int32_t seat_idx, uint32_t uid,
                                      int32_t r, int32_t c, uint8_t dir);
SH_API ShMatchErr sh_match_move_unit(ShMatchState *m, int32_t seat_idx, uint32_t uid,
                                     int32_t dst_r, int32_t dst_c, uint8_t dir);
SH_API int32_t    sh_match_calc_interest(const ShMatchState *m, int32_t seat_idx);
SH_API int32_t    sh_match_calc_round_income(const ShMatchState *m, int32_t seat_idx);
SH_API void       sh_match_recalc_bonds(ShMatchState *m, int32_t seat_idx);

/* Helper: total copies currently held by all active players for a given chess_idx */
SH_API int32_t    sh_match_total_held_copies(const ShMatchState *m, int32_t chess_idx);

/* Flat binary checkpoint serialization with IEEE-802.3 CRC-32 checksum */
SH_API uint32_t   sh_match_crc32(const uint8_t *data, size_t len);
SH_API size_t     sh_match_checkpoint_size(const ShMatchState *m);
SH_API ShMatchErr sh_match_checkpoint_save(const ShMatchState *m, uint8_t *buf,
                                           size_t buf_cap, size_t *out_len);
SH_API ShMatchErr sh_match_checkpoint_load(ShMatchState *m, const ShMatchCatalog *catalog,
                                           const uint8_t *buf, size_t buf_len);

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_MATCH_H */
