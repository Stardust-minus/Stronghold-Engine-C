/* test/c/test_match_pool.c — Pure C23 unit, RNG-exact parity, invariant & benchmark tests
 * for sh_match (SharedPool, PoolShare, SharedItemPool, Static Pool Split, Match Economy & Checkpoints). */

#define _POSIX_C_SOURCE 200809L

#include "stronghold/sh_match.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>

static int32_t g_tests_passed = 0;

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
    g_tests_passed++; \
} while (0)

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static size_t current_rss_kb(void) {
    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) == 0) {
        return (size_t)ru.ru_maxrss;
    }
    return 0;
}

/* =========================================================================
 * 1. Exact Mulberry32 Shuffle & drawDisabledBonds Parity
 * ========================================================================= */

static void test_shuffle_and_disabled_bonds(void) {
    /* Golden Mulberry32 Fisher-Yates shuffle vector (seed=123456) */
    ShRng rng;
    sh_rng_init(&rng, 123456u);
    int32_t arr[10] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 };
    sh_rng_shuffle_i32(&rng, arr, 10);
    const int32_t exp_arr[10] = { 2, 0, 9, 4, 5, 6, 1, 8, 7, 3 };
    for (int32_t i = 0; i < 10; i++) CHECK(arr[i] == exp_arr[i]);
    CHECK(rng.state == 3599313885u);

    /* Zero/one length shuffle consumes 0 RNG */
    uint32_t st_before = rng.state;
    int32_t single[1] = { 42 };
    sh_rng_shuffle_i32(&rng, single, 1);
    sh_rng_shuffle_i32(&rng, single, 0);
    CHECK(rng.state == st_before);

    /* Build bond & chess tables matching the golden drawDisabledBonds reference */
    ShBondMeta bonds[15];
    for (int32_t i = 0; i < 14; i++) {
        bonds[i].id = i;
        bonds[i].is_core = (i < 6) ? 1 : 0;
        bonds[i].weight = 1;
        bonds[i].static_off = 0;
        bonds[i]._pad = 0;
    }
    bonds[14] = (ShBondMeta){ .id = 100, .is_core = 0, .weight = 1, .static_off = 1, ._pad = 0 };

    ShChessBonds chess[8] = {
        { 0, 1, { 0, 0, 0, 0 } },
        { 1, 2, { 1, 6, 0, 0 } },
        { 2, 2, { 2, 7, 0, 0 } },
        { 3, 1, { 3, 0, 0, 0 } },
        { 4, 2, { 4, 8, 0, 0 } },
        { 5, 2, { 5, 9, 0, 0 } },
        { 6, 2, { 0, 10, 0, 0 } },
        { 7, 2, { 1, 11, 0, 0 } },
    };

    /* Standard mode (seed=99991) */
    sh_rng_init(&rng, 99991u);
    ShDisabledBondsResult res;
    sh_draw_disabled_bonds(bonds, 15, chess, 8, 3, 4, false, false, &rng, &res);
    CHECK(rng.state == 504053267u);
    CHECK(!res.has_choice);
    CHECK(res.static_off_count == 1 && res.static_off[0] == 100);
    /* Drawn bond ids sorted ascending: {0, 3, 5, 7, 8, 12, 13} */
    const int32_t exp_drawn_std[7] = { 0, 3, 5, 7, 8, 12, 13 };
    CHECK(res.drawn_count == 7);
    for (int32_t i = 0; i < 7; i++) CHECK(res.drawn[i] == exp_drawn_std[i]);
    CHECK(res.banned_count == 2 && res.banned[0] == 0 && res.banned[1] == 3);

    /* Regulation solo split mode (same seed=99991 -> exact same final RNG state 504053267) */
    sh_rng_init(&rng, 99991u);
    sh_draw_disabled_bonds(bonds, 15, chess, 8, 3, 4, true, true, &rng, &res);
    CHECK(rng.state == 504053267u);
    CHECK(res.has_choice);
    CHECK(res.choice_picked == -1);
    CHECK(res.choice_group_len == 3);
    /* Groups: [5, 0, 3] and [4, 2, 1] */
    CHECK(res.choice_groups[0][0] == 5 && res.choice_groups[0][1] == 0 && res.choice_groups[0][2] == 3);
    CHECK(res.choice_groups[1][0] == 4 && res.choice_groups[1][1] == 2 && res.choice_groups[1][2] == 1);
    const int32_t exp_drawn_solo[4] = { 7, 8, 12, 13 };
    CHECK(res.drawn_count == 4);
    for (int32_t i = 0; i < 4; i++) CHECK(res.drawn[i] == exp_drawn_solo[i]);
    CHECK(res.banned_count == 0);

    /* Regulation core-priority exclusion check (0 RNG consumed) */
    int32_t picked_drawn[7] = { 0, 3, 5, 7, 8, 12, 13 };
    int32_t reg_banned[8];
    int32_t rb = sh_banned_chess_for_bonds(bonds, 15, chess, 8, picked_drawn, 7,
                                           res.static_off, res.static_off_count,
                                           true, reg_banned, 8);
    /* Under regulation core-priority: c0(b0), c3(b3), c5(core b5), c6(core b0) are banned! */
    CHECK(rb == 4 && reg_banned[0] == 0 && reg_banned[1] == 3 && reg_banned[2] == 5 && reg_banned[3] == 6);
}

/* =========================================================================
 * 2. Pool Group Sizing (sh_pool_scale, sh_auto_pool_sizes, canonical plan)
 * ========================================================================= */

static void test_pool_sizing(void) {
    CHECK(sh_pool_scale(1) == 1.0);
    CHECK(sh_pool_scale(4) == 1.0);
    CHECK(sh_pool_scale(5) == 1.25);
    CHECK(sh_pool_scale(6) == 1.5);
    CHECK(sh_pool_scale(20) == 5.0);

    int32_t sizes[SH_MAX_PLAYER_CAPACITY];
    int32_t groups = 0;
    double scale = 0.0;
    bool enl = false;

    /* Standard 4-seat */
    enl = sh_auto_pool_sizes(4, false, false, false, false, sizes, &groups, &scale);
    CHECK(!enl && groups == 1 && sizes[0] == 4 && scale == 1.0);

    /* Experimental 5-seat (enlarged 5/4) */
    enl = sh_auto_pool_sizes(5, true, false, false, false, sizes, &groups, &scale);
    CHECK(enl && groups == 1 && sizes[0] == 5 && scale == 1.25);

    /* Experimental 6-seat (3 + 3) */
    enl = sh_auto_pool_sizes(6, true, false, false, false, sizes, &groups, &scale);
    CHECK(!enl && groups == 2 && sizes[0] == 3 && sizes[1] == 3 && scale == 1.0);

    /* Experimental 6-seat legacySix (enlarged 6/4) */
    enl = sh_auto_pool_sizes(6, true, false, false, true, sizes, &groups, &scale);
    CHECK(enl && groups == 1 && sizes[0] == 6 && scale == 1.5);

    /* Experimental 7-seat (4 + 3) */
    enl = sh_auto_pool_sizes(7, true, false, false, false, sizes, &groups, &scale);
    CHECK(!enl && groups == 2 && sizes[0] == 4 && sizes[1] == 3 && scale == 1.0);

    /* Experimental 10-seat balanced (4 + 3 + 3) vs fixedChunks (4 + 4 + 2) */
    enl = sh_auto_pool_sizes(10, true, false, false, false, sizes, &groups, &scale);
    CHECK(!enl && groups == 3 && sizes[0] == 4 && sizes[1] == 3 && sizes[2] == 3 && scale == 1.0);

    enl = sh_auto_pool_sizes(10, true, false, true, false, sizes, &groups, &scale);
    CHECK(!enl && groups == 3 && sizes[0] == 4 && sizes[1] == 4 && sizes[2] == 2 && scale == 1.0);

    /* Experimental 20-seat fixedChunks (5 x 4) */
    enl = sh_auto_pool_sizes(20, true, false, true, false, sizes, &groups, &scale);
    CHECK(!enl && groups == 5 && scale == 1.0);
    for (int32_t i = 0; i < 5; i++) CHECK(sizes[i] == 4);

    /* Independent 6-seat (6 x 1) */
    enl = sh_auto_pool_sizes(6, true, true, false, false, sizes, &groups, &scale);
    CHECK(!enl && groups == 6 && scale == 1.0);
    for (int32_t i = 0; i < 6; i++) CHECK(sizes[i] == 1);

    /* Canonical pool plan */
    int32_t raw_plan[6] = { 2, 2, 5, 1, 5, 2 };
    int32_t canon[6];
    int32_t n_pools = sh_canonical_pool_plan(raw_plan, 6, canon);
    CHECK(n_pools == 3);
    CHECK(canon[0] == 0 && canon[1] == 0 && canon[2] == 1 && canon[3] == 2 && canon[4] == 1 && canon[5] == 0);
}

/* =========================================================================
 * 3. SharedPool, PoolShare, Overdraw/Debt, Roll & RollItem RNG Parity
 * ========================================================================= */

static bool filter_even_id(int32_t id, const ShPoolEntry *entry, void *ctx) {
    (void)entry;
    (void)ctx;
    return (id % 2) == 0;
}

static void tilt_only_id_4(const int32_t *ids, double *weights, const uint8_t *tiers,
                           int32_t count, void *ctx) {
    (void)tiers;
    (void)ctx;
    for (int32_t i = 0; i < count; i++) {
        weights[i] = (ids[i] == 4) ? 10.0 : 0.0;
    }
}

static void test_shared_pool_and_item_pool(void) {
    const int32_t base_copies[8] = { 12, 12, 14, 14, 18, 16, 8, 5 };
    const uint8_t tiers[8]       = {  1,  1,  2,  2,  3,  4, 5, 6 };

    ShSharedPool pool;
    CHECK(sh_shared_pool_init(&pool, 8, NULL, base_copies, tiers, NULL, 1.0));
    CHECK(sh_pool_has(&pool, 0) && sh_pool_cap(&pool, 0) == 12 && sh_pool_left(&pool, 0) == 12);
    CHECK(sh_pool_total_left(&pool) == 99);

    /* Invalid scale rejected */
    ShSharedPool bad_pool;
    CHECK(!sh_shared_pool_init(&bad_pool, 8, NULL, base_copies, tiers, NULL, 0.5));
    CHECK(!sh_shared_pool_init(&bad_pool, 8, NULL, base_copies, tiers, NULL, 6.0));

    /* Scaled pool (5 seats => 1.25x ceil) */
    ShSharedPool scaled;
    CHECK(sh_shared_pool_init(&scaled, 8, NULL, base_copies, tiers, NULL, 1.25));
    CHECK(sh_pool_cap(&scaled, 0) == 15); /* ceil(12 * 1.25) = 15 */
    CHECK(sh_pool_cap(&scaled, 2) == 18); /* ceil(14 * 1.25) = 18 */
    CHECK(sh_pool_cap(&scaled, 7) == 7);  /* ceil(5 * 1.25) = 7 */

    /* Exact golden roll parity (seed=77777, 12 rolls at max_tier=4) */
    ShRng rng;
    sh_rng_init(&rng, 77777u);
    ShPoolRollOpts ropts = { .max_tier = 4, .exact_tier = -1 };
    const int32_t exp_rolls[12] = { 1, 5, 2, 1, 1, 5, 3, 0, 2, 0, 2, 4 };
    for (int32_t i = 0; i < 12; i++) {
        uint32_t s0 = rng.state;
        int32_t got = sh_shared_pool_roll(&pool, &rng, &ropts);
        CHECK(got == exp_rolls[i]);
        /* Verify exact 1 RNG step consumed */
        ShRng step_check;
        sh_rng_from_state(&step_check, s0);
        (void)sh_rng_next(&step_check);
        CHECK(rng.state == step_check.state);
    }
    CHECK(rng.state == 504031053u);

    /* Overdraw & give debt repayment */
    CHECK(sh_shared_pool_take(&pool, 7, 10, false) == 5); /* capped at available 5 */
    CHECK(sh_pool_raw_left(&pool, 7) == 0 && sh_pool_left(&pool, 7) == 0);
    CHECK(sh_shared_pool_take(&pool, 7, 3, true) == 3);   /* overdraw allowed */
    CHECK(sh_pool_raw_left(&pool, 7) == -3 && sh_pool_left(&pool, 7) == 0);

    /* Rolling exact_tier=6 now has 0 copies -> MUST consume 0 RNG draws */
    uint32_t before_empty = rng.state;
    ShPoolRollOpts t6_opts = { .max_tier = 6, .exact_tier = 6 };
    CHECK(sh_shared_pool_roll(&pool, &rng, &t6_opts) == -1);
    CHECK(rng.state == before_empty);

    /* give() pays off debt first (-3 -> -1), public left stays 0 */
    CHECK(sh_shared_pool_give(&pool, 7, 2) == 2);
    CHECK(sh_pool_raw_left(&pool, 7) == -1 && sh_pool_left(&pool, 7) == 0);
    /* Returning 10 clamps at cap=5 (only 6 accepted: -1 -> +5) */
    CHECK(sh_shared_pool_give(&pool, 7, 10) == 6);
    CHECK(sh_pool_raw_left(&pool, 7) == 5 && sh_pool_left(&pool, 7) == 5);

    /* Extra private DIY entry with tier_exempt=1 bypasses max_tier, NOT exact_tier */
    ShExtraPoolEntry diy[1] = { { .id = 900, .left = 4, .tier = 6, .tier_exempt = 1 } };
    ShPoolRollOpts diy_opts = {
        .max_tier = 1, .exact_tier = -1, .filter = filter_even_id,
        .extra = diy, .extra_count = 1
    };
    /* Only c0(12) and diy 900(4) pass even filter at max_tier=1 */
    double tw[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    double etw[1] = { 1.0 };
    diy_opts.tilt_weights = tw;
    diy_opts.extra_tilt_weights = etw;
    CHECK(sh_shared_pool_roll(&pool, &rng, &diy_opts) == 900);

    /* exact_tier=1 must NOT select tier-6 tier_exempt DIY entry */
    diy_opts.exact_tier = 1;
    uint32_t before_zero_tilt = rng.state;
    CHECK(sh_shared_pool_roll(&pool, &rng, &diy_opts) == -1);
    CHECK(rng.state == before_zero_tilt); /* 0 RNG draws when total weight == 0 */

    /* General tilt_fn callback selects only id 4 (0-weight candidates never picked) */
    ShPoolRollOpts tfn_opts = { .max_tier = 6, .exact_tier = -1, .tilt_fn = tilt_only_id_4 };
    for (int32_t i = 0; i < 5; i++) {
        CHECK(sh_shared_pool_roll(&pool, &rng, &tfn_opts) == 4);
    }

    /* Empty chess pool rollItem fallback: 1 + floor(rng * max(1, max_tier)) + upward tier fallback */
    ShSharedPool empty_chess;
    CHECK(sh_shared_pool_init(&empty_chess, 0, NULL, NULL, NULL, NULL, 1.0));
    const int32_t hi_caps[2]  = { 3, 3 };
    const uint8_t hi_tiers[2] = { 5, 6 };
    ShSharedItemPool hi_items;
    CHECK(sh_item_pool_init(&hi_items, 2, hi_caps, hi_tiers, NULL, NULL, NULL, NULL, 1.0));
    uint32_t s_empty = rng.state;
    int32_t got_hi = sh_shared_pool_roll_item(&empty_chess, &hi_items, &rng, 2, NULL);
    /* tier picked in 1..2, no items in 1..2 -> scans up to tier 5 -> picks item 0 (exact 2 RNG draws) */
    CHECK(got_hi == 0);
    ShRng sc2;
    sh_rng_from_state(&sc2, s_empty);
    (void)sh_rng_next(&sc2);
    (void)sh_rng_next(&sc2);
    CHECK(rng.state == sc2.state);

    /* ShSharedItemPool & rollItem golden parity */
    const int32_t item_caps[7]       = { 6, 6, 5, 5, 4, 3, 3 };
    const uint8_t item_tiers[7]      = { 1, 1, 2, 2, 3, 5, 5 };
    const int16_t item_give_bond[7]  = { 0, -1, 2, 3, -1, 0, 5 };

    ShSharedItemPool ipool;
    CHECK(sh_item_pool_init(&ipool, 7, item_caps, item_tiers, NULL, NULL, item_give_bond, NULL, 1.0));

    /* Unbiased rollItem (seed=88888, max_tier=5, 8 rolls, exact 2 RNG draws each) */
    sh_rng_init(&rng, 88888u);
    const int32_t exp_items[8] = { 1, 3, 4, 1, 4, 2, 6, 4 };
    for (int32_t i = 0; i < 8; i++) {
        uint32_t s0 = rng.state;
        int32_t got = sh_shared_pool_roll_item(&pool, &ipool, &rng, 5, NULL);
        CHECK(got == exp_items[i]);
        /* Verify exact 2 RNG draws */
        ShRng sc;
        sh_rng_from_state(&sc, s0);
        (void)sh_rng_next(&sc);
        (void)sh_rng_next(&sc);
        CHECK(rng.state == sc.state);
    }
    CHECK(rng.state == 3535338120u);

    /* Bond-biased rollItem (bias = {b0, b3}, exact same 2 RNG draws per roll -> same final state!) */
    sh_rng_init(&rng, 88888u);
    ShItemRollOpts bopts = { .bias_bond_mask = (UINT64_C(1) << 0) | (UINT64_C(1) << 3) };
    const int32_t exp_biased[8] = { 0, 3, 4, 0, 4, 3, 5, 4 };
    for (int32_t i = 0; i < 8; i++) {
        int32_t got = sh_shared_pool_roll_item(&pool, &ipool, &rng, 5, &bopts);
        CHECK(got == exp_biased[i]);
    }
    CHECK(rng.state == 3535338120u);

    /* Golden item need=2, O(1) held tracking, owe/repay, dedup pick */
    const int32_t gcaps[3]    = { 3, 3, SH_ITEM_UNCAPPED };
    const uint8_t gtiers[3]   = { 1, 1, 2 };
    const uint8_t is_g[3]     = { 0, 1, 0 };
    const int16_t bidx[3]     = { 0, 0, 2 }; /* item 1 is golden version of item 0 */
    ShSharedItemPool gpool;
    CHECK(sh_item_pool_init(&gpool, 3, gcaps, gtiers, is_g, bidx, NULL, NULL, 1.0));
    CHECK(sh_item_pool_need(&gpool, 0) == 1 && sh_item_pool_need(&gpool, 1) == 2);
    CHECK(sh_item_pool_can_gain(&gpool, 1));
    CHECK(sh_item_pool_on_add(&gpool, 1) == 2); /* golden adds 2 to base 0 */
    CHECK(sh_item_pool_left(&gpool, 0) == 1);
    CHECK(sh_item_pool_can_gain(&gpool, 0));    /* 1 >= 1 */
    CHECK(!sh_item_pool_can_gain(&gpool, 1));   /* 1 < 2 */
    CHECK(sh_item_pool_owe(&gpool, 1, 2) == 2 && sh_item_pool_debt_of(&gpool, 0) == 2);
    CHECK(sh_item_pool_owe(&gpool, 2, 5) == 0); /* uncapped records no debt */
    CHECK(sh_item_pool_repay(&gpool, 0, 1) == 1 && sh_item_pool_debt_of(&gpool, 0) == 1);
    CHECK(sh_item_pool_repay(&gpool, 0, 9) == 1 && sh_item_pool_debt_of(&gpool, 0) == 0);
    CHECK(sh_item_pool_on_remove(&gpool, 1) == 0 && sh_item_pool_left(&gpool, 0) == 3);

    /* Deduplication preserving first-seen order in sh_item_pool_pick */
    int32_t dup_ids[5] = { 2, 0, 2, 0, 2 };
    double w_zero[3] = { 0.0, 0.0, 0.0 };
    uint32_t st_z = rng.state;
    CHECK(sh_item_pool_pick(&gpool, &rng, dup_ids, 5, w_zero) == -1);
    CHECK(rng.state == st_z); /* 0 RNG draws when total weight == 0 */
}

/* =========================================================================
 * 4. Exact Static Pool Split (dealByTier & splitPoolGroup) + Parent Sync
 * ========================================================================= */

static void test_static_pool_split(void) {
    /* Golden dealByTier vector (seed=424242) */
    const ShDealCard cards[8] = {
        { 0, 1, 12 }, { 1, 1, 12 }, { 2, 1, 12 },
        { 3, 2, 14 }, { 4, 2, 14 },
        { 5, 3, 18 }, { 6, 5, 8 }, { 7, 6, 5 }
    };
    const int32_t exp_dealt[8][4] = {
        { 2, 5, 4, 1 }, { 4, 2, 1, 5 }, { 3, 2, 4, 3 },
        { 3, 3, 5, 3 }, { 4, 4, 2, 4 },
        { 4, 4, 5, 5 }, { 2, 2, 2, 2 }, { 1, 2, 1, 1 }
    };
    int32_t out_dealt[8 * 4];
    ShRng rng;
    sh_rng_init(&rng, 424242u);
    sh_deal_by_tier(cards, 8, 4, &rng, out_dealt);
    CHECK(rng.state == 3336273583u);
    for (int32_t c = 0; c < 8; c++) {
        for (int32_t h = 0; h < 4; h++) {
            CHECK(out_dealt[c * 4 + h] == exp_dealt[c][h]);
        }
    }

    /* Golden splitPoolGroup vector (seed=55555): chess shares THEN item shares */
    const int32_t base_copies[8] = { 12, 12, 14, 14, 18, 16, 8, 5 };
    const uint8_t tiers[8]       = {  1,  1,  2,  2,  3,  4, 5, 6 };
    const int32_t item_caps[7]   = { 6, 6, 5, 5, 4, 3, 3 };
    const uint8_t item_tiers[7]  = { 1, 1, 2, 2, 3, 5, 5 };

    ShSharedPool base_chess;
    ShSharedItemPool base_items;
    CHECK(sh_shared_pool_init(&base_chess, 8, NULL, base_copies, tiers, NULL, 1.0));
    CHECK(sh_item_pool_init(&base_items, 7, item_caps, item_tiers, NULL, NULL, NULL, NULL, 1.0));

    int32_t seat_ids[4] = { 10, 11, 12, 13 };
    ShPoolGroup grp;
    CHECK(sh_pool_group_init(&grp, 1, seat_ids, 4, &base_chess, &base_items));

    sh_rng_init(&rng, 55555u);
    CHECK(sh_split_pool_group(&grp, &rng));
    CHECK(rng.state == 1688586374u);

    const int32_t exp_chess_shares[4][8] = {
        { 1, 5, 4, 3, 4, 4, 2, 2 },
        { 4, 2, 4, 3, 5, 4, 2, 1 },
        { 4, 2, 3, 4, 5, 4, 2, 1 },
        { 3, 3, 3, 4, 4, 4, 2, 1 }
    };
    const int32_t exp_item_shares[4][7] = {
        { 1, 2, 2, 0, 1, 1, 0 },
        { 2, 1, 1, 1, 1, 1, 1 },
        { 1, 2, 1, 2, 1, 0, 2 },
        { 2, 1, 1, 2, 1, 1, 0 }
    };
    for (int32_t s = 0; s < 4; s++) {
        ShSharedPool *sp = sh_pool_group_pool_for(&grp, s);
        ShSharedItemPool *ip = sh_pool_group_item_pool_for(&grp, s);
        for (int32_t c = 0; c < 8; c++) {
            CHECK(sh_pool_cap(sp, c) == exp_chess_shares[s][c]);
            CHECK(sh_pool_left(sp, c) == exp_chess_shares[s][c]);
        }
        for (int32_t i = 0; i < 7; i++) {
            CHECK(sh_item_pool_cap(ip, i) == exp_item_shares[s][i]);
        }
    }

    /* PoolShare parent sync: take/overdraw/give on seat 0 updates parent group pool identically */
    ShSharedPool *s0 = sh_pool_group_pool_for(&grp, 0);
    CHECK(sh_shared_pool_take(s0, 0, 3, true) == 3); /* cap=1 -> raw_left = -2 */
    CHECK(sh_pool_raw_left(s0, 0) == -2 && sh_pool_left(s0, 0) == 0);
    CHECK(sh_pool_raw_left(&grp.pool, 0) == 12 - 3); /* group raw left = 9 == sum(shares raw left) */

    int32_t sum_raw = 0;
    for (int32_t s = 0; s < 4; s++) sum_raw += sh_pool_raw_left(&grp.shares[s], 0);
    CHECK(sum_raw == sh_pool_raw_left(&grp.pool, 0));

    /* Give back 1 copy -> debt shrinks -2 -> -1, group raw left 9 -> 10 */
    CHECK(sh_shared_pool_give(s0, 0, 1) == 1);
    CHECK(sh_pool_raw_left(s0, 0) == -1 && sh_pool_raw_left(&grp.pool, 0) == 10);

    /* Simulate item overdraw debt on seat 0, then eliminate seat 3 and re-deal among seats 0,1,2 */
    ShSharedItemPool *ip0 = sh_pool_group_item_pool_for(&grp, 0);
    /* Seat 0 has cap=1 on item 0; hold 3 copies and owe 2 debt */
    sh_item_pool_on_add(ip0, 0);
    sh_item_pool_on_add(ip0, 0);
    sh_item_pool_on_add(ip0, 0);
    sh_item_pool_owe(ip0, 0, 2);
    CHECK(sh_item_pool_debt_of(ip0, 0) == 2);

    int32_t survivors[3] = { 10, 11, 12 };
    sh_deal_chess_shares(&grp, survivors, 3, &rng);
    sh_deal_item_shares(&grp, survivors, 3, &rng);

    /* Group raw left conservation across all 8 chess after re-deal */
    for (int32_t c = 0; c < 8; c++) {
        int32_t sum_s = 0;
        for (int32_t s = 0; s < 4; s++) sum_s += sh_pool_raw_left(&grp.shares[s], c);
        CHECK(sum_s == sh_pool_raw_left(&grp.pool, c));
        /* Eliminated seat 3 keeps 0 copies left */
        CHECK(sh_pool_raw_left(&grp.shares[3], c) == 0);
    }
    /* Debt on seat 0 item 0 clamped to <= max(0, held - new_cap) */
    int32_t new_cap0 = sh_item_pool_cap(ip0, 0);
    int32_t max_debt = 3 - new_cap0;
    if (max_debt < 0) max_debt = 0;
    CHECK(sh_item_pool_debt_of(ip0, 0) <= max_debt);

    sh_pool_group_destroy(&grp);

    /* 1-seat group must remain unsplit (returns false, consumes 0 RNG) */
    int32_t solo_seat[1] = { 99 };
    ShPoolGroup solo_grp;
    CHECK(sh_pool_group_init(&solo_grp, 2, solo_seat, 1, &base_chess, &base_items));
    uint32_t st_solo = rng.state;
    CHECK(!sh_split_pool_group(&solo_grp, &rng));
    CHECK(!solo_grp.is_split && rng.state == st_solo);
    CHECK(sh_pool_group_pool_for(&solo_grp, 0) == &solo_grp.pool);
    sh_pool_group_destroy(&solo_grp);
}

/* =========================================================================
 * 5. Match Economy / Prep Engine: Star-Up, Copy Conservation, Bonds, Checkpoint
 * ========================================================================= */

static void build_test_catalog(ShMatchCatalog *cat, ShSharedItemPool *ipool) {
    sh_match_catalog_default(cat);
    cat->num_chess = 18;
    cat->num_bonds = 6;

    const uint8_t copies_by_tier[7] = { 0, 12, 14, 18, 16, 8, 5 };
    const uint8_t price_by_tier[7]  = { 0,  2,  3,  3,  3, 4, 4 };

    for (int32_t i = 0; i < cat->num_chess; i++) {
        uint8_t tier = (uint8_t)((i / 3) + 1);
        cat->chess[i].tier = tier;
        cat->chess[i].price = price_by_tier[tier];
        cat->chess[i].sell_price = 1;
        cat->chess[i].elite_sell = 3;
        cat->chess[i].pool_copies = copies_by_tier[tier];
        cat->chess[i].merge_count = 3;
        cat->chess[i].position = (uint8_t)(i % 2);
        cat->chess[i].bond_count = 2;
        cat->chess[i].bonds[0] = (uint8_t)(i % 4);
        cat->chess[i].bonds[1] = (uint8_t)(4 + (i % 2));
    }

    for (int32_t b = 0; b < 4; b++) {
        cat->bonds[b] = (ShBondDef){ .is_core = 1, .weight = 1, .count_mode = SH_BOND_MODE_BOARD,
                                     .threshold_cnt = 2, .thresholds = { 2, 4, 0, 0 } };
    }
    cat->bonds[4] = (ShBondDef){ .is_core = 0, .weight = 1, .count_mode = SH_BOND_MODE_BOARD_AND_DECK,
                                 .threshold_cnt = 1, .thresholds = { 2, 0, 0, 0 } };
    cat->bonds[5] = (ShBondDef){ .is_core = 0, .weight = 1, .count_mode = SH_BOND_MODE_BOARD_ALL_ELITE,
                                 .threshold_cnt = 1, .thresholds = { 1, 0, 0, 0 } };

    int32_t icaps[12];
    uint8_t itiers[12];
    int16_t igive[12];
    for (int32_t i = 0; i < 12; i++) {
        icaps[i] = 6;
        itiers[i] = (uint8_t)((i % 6) + 1);
        igive[i] = (i % 3 == 0) ? (int16_t)(i / 3) : (int16_t)-1;
    }
    CHECK(sh_item_pool_init(ipool, 12, icaps, itiers, NULL, NULL, igive, NULL, 1.0));
}

static void assert_copy_conservation(const ShMatchState *m) {
    for (int32_t cid = 0; cid < m->pool.num_chess; cid++) {
        if (!sh_pool_has(&m->pool, cid)) continue;
        int32_t raw_left = sh_pool_raw_left(&m->pool, cid);
        int32_t held = sh_match_total_held_copies(m, cid);
        int32_t cap = sh_pool_cap(&m->pool, cid);
        CHECK(raw_left <= cap);
        CHECK(raw_left + held == cap);
    }
}

static void test_match_prep_and_checkpoint(void) {
    ShMatchCatalog cat;
    ShSharedItemPool ipool;
    build_test_catalog(&cat, &ipool);

    ShMatchState m;
    uint32_t pids[4] = { 101, 102, 103, 104 };
    uint8_t bots[4] = { 0, 1, 1, 1 };
    CHECK(sh_match_init(&m, &cat, 7001u, 98765u, 4, pids, bots, &ipool, NULL) == SH_MATCH_OK);
    assert_copy_conservation(&m);

    /* Give player 0 generous gold for testing */
    m.players[0].gold = 50;
    CHECK(sh_match_calc_interest(&m, 0) == 5);
    m.players[0].win_streak = 4;
    CHECK(sh_match_calc_round_income(&m, 0) == 5 + 5 + 2);

    /* Refresh shop */
    CHECK(sh_match_shop_refresh(&m, 0, false, true) == SH_MATCH_OK);
    CHECK(m.players[0].refresh_seq == 1);

    /* Force 3 copies of chess_idx=0 into shop slots to verify automatic 3-of-a-kind star-up */
    for (int32_t i = 0; i < 3; i++) {
        m.players[0].shop[i] = (ShShopSlot){ .chess_idx = 0, .price = 2, .kind = SH_SLOT_CHESS, .bought = 0, .locked = 0 };
    }

    /* Buy copy 1, place it on board (9, 3, SH_DIR_DOWN) */
    CHECK(sh_match_shop_buy(&m, 0, 0) == SH_MATCH_OK);
    CHECK(m.players[0].hand[0].active && m.players[0].hand[0].chess_idx == 0 && m.players[0].hand[0].star == 1);
    uint32_t uid0 = m.players[0].hand[0].uid;
    CHECK(sh_match_place_unit(&m, 0, uid0, 9, 3, SH_DIR_DOWN) == SH_MATCH_OK);
    CHECK(m.players[0].board[0].active && m.players[0].board[0].r == 9 && m.players[0].board[0].c == 3);
    CHECK(m.players[0].board[0].dir == SH_DIR_DOWN);
    assert_copy_conservation(&m);

    /* Re-orient in place & move to (10, 5) */
    CHECK(sh_match_move_unit(&m, 0, uid0, 9, 3, SH_DIR_LEFT) == SH_MATCH_OK);
    CHECK(m.players[0].board[0].dir == SH_DIR_LEFT);
    CHECK(sh_match_move_unit(&m, 0, uid0, 10, 5, SH_DIR_UP) == SH_MATCH_OK);
    CHECK(m.players[0].board[0].r == 10 && m.players[0].board[0].c == 5 && m.players[0].board[0].dir == SH_DIR_UP);

    /* Buy copy 2 -> stays in hand (2 total copies) */
    CHECK(sh_match_shop_buy(&m, 0, 1) == SH_MATCH_OK);
    assert_copy_conservation(&m);

    /* Buy copy 3 -> automatic 3-of-a-kind star-up! Merged 2-star elite inherits board tile (10, 5, SH_DIR_UP) and holds 3 pool copies */
    CHECK(sh_match_shop_buy(&m, 0, 2) == SH_MATCH_OK);
    assert_copy_conservation(&m);

    int32_t elite_count = 0;
    uint32_t elite_uid = 0;
    for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
        if (m.players[0].board[i].active && m.players[0].board[i].chess_idx == 0) {
            CHECK(m.players[0].board[i].star == 2);
            CHECK(m.players[0].board[i].pool_copies == 3);
            CHECK(m.players[0].board[i].r == 10 && m.players[0].board[i].c == 5);
            CHECK(m.players[0].board[i].dir == SH_DIR_UP);
            elite_uid = m.players[0].board[i].uid;
            elite_count++;
        }
    }
    CHECK(elite_count == 1);
    /* Bond 5 is BOARD_ALL_ELITE with threshold 1 -> chess 0 has bond[1]=4 (even), wait: check bond[0]=0 */
    CHECK(m.players[0].bond_counts[0] == 1);
    CHECK(m.players[0].bond_counts[4] == 1); /* BOARD_AND_DECK */

    /* Buy a second distinct unit of bond 0 (chess_idx=4, bonds={0,4}) to activate bond 0 & bond 4 */
    m.players[0].shop[0] = (ShShopSlot){ .chess_idx = 4, .price = 3, .kind = SH_SLOT_CHESS, .bought = 0, .locked = 0 };
    CHECK(sh_match_shop_buy(&m, 0, 0) == SH_MATCH_OK);
    /* Bond 4 (BOARD_AND_DECK) activates immediately while chess 4 is still in hand! */
    CHECK(m.players[0].bond_counts[4] == 2);
    CHECK((m.players[0].bond_active_mask & (1u << 4)) != 0u);
    CHECK(m.players[0].bond_counts[0] == 1); /* BOARD only: chess 4 still in hand */

    uint32_t uid4 = 0;
    for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS; i++) {
        if (m.players[0].hand[i].active && m.players[0].hand[i].chess_idx == 4) {
            uid4 = m.players[0].hand[i].uid;
            break;
        }
    }
    CHECK(uid4 != 0);
    CHECK(sh_match_place_unit(&m, 0, uid4, 11, 6, SH_DIR_RIGHT) == SH_MATCH_OK);
    CHECK(m.players[0].bond_counts[0] == 2);
    CHECK((m.players[0].bond_active_mask & (1u << 0)) != 0u);

    /* Buy XP -> level 1 -> 2 */
    CHECK(m.players[0].level == 1);
    CHECK(sh_match_buy_xp(&m, 0) == SH_MATCH_OK);
    CHECK(m.players[0].level == 2 && m.players[0].shop_chess_slots == 4);

    /* Checkpoint round-trip: bit-exact equality */
    size_t ckpt_sz = sh_match_checkpoint_size(&m);
    CHECK(ckpt_sz > 0);
    uint8_t *buf = (uint8_t *)malloc(ckpt_sz);
    CHECK(buf != NULL);
    size_t written = 0;
    CHECK(sh_match_checkpoint_save(&m, buf, ckpt_sz, &written) == SH_MATCH_OK);
    CHECK(written == ckpt_sz);

    ShMatchState restored;
    memset(&restored, 0xA5, sizeof(restored));
    CHECK(sh_match_checkpoint_load(&restored, &cat, buf, written) == SH_MATCH_OK);
    CHECK(memcmp(&m, &restored, sizeof(ShMatchState)) == 0);

    /* Corruption detection: flip 1 bit in payload -> must fail CRC32 check */
    buf[written - 1] ^= 0x01u;
    CHECK(sh_match_checkpoint_load(&restored, &cat, buf, written) == SH_MATCH_ERR_CORRUPT);
    free(buf);

    /* Sell 2-star elite -> returns all 3 copies to pool! */
    int32_t gold_before_sell = m.players[0].gold;
    CHECK(sh_match_sell(&m, 0, elite_uid) == SH_MATCH_OK);
    CHECK(m.players[0].gold == gold_before_sell + 3);
    CHECK(sh_pool_raw_left(&m.pool, 0) == sh_pool_cap(&m.pool, 0));
    assert_copy_conservation(&m);

    /* Freeze slot 0 and refresh with keep_frozen=true -> slot 0 stays intact */
    m.players[0].shop[0] = (ShShopSlot){ .chess_idx = 5, .price = 3, .kind = SH_SLOT_CHESS, .bought = 0, .locked = 1 };
    m.players[0].shop_frozen = 1;
    CHECK(sh_match_shop_refresh(&m, 0, true, true) == SH_MATCH_OK);
    CHECK(m.players[0].shop[0].chess_idx == 5 && m.players[0].shop[0].locked == 1);

    /* Manual refresh (keep_frozen=false) clears shop_frozen */
    CHECK(sh_match_shop_refresh(&m, 0, false, false) == SH_MATCH_OK);
    CHECK(m.players[0].shop_frozen == 0);

    /* Equip bond-granting item (item 3 gives bond 1) onto board unit uid4 -> activates bond 1 count */
    for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
        if (m.players[0].board[i].active && m.players[0].board[i].uid == uid4) {
            m.players[0].board[i].items[0] = 3;
            m.players[0].board[i].item_count = 1;
            break;
        }
    }
    sh_match_recalc_bonds(&m, 0);
    CHECK(m.players[0].bond_counts[1] == 1);

    /* Withdraw uid4 from board back to hand */
    CHECK(sh_match_move_unit(&m, 0, uid4, -1, -1, SH_DIR_RIGHT) == SH_MATCH_OK);
    CHECK(m.players[0].bond_counts[0] == 0 && m.players[0].bond_counts[1] == 0);
    assert_copy_conservation(&m);
}

/* =========================================================================
 * 6. Benchmark: 3,000 Concurrent Matches x Full Prep Round + Checkpoint
 * ========================================================================= */

static void bench_3000_matches(void) {
    enum { N_MATCHES = 3000 };

    ShMatchCatalog cat;
    ShSharedItemPool ipool;
    build_test_catalog(&cat, &ipool);

    ShMatchState *matches = (ShMatchState *)calloc(N_MATCHES, sizeof(ShMatchState));
    CHECK(matches != NULL);

    uint32_t pids[4] = { 1, 2, 3, 4 };
    uint8_t bots[4] = { 0, 1, 1, 1 };

    for (int32_t i = 0; i < N_MATCHES; i++) {
        CHECK(sh_match_init(&matches[i], &cat, (uint32_t)(i + 1), (uint32_t)(10000 + i),
                            4, pids, bots, &ipool, NULL) == SH_MATCH_OK);
        for (int32_t s = 0; s < 4; s++) matches[i].players[s].gold = 30;
    }

    size_t ckpt_cap = sh_match_checkpoint_size(&matches[0]);
    uint8_t *ckpt_buf = (uint8_t *)malloc(ckpt_cap);
    CHECK(ckpt_buf != NULL);

    double t0 = now_sec();
    uint64_t total_ops = 0;
    uint32_t checksum_sink = 0;

    for (int32_t i = 0; i < N_MATCHES; i++) {
        ShMatchState *m = &matches[i];
        for (int32_t s = 0; s < 4; s++) {
            /* Shop refresh + buy up to 3 chess + place 1 + buy XP + recalc bonds */
            sh_match_shop_refresh(m, s, false, true);
            total_ops++;
            for (int32_t sl = 0; sl < 3; sl++) {
                if (sh_match_shop_buy(m, s, sl) == SH_MATCH_OK) total_ops++;
            }
            if (m->players[s].hand[0].active && m->players[s].hand[0].kind == SH_PIECE_CHESS) {
                sh_match_place_unit(m, s, m->players[s].hand[0].uid, 9, 2 + s, SH_DIR_RIGHT);
                total_ops++;
            }
            if (sh_match_buy_xp(m, s) == SH_MATCH_OK) total_ops++;
            sh_match_recalc_bonds(m, s);
            total_ops++;
        }
        size_t out_len = 0;
        CHECK(sh_match_checkpoint_save(m, ckpt_buf, ckpt_cap, &out_len) == SH_MATCH_OK);
        checksum_sink ^= ckpt_buf[12] | ((uint32_t)ckpt_buf[13] << 8);
        total_ops++;
    }

    double elapsed = now_sec() - t0;
    size_t rss_kb = current_rss_kb();

    /* Spot-check copy conservation invariant across all 3,000 matches */
    for (int32_t i = 0; i < N_MATCHES; i++) {
        assert_copy_conservation(&matches[i]);
    }

    printf("\n=== Struct Sizes ===\n");
    printf("  sizeof(ShPoolEntry)      = %zu B\n", sizeof(ShPoolEntry));
    printf("  sizeof(ShSharedPool)     = %zu B\n", sizeof(ShSharedPool));
    printf("  sizeof(ShSharedItemPool) = %zu B\n", sizeof(ShSharedItemPool));
    printf("  sizeof(ShMatchUnit)      = %zu B\n", sizeof(ShMatchUnit));
    printf("  sizeof(ShMatchPlayer)    = %zu B\n", sizeof(ShMatchPlayer));
    printf("  sizeof(ShMatchState)     = %zu B\n", sizeof(ShMatchState));
    printf("  4-player checkpoint size = %zu B\n", ckpt_cap);

    printf("\n=== 3,000-Match Prep Round Benchmark ===\n");
    printf("  Matches          : %d (12,000 active seats)\n", N_MATCHES);
    printf("  Total prep ops   : %llu\n", (unsigned long long)total_ops);
    printf("  Elapsed          : %.3f ms (%.3f us / match)\n",
           elapsed * 1000.0, (elapsed * 1e6) / (double)N_MATCHES);
    printf("  Throughput       : %.1f matches/sec | %.1f ops/sec\n",
           (double)N_MATCHES / elapsed, (double)total_ops / elapsed);
    printf("  Peak RSS         : %.2f MB (%.2f KB / match)\n",
           (double)rss_kb / 1024.0, (double)rss_kb / (double)N_MATCHES);
    printf("  Checksum sink    : 0x%08x\n", checksum_sink);

    free(ckpt_buf);
    free(matches);
}

int main(void) {
    test_shuffle_and_disabled_bonds();
    test_pool_sizing();
    test_shared_pool_and_item_pool();
    test_static_pool_split();
    test_match_prep_and_checkpoint();
    bench_3000_matches();

    printf("\n[test_match_pool] ALL %d ASSERTIONS PASSED!\n", g_tests_passed);
    return 0;
}
