/* test/c/test_bot.c — Unit & integration tests for sh_bot (formation repair + parallel rehearsal) */

#include "stronghold/sh_bot.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
    if (cond) { \
        g_pass++; \
    } else { \
        g_fail++; \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg); \
    } \
} while (0)

#define CHECK_NEAR(a, b, eps, msg) CHECK(fabs((a) - (b)) <= (eps), msg)

static const char *TEST_ROWS[SH_ROWS] = {
    "XXXXXXXXXXXXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX",
    "XXErrrrrrrSXXXXXXXXXX","XXrrrrrrrrSXXXXXXXXXX","XXrrrrrrrrSXXXXXXXXXX",
    "XXrrrrrrrrSXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
};

/* =========================================================================
 * 1. Bitmask Formation Relations Tests
 * ========================================================================= */

static void test_formation_relations(void) {
    /* Route 0 (ground, n=5): row 9, cols 10 -> 9 -> 8 -> 7 -> 6 -> 5 -> 4 -> 3 -> 2 */
    int16_t r0_tiles[9];
    for (int i = 0; i < 9; i++) r0_tiles[i] = (int16_t)sh_tile_key(9, 10 - i);

    /* Route 1 (ground, n=0 => weight 1.0): row 10, cols 10 -> 9 -> 8 -> 7 -> 6 */
    int16_t r1_tiles[5];
    for (int i = 0; i < 5; i++) r1_tiles[i] = (int16_t)sh_tile_key(10, 10 - i);

    /* Route 2 (fly, n=3): row 11, cols 10 -> 9 -> 8 -> 7 */
    int16_t r2_tiles[4];
    for (int i = 0; i < 4; i++) r2_tiles[i] = (int16_t)sh_tile_key(11, 10 - i);

    ShBotModel model;
    memset(&model, 0, sizeof(model));
    model.route_count = 3;
    sh_bot_route_init(&model.routes[0], false, 5.0, r0_tiles, 9);
    sh_bot_route_init(&model.routes[1], false, 0.0, r1_tiles, 5);
    sh_bot_route_init(&model.routes[2], true,  3.0, r2_tiles, 4);

    ShBotUnit units[5];
    memset(units, 0, sizeof(units));

    /* Unit 0: Ground blocker at (9, 6) => route 0 index at=4, prev=(9, 7) */
    units[0].uid = 10;
    units[0].key = (int16_t)sh_tile_key(9, 6);
    units[0].dir = SH_DIR_RIGHT;
    units[0].kind = SH_KIND_OP;
    units[0].attacks = true;
    units[0].blocks = true;
    units[0].ground = true;
    units[0].dps = 100.0;
    sh_cover_set(units[0].cover, sh_tile_key(9, 6));
    sh_cover_set(units[0].cover, sh_tile_key(9, 7)); /* covers contact (9,7) + self (9,6) => 2 + 3 = 5 tiles */

    /* Unit 1: Sniper at (10, 5) covering (9,6), (9,7), (9,8) + air tiles (11,8), (11,7) */
    units[1].uid = 20;
    units[1].key = (int16_t)sh_tile_key(10, 5);
    units[1].dir = SH_DIR_RIGHT;
    units[1].kind = SH_KIND_OP;
    units[1].attacks = true;
    units[1].ground = true;
    units[1].air = true;
    units[1].dps = 200.0;
    sh_cover_set(units[1].cover, sh_tile_key(9, 6));
    sh_cover_set(units[1].cover, sh_tile_key(9, 7));
    sh_cover_set(units[1].cover, sh_tile_key(9, 8));
    sh_cover_set(units[1].cover, sh_tile_key(11, 8));
    sh_cover_set(units[1].cover, sh_tile_key(11, 7));

    /* Unit 2: Unsupported blocker on route 1 at (10, 8) => at=2, prev=(10, 9).
     * Also sits on route 1; nobody else covers both (10, 8) and (10, 9). */
    units[2].uid = 30;
    units[2].key = (int16_t)sh_tile_key(10, 8);
    units[2].dir = SH_DIR_RIGHT;
    units[2].kind = SH_KIND_OP;
    units[2].attacks = true;
    units[2].blocks = true;
    units[2].ground = true;
    units[2].dps = 80.0;
    sh_cover_set(units[2].cover, sh_tile_key(10, 8)); /* only self, not contact (10,9) => 1 tile */

    /* Unit 3: Medic at (9, 5) covering (9, 6) and itself (9, 5) */
    units[3].uid = 40;
    units[3].key = (int16_t)sh_tile_key(9, 5);
    units[3].dir = SH_DIR_RIGHT;
    units[3].kind = SH_KIND_OP;
    units[3].is_heal = true;
    units[3].attacks = false;
    sh_cover_set(units[3].cover, sh_tile_key(9, 5));
    sh_cover_set(units[3].cover, sh_tile_key(9, 6));

    /* Unit 4: Inactive attacker off-route */
    units[4].uid = 50;
    units[4].key = (int16_t)sh_tile_key(2, 2);
    units[4].dir = SH_DIR_UP;
    units[4].kind = SH_KIND_OP;
    units[4].attacks = true;
    units[4].ground = true;
    units[4].dps = 500.0;
    sh_cover_set(units[4].cover, sh_tile_key(3, 2));

    ShBotRelations rel;
    sh_bot_formation_relations(&model, units, 5, &rel);

    /* Healed: only unit 0 is healed (medic does NOT heal itself!) */
    CHECK(rel.healed[0] == 1, "unit 0 healed by medic");
    CHECK(rel.healed[1] == 0, "unit 1 not healed");
    CHECK(rel.healed[2] == 0, "unit 2 not healed");
    CHECK(rel.healed[3] == 0, "medic does not heal itself");
    CHECK(rel.healed[4] == 0, "unit 4 not healed");

    /* Held: route 0 & 1 held; route 2 (fly) never held */
    CHECK(rel.held[0] == 1, "route 0 held");
    CHECK(rel.held[1] == 1, "route 1 held");
    CHECK(rel.held[2] == 0, "fly route 2 not held");

    /* Contacts: unit 0 on r0 supported (1), unit 2 on r1 unsupported (0), others -1 */
    CHECK(rel.contacts[0][0] == 1, "unit 0 supported on route 0");
    CHECK(rel.contacts[0][1] == -1, "unit 0 not front on route 1");
    CHECK(rel.contacts[2][1] == 0, "unit 2 unsupported on route 1");
    CHECK(rel.contacts[1][0] == -1, "sniper not front on route 0");
    CHECK(rel.missing == 1, "exactly 1 missing contact");

    /* Active: units 0, 1, 2 active; unit 3 (medic, !attacks) inactive; unit 4 inactive attacker */
    CHECK(rel.active[0] == 1, "unit 0 active");
    CHECK(rel.active[1] == 1, "unit 1 active");
    CHECK(rel.active[2] == 1, "unit 2 active");
    CHECK(rel.active[3] == 0, "medic not counted active");
    CHECK(rel.active[4] == 0, "off-route attacker inactive");
    CHECK(rel.inactive_attackers == 1, "exactly 1 inactive attacker");

    /* Exposure math:
     * Route 0 (w=5, approach=(9,10)..(9,6), contact=(9,7)):
     *   u0: 2 tiles + 3 bonus = 5 => 5 * 100 * 5 = 2500
     *   u1: 3 tiles + 3 bonus = 6 => 5 * 200 * 6 = 6000
     * Route 1 (w=1, approach=(10,10)..(10,8), contact=(10,9)):
     *   u2: 1 tile + 0 bonus = 1 => 1 * 80 * 1 = 80
     * Route 2 (fly, w=3, approach=(11,10)..(11,7), contact=-1):
     *   u1: 2 tiles => air[2] = 200 * 2 = 400; exposure += 3 * 400 = 1200
     * Total exposure = 2500 + 6000 + 80 + 1200 = 9780
     */
    CHECK_NEAR(rel.air[0], 0.0, 1e-9, "air[0] == 0");
    CHECK_NEAR(rel.air[2], 400.0, 1e-9, "air[2] == 400");
    CHECK_NEAR(rel.exposure, 9780.0, 1e-9, "exact exposure with +3 contact bonus");
    CHECK_NEAR(rel.rank[0], -1.0, 1e-9, "rank[0] == -missing");
    CHECK_NEAR(rel.rank[1], -1.0, 1e-9, "rank[1] == -inactive");
    CHECK_NEAR(rel.rank[2], 9780.0, 1e-9, "rank[2] == exposure");

    /* Test fallback when route tile_mask is zeroed */
    ShBotModel m2 = model;
    sh_cover_clear(m2.routes[0].tile_mask);
    ShBotRelations rel2;
    sh_bot_formation_relations(&m2, units, 5, &rel2);
    CHECK(rel2.missing == rel.missing && fabs(rel2.exposure - rel.exposure) < 1e-9,
          "zeroed tile_mask fallback produces identical relations");

    /* Multiple blockers on same route + at==0 edge case (prev_tile = tiles[0]) */
    ShBotModel m3;
    memset(&m3, 0, sizeof(m3));
    m3.route_count = 1;
    sh_bot_route_init(&m3.routes[0], false, 2.0, r0_tiles, 9);

    ShBotUnit u3[3];
    memset(u3, 0, sizeof(u3));
    /* Blocker 0 at tiles[0] = (9,10) (at == 0 => prev_tile == (9,10)) */
    u3[0].uid = 1; u3[0].key = r0_tiles[0]; u3[0].attacks = true; u3[0].blocks = true; u3[0].ground = true; u3[0].dps = 50.0;
    sh_cover_set(u3[0].cover, r0_tiles[0]);
    /* Blocker 1 at tiles[3] = (9,7) (at == 3 => prev_tile == tiles[2]=(9,8)) */
    u3[1].uid = 2; u3[1].key = r0_tiles[3]; u3[1].attacks = true; u3[1].blocks = true; u3[1].ground = true; u3[1].dps = 50.0;
    sh_cover_set(u3[1].cover, r0_tiles[3]);
    /* Support unit 2 covers tiles[0] (supports blocker 0!), does NOT cover tiles[2] (blocker 1 unsupported) */
    u3[2].uid = 3; u3[2].key = (int16_t)sh_tile_key(10, 10); u3[2].attacks = true; u3[2].ground = true; u3[2].dps = 100.0;
    sh_cover_set(u3[2].cover, r0_tiles[0]);
    sh_cover_set(u3[2].cover, r0_tiles[3]);

    ShBotRelations rel3;
    sh_bot_formation_relations(&m3, u3, 3, &rel3);
    CHECK(rel3.contacts[0][0] == 1, "at==0 blocker supported when ally covers tiles[0]");
    CHECK(rel3.contacts[1][0] == 0, "second blocker unsupported when prev_tile not covered");
    CHECK(rel3.missing == 1, "exactly 1 missing among 2 blockers");
    /* first = min(0, 3) = 0; approach = {tiles[0]}; contact = tiles[0]
     * u3[0]: 1 + 3 = 4 => 2 * 50 * 4 = 400
     * u3[1]: 0 tiles on approach => inactive!
     * u3[2]: 1 + 3 = 4 => 2 * 100 * 4 = 800
     * Total exposure = 1200 */
    CHECK(rel3.active[1] == 0 && rel3.inactive_attackers == 1, "rear blocker past first=0 is inactive");
    CHECK_NEAR(rel3.exposure, 1200.0, 1e-9, "first=min(at)=0 exact approach + contact bonus");
}

/* =========================================================================
 * 2. All 5 preserves_formation Rejection Cases + better_formation Tests
 * ========================================================================= */

static void test_preserves_and_better(void) {
    ShBotRelations base;
    memset(&base, 0, sizeof(base));
    for (int i = 0; i < 4; i++)
        for (int r = 0; r < 2; r++)
            base.contacts[i][r] = -1;
    base.contacts[0][0] = 1;
    base.contacts[1][1] = 0;
    base.active[0] = 1;
    base.active[1] = 1;
    base.held[0] = 1;
    base.air[1] = 300.0;
    base.healed[0] = 1;
    base.rank[0] = -1.0;
    base.rank[1] = 0.0;
    base.rank[2] = 1000.0;

    /* Identical preserves */
    CHECK(sh_bot_preserves_formation(&base, &base, 4, 2), "identical preserves");

    /* Rejection 1: supported contact drops 1 -> 0 or 1 -> -1 */
    ShBotRelations t = base;
    t.contacts[0][0] = 0;
    CHECK(!sh_bot_preserves_formation(&base, &t, 4, 2), "reject contact 1->0");
    t.contacts[0][0] = -1;
    CHECK(!sh_bot_preserves_formation(&base, &t, 4, 2), "reject contact 1->-1");

    /* Improvement 0 -> 1 is allowed */
    t = base;
    t.contacts[1][1] = 1;
    CHECK(sh_bot_preserves_formation(&base, &t, 4, 2), "allow contact 0->1");

    /* Rejection 2: active 1 -> 0 */
    t = base;
    t.active[1] = 0;
    CHECK(!sh_bot_preserves_formation(&base, &t, 4, 2), "reject active 1->0");

    /* Rejection 3: held 1 -> 0 */
    t = base;
    t.held[0] = 0;
    CHECK(!sh_bot_preserves_formation(&base, &t, 4, 2), "reject held 1->0");

    /* Rejection 4: air decreases */
    t = base;
    t.air[1] = 299.9;
    CHECK(!sh_bot_preserves_formation(&base, &t, 4, 2), "reject air decrease");
    t.air[1] = 350.0;
    CHECK(sh_bot_preserves_formation(&base, &t, 4, 2), "allow air increase");

    /* Rejection 5: healed 1 -> 0 */
    t = base;
    t.healed[0] = 0;
    CHECK(!sh_bot_preserves_formation(&base, &t, 4, 2), "reject healed 1->0");

    /* better_formation: lexicographic with 1e-9 tolerance */
    ShBotRelations a = base, b = base;
    CHECK(!sh_bot_better_formation(&a, &b), "equal is not better");
    a.rank[2] = b.rank[2] + 5e-10;
    CHECK(!sh_bot_better_formation(&a, &b), "within 1e-9 tolerance is not better");
    a.rank[2] = b.rank[2] + 2e-9;
    CHECK(sh_bot_better_formation(&a, &b), "> 1e-9 on rank[2] is better");

    /* rank[0] dominates rank[2] */
    a = base; b = base;
    a.rank[0] = 0.0; b.rank[0] = -1.0;
    a.rank[2] = 10.0; b.rank[2] = 99999.0;
    CHECK(sh_bot_better_formation(&a, &b), "rank[0] dominates rank[2]");

    /* rank[1] dominates rank[2] */
    a = base; b = base;
    a.rank[1] = 0.0; b.rank[1] = -1.0;
    a.rank[2] = 10.0; b.rank[2] = 99999.0;
    CHECK(sh_bot_better_formation(&a, &b), "rank[1] dominates rank[2]");
}

/* =========================================================================
 * 3. Gauss-Seidel refine_formation + Plan Deduplication Tests
 * ========================================================================= */

typedef struct TestCandCtx {
    int32_t legal_keys[16];
    int32_t legal_count;
    int32_t rel_rc[16];
    int32_t rel_count;
} TestCandCtx;

static int32_t test_cand_fn(void *vctx, int32_t unit_idx, const ShBotUnit *unit,
                            ShBotUnitCand *out_cands, int32_t max_cands) {
    const TestCandCtx *ctx = (const TestCandCtx *)vctx;
    int32_t n = 0;
    for (int32_t li = 0; li < ctx->legal_count; li++) {
        int32_t k = ctx->legal_keys[li];
        int32_t r = sh_tile_row(k);
        int32_t c = sh_tile_col(k);
        for (int32_t d = 0; d < 4 && n < max_cands; d++) {
            out_cands[n].key = (int16_t)k;
            out_cands[n].dir = (uint8_t)d;
            sh_bot_build_cover(ctx->rel_rc, ctx->rel_count, r, c, (ShDir)d, 0, out_cands[n].cover);
            n++;
        }
    }
    return n;
}

static void test_refine_and_dedup(void) {
    /* Route 0: row 9, cols 10..4 */
    int16_t r0[7];
    for (int i = 0; i < 7; i++) r0[i] = (int16_t)sh_tile_key(9, 10 - i);

    ShBotModel model;
    memset(&model, 0, sizeof(model));
    model.route_count = 1;
    sh_bot_route_init(&model.routes[0], false, 4.0, r0, 7);

    /* Relative 3x3 forward range */
    TestCandCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    int32_t rel[] = { 0,0, 0,1, 0,2, 1,0, 1,1, 1,2, -1,0, -1,1 };
    memcpy(ctx.rel_rc, rel, sizeof(rel));
    ctx.rel_count = 8;
    ctx.legal_keys[0] = sh_tile_key(10, 5);
    ctx.legal_keys[1] = sh_tile_key(10, 6);
    ctx.legal_keys[2] = sh_tile_key(10, 7);
    ctx.legal_keys[3] = sh_tile_key(9, 6);  /* occupied by blocker */
    ctx.legal_count = 4;

    ShBotUnit orig[4];
    memset(orig, 0, sizeof(orig));

    /* Unit 0: Blocker at (9, 6), facing right */
    orig[0].uid = 1;
    orig[0].key = (int16_t)sh_tile_key(9, 6);
    orig[0].dir = SH_DIR_RIGHT;
    orig[0].kind = SH_KIND_OP;
    orig[0].attacks = true;
    orig[0].blocks = true;
    orig[0].ground = true;
    orig[0].dps = 100.0;
    sh_cover_set(orig[0].cover, sh_tile_key(9, 6));
    sh_cover_set(orig[0].cover, sh_tile_key(9, 7));

    /* Unit 1: Sniper at (10, 5) facing LEFT (initially does NOT support blocker at (9,6)+(9,7)!) */
    orig[1].uid = 2;
    orig[1].key = (int16_t)sh_tile_key(10, 5);
    orig[1].dir = SH_DIR_LEFT;
    orig[1].kind = SH_KIND_OP;
    orig[1].attacks = true;
    orig[1].ground = true;
    orig[1].dps = 200.0;
    sh_bot_build_cover(ctx.rel_rc, ctx.rel_count, 10, 5, SH_DIR_LEFT, 0, orig[1].cover);

    /* Unit 2: Token (must NEVER be moved by refine_formation) */
    orig[2].uid = 3;
    orig[2].key = (int16_t)sh_tile_key(10, 4);
    orig[2].dir = SH_DIR_LEFT;
    orig[2].kind = SH_KIND_TOKEN;
    orig[2].attacks = true;
    orig[2].ground = true;
    orig[2].dps = 500.0;

    /* Unit 3: Medic (must NEVER be moved by refine_formation) */
    orig[3].uid = 4;
    orig[3].key = (int16_t)sh_tile_key(9, 5);
    orig[3].dir = SH_DIR_RIGHT;
    orig[3].kind = SH_KIND_OP;
    orig[3].is_heal = true;
    orig[3].attacks = false;
    sh_cover_set(orig[3].cover, sh_tile_key(9, 6));

    ShBotRelations r_before, r_after;
    sh_bot_formation_relations(&model, orig, 4, &r_before);
    CHECK(r_before.missing == 1, "before refine: missing == 1");

    /* passes=0 must do nothing */
    ShBotUnit out0[4];
    int32_t m0 = sh_bot_refine_formation(&model, orig, 4, test_cand_fn, &ctx, 0, out0);
    CHECK(m0 == 0 && out0[1].dir == SH_DIR_LEFT, "passes=0 leaves formation unchanged");

    /* passes=2 repairs contact without moving token/medic or colliding on occupied tile */
    ShBotUnit out[4];
    int32_t moves = sh_bot_refine_formation(&model, orig, 4, test_cand_fn, &ctx, 2, out);
    sh_bot_formation_relations(&model, out, 4, &r_after);

    CHECK(moves > 0, "refine accepted at least one improving move");
    CHECK(r_after.missing == 0, "refine repaired missing contact to 0");
    CHECK(sh_bot_preserves_formation(&r_before, &r_after, 4, 1), "refine preserved all 5 invariants");
    CHECK(sh_bot_better_formation(&r_after, &r_before), "refined formation strictly better");
    CHECK(out[2].key == orig[2].key && out[2].dir == orig[2].dir, "token never moved");
    CHECK(out[3].key == orig[3].key && out[3].dir == orig[3].dir, "medic never moved");
    CHECK(out[1].key != out[0].key, "sniper never collides with blocker tile");
    CHECK(r_after.healed[0] == 1, "blocker remains healed by medic");

    /* Plan signature & deduplication */
    ShBotPlan plans[5];
    memset(plans, 0, sizeof(plans));

    /* Gauss-Seidel same-pass tile handoff: unit 0 vacates (9,8) -> unit 1 immediately claims (9,8) in pass 1 */
    {
        int16_t grt[4] = {
            (int16_t)sh_tile_key(9, 10), (int16_t)sh_tile_key(9, 9),
            (int16_t)sh_tile_key(9, 8),  (int16_t)sh_tile_key(9, 7)
        };
        ShBotModel gm;
        memset(&gm, 0, sizeof(gm));
        gm.route_count = 1;
        sh_bot_route_init(&gm.routes[0], false, 1.0, grt, 4);

        TestCandCtx gctx;
        memset(&gctx, 0, sizeof(gctx));
        int32_t fwd3[] = { 0, 1, 0, 2, 0, 3 };
        memcpy(gctx.rel_rc, fwd3, sizeof(fwd3));
        gctx.rel_count = 3;
        gctx.legal_keys[0] = sh_tile_key(9, 8); /* max 2 route tiles (RIGHT: 9,9 & 9,10) */
        gctx.legal_keys[1] = sh_tile_key(9, 6); /* max 3 route tiles (RIGHT: 9,7 & 9,8 & 9,9) */
        gctx.legal_count = 2;

        ShBotUnit gu[2];
        memset(gu, 0, sizeof(gu));
        /* Unit 0 starts at (9,8) facing LEFT (1 tile: 9,7) -> strictly prefers (9,6) RIGHT (3 tiles) */
        gu[0].uid = 1; gu[0].key = (int16_t)sh_tile_key(9, 8); gu[0].dir = SH_DIR_LEFT;
        gu[0].kind = SH_KIND_OP; gu[0].attacks = true; gu[0].ground = true; gu[0].dps = 100.0;
        sh_bot_build_cover(gctx.rel_rc, gctx.rel_count, 9, 8, SH_DIR_LEFT, 0, gu[0].cover);

        /* Unit 1 starts off-route at (11,5) -> claims (9,8) vacated by unit 0 in same pass! */
        gu[1].uid = 2; gu[1].key = (int16_t)sh_tile_key(11, 5); gu[1].dir = SH_DIR_DOWN;
        gu[1].kind = SH_KIND_OP; gu[1].attacks = true; gu[1].ground = true; gu[1].dps = 100.0;
        sh_bot_build_cover(gctx.rel_rc, gctx.rel_count, 11, 5, SH_DIR_DOWN, 0, gu[1].cover);

        ShBotUnit gout[2];
        int32_t gmoves = sh_bot_refine_formation(&gm, gu, 2, test_cand_fn, &gctx, 1, gout);
        CHECK(gmoves == 2, "Gauss-Seidel pass 1 moves both units");
        CHECK(gout[0].key == sh_tile_key(9, 6) && gout[1].key == sh_tile_key(9, 8),
              "unit 1 immediately claims tile (9,8) vacated by unit 0 in same pass");
    }

    /* Plan 0: uid 20@(9,6,R), uid 10@(10,5,U) */
    plans[0].count = 2;
    plans[0].entries[0] = (ShBotPlanEntry){ .uid = 20, .key = (int16_t)sh_tile_key(9, 6), .dir = SH_DIR_RIGHT };
    plans[0].entries[1] = (ShBotPlanEntry){ .uid = 10, .key = (int16_t)sh_tile_key(10, 5), .dir = SH_DIR_UP };

    /* Plan 1: exact same as Plan 0 but entries in reversed order! */
    plans[1].count = 2;
    plans[1].entries[0] = plans[0].entries[1];
    plans[1].entries[1] = plans[0].entries[0];

    /* Plan 2: different dir */
    plans[2] = plans[0];
    plans[2].entries[1].dir = SH_DIR_RIGHT;

    /* Plan 3: duplicate of Plan 2 */
    plans[3] = plans[2];

    /* Plan 4: different tile */
    plans[4] = plans[0];
    plans[4].entries[0].key = (int16_t)sh_tile_key(9, 7);

    uint64_t s0 = sh_bot_plan_signature(plans[0].entries, plans[0].count);
    uint64_t s1 = sh_bot_plan_signature(plans[1].entries, plans[1].count);
    uint64_t s2 = sh_bot_plan_signature(plans[2].entries, plans[2].count);
    CHECK(s0 == s1, "plan_signature invariant to entry order");
    CHECK(s0 != s2, "plan_signature distinguishes different dir");

    int32_t kept_idx[5];
    ShBotPlan kept_plans[5];
    int32_t nk = sh_bot_distinct_plans(plans, 5, kept_idx, kept_plans, 5);
    CHECK(nk == 3, "distinct_plans keeps 3 unique plans from 5");
    CHECK(kept_idx[0] == 0 && kept_idx[1] == 2 && kept_idx[2] == 4,
          "distinct_plans preserves exact first occurrences [0, 2, 4]");
}

/* =========================================================================
 * 4. Rehearsal Scoring & beatsCandidate Tests
 * ========================================================================= */

static void test_rehearsal_beats(void) {
    CHECK_NEAR(sh_rehearsal_score(2, 15, 3), -2000.0 + 15.0 - 0.03, 1e-12, "exact rehearsal score");

    ShRehearsalMetrics inv = { .valid = false };
    ShRehearsalMetrics a = { .index = 0, .leaks = 2, .boss = 0.0, .gain = 10.0, .killed = 20, .score = sh_rehearsal_score(2, 20, 0), .valid = true };
    ShRehearsalMetrics b = { .index = 1, .leaks = 1, .boss = 0.0, .gain = 5.0,  .killed = 10, .score = sh_rehearsal_score(1, 10, 1), .valid = true };

    CHECK(!sh_rehearsal_beats(&inv, &a, false), "invalid never beats valid");
    CHECK(sh_rehearsal_beats(&a, &inv, false), "valid beats invalid");
    CHECK(sh_rehearsal_beats(&b, &a, false), "fewer leaks wins on non-boss");
    CHECK(!sh_rehearsal_beats(&a, &b, false), "more leaks loses on non-boss");

    /* Tie on leaks -> higher boss -> higher gain -> higher score */
    ShRehearsalMetrics c1 = { .index = 0, .leaks = 1, .boss = 50.0, .gain = 10.0, .killed = 10, .score = sh_rehearsal_score(1, 10, 0), .valid = true };
    ShRehearsalMetrics c2 = { .index = 1, .leaks = 1, .boss = 50.0, .gain = 12.0, .killed = 10, .score = sh_rehearsal_score(1, 10, 1), .valid = true };
    CHECK(sh_rehearsal_beats(&c2, &c1, false), "higher gain wins tie on leaks & boss");
    c2.gain = 10.0;
    CHECK(!sh_rehearsal_beats(&c2, &c1, false), "earlier index wins via -0.01 score tie-break");
    CHECK(sh_rehearsal_beats(&c1, &c2, false), "index 0 beats index 1 on exact tie");

    /* Boss field 150-leak penalty formula: val = boss * max(0, 1 - leaks / 150) */
    /* b1: boss=1000, leaks=0   => val = 1000.0
     * b2: boss=1500, leaks=30  => val = 1500 * (1 - 30/150) = 1500 * 0.8 = 1200.0 (wins!)
     * b3: boss=5000, leaks=160 => val = 5000 * max(0, -10/150) = 0.0 (loses!) */
    ShRehearsalMetrics b1 = { .index = 0, .leaks = 0,   .boss = 1000.0, .gain = 0.0, .killed = 10, .score = sh_rehearsal_score(0, 10, 0), .valid = true };
    ShRehearsalMetrics b2 = { .index = 1, .leaks = 30,  .boss = 1500.0, .gain = 0.0, .killed = 5,  .score = sh_rehearsal_score(30, 5, 1), .valid = true };
    ShRehearsalMetrics b3 = { .index = 2, .leaks = 160, .boss = 5000.0, .gain = 0.0, .killed = 5,  .score = sh_rehearsal_score(160, 5, 2), .valid = true };
    CHECK(sh_rehearsal_beats(&b2, &b1, true), "boss field: 1500*(1-30/150)=1200 beats 1000");
    CHECK(!sh_rehearsal_beats(&b3, &b1, true), "boss field: leaks>=150 clamps multiplier to 0");

    /* Boss field 1e-6 tie fallthrough:
     * t1: boss=1000, leaks=0  => val = 1000.0
     * t2: boss=1250, leaks=30 => val = 1250 * 0.8 = 1000.0 (diff == 0 <= 1e-6 => fallthrough to leaks!) */
    ShRehearsalMetrics t1 = { .index = 1, .leaks = 0,  .boss = 1000.0, .gain = 0.0, .killed = 10, .score = sh_rehearsal_score(0, 10, 1), .valid = true };
    ShRehearsalMetrics t2 = { .index = 0, .leaks = 30, .boss = 1250.0, .gain = 0.0, .killed = 20, .score = sh_rehearsal_score(30, 20, 0), .valid = true };
    CHECK(sh_rehearsal_beats(&t1, &t2, true), "boss field 1e-6 tie falls through to fewer leaks");
    CHECK(!sh_rehearsal_beats(&t2, &t1, true), "boss field 1e-6 tie: more leaks loses");
}

/* =========================================================================
 * 5. Full Battle Rehearsal Integration Tests (Pruning, Boss, Adaptive, Pool)
 * ========================================================================= */

static ShWaveTemplate *make_test_wave(int n_enemies, bool include_boss) {
    ShAttackProfile ep = { .dmg_type = SH_DMG_PHYS, .max_targets = 1, .multi_hit = 1, .dmg_mul = 1.0, .splash_mul = 1.0, .elem_id = -1 };
    int total = n_enemies + (include_boss ? 1 : 0);
    ShSpawnEntry *entries = (ShSpawnEntry *)calloc((size_t)total, sizeof(ShSpawnEntry));
    for (int i = 0; i < n_enemies; i++) {
        ShSpawnEntry *se = &entries[i];
        se->time = 0.2 + i * 0.45;
        se->player_idx = 0;
        se->x = 10.0;
        se->y = 9.0 + (i % 2);
        se->motion = SH_MOTION_GROUND;
        se->precounted = true;
        se->block_weight = 1;
        se->lpr = 1;
        se->base = (ShUnitBase){ .max_hp = 1400, .atk = 100, .def = 60, .res = 0, .aspd = 100, .bat = 1.5, .move_speed = 1.1, .mass_level = 1 };
        se->profile = ep;
        se->route.allow_diagonal = true;
        se->route.leg_count = 1;
        se->route.legs[0] = (ShRouteLeg){ .type = SH_LEG_MOVE, .r = 9, .c = 2 };
    }
    if (include_boss) {
        ShSpawnEntry *be = &entries[n_enemies];
        be->time = 0.5;
        be->player_idx = 0;
        be->x = 10.0;
        be->y = 9.0;
        be->motion = SH_MOTION_GROUND;
        be->is_boss = true;
        be->precounted = true;
        be->block_weight = 1;
        be->lpr = 2;
        be->base = (ShUnitBase){ .max_hp = 50000, .atk = 120, .def = 100, .res = 10, .aspd = 100, .bat = 1.8, .move_speed = 0.7, .mass_level = 3, .rank = SH_RANK_BOSS };
        be->profile = ep;
        be->route.allow_diagonal = true;
        be->route.leg_count = 1;
        be->route.legs[0] = (ShRouteLeg){ .type = SH_LEG_MOVE, .r = 9, .c = 2 };
    }
    ShWaveTemplate *wt = sh_wave_template_create(entries, total);
    free(entries);
    return wt;
}

static ShBattle *make_test_battle(const ShGrid *grid, const ShWaveTemplate *wave, ShBattleKind kind) {
    ShBattleConfig cfg;
    sh_battle_config_default(&cfg);
    cfg.seed = 42u;
    cfg.kind = (uint8_t)kind;
    cfg.time_limit = 60.0;
    if (kind == SH_BATTLE_BOSS || kind == SH_BATTLE_HIDDEN) {
        cfg.has_shared_boss = true;
        cfg.shared_boss_hp = 50000.0;
        cfg.shared_boss_max_hp = 50000.0;
    }
    ShBattle *b = sh_battle_create(&cfg);
    sh_battle_reserve(b, 64, 8, 24, 0);
    sh_battle_attach_shared_grid(b, grid);
    sh_battle_attach_shared_wave(b, wave);
    int32_t p0 = sh_battle_add_player(b, 0, 0, false, true);

    ShUnitBase gb = { .max_hp = 6000, .atk = 520, .def = 300, .res = 10, .aspd = 100, .bat = 0.9, .block_cnt = 3, .cost = 10, .respawn_time = 15 };
    ShAttackProfile gp = { .dmg_type = SH_DMG_PHYS, .max_targets = 1, .multi_hit = 1, .dmg_mul = 1.0, .splash_mul = 1.0, .elem_id = -1 };
    int32_t gr[] = { 0, 0, 0, 1 };

    ShUnitBase sb = { .max_hp = 2000, .atk = 480, .def = 100, .res = 0, .aspd = 100, .bat = 0.85, .block_cnt = 1, .cost = 10, .respawn_time = 15 };
    ShAttackProfile sp = { .dmg_type = SH_DMG_PHYS, .ranged = true, .can_hit_fly = true, .max_targets = 1, .multi_hit = 1, .dmg_mul = 1.0, .splash_mul = 1.0, .projectile_speed = 14.0, .elem_id = -1 };
    int32_t sr[] = { 0,0, 0,1, 0,2, 0,3, 1,1, 1,2, -1,1, -1,2 };

    sh_battle_add_ally(b, p0, SH_KIND_OP, 9, 5, SH_DIR_RIGHT, true, &gb, &gp, NULL, gr, 2);
    sh_battle_add_ally(b, p0, SH_KIND_OP, 10, 5, SH_DIR_RIGHT, true, &gb, &gp, NULL, gr, 2);
    sh_battle_add_ally(b, p0, SH_KIND_OP, 9, 4, SH_DIR_RIGHT, true, &sb, &sp, NULL, sr, 8);
    sh_battle_add_ally(b, p0, SH_KIND_OP, 10, 4, SH_DIR_RIGHT, true, &sb, &sp, NULL, sr, 8);
    return b;
}

static void test_rehearsal_integration(void) {
    ShGrid grid;
    sh_grid_init(&grid, (ShRect){ 9, 12, 0, 10 });
    sh_grid_load_default_rows(&grid, TEST_ROWS, SH_ROWS);
    sh_grid_prewarm(&grid);

    ShWaveTemplate *wave = make_test_wave(14, false);
    ShWaveTemplate *boss_wave = make_test_wave(10, true);

    /* Strong placement (clears 0 leaks) vs Weak placement (allies off-lane at row 12 facing LEFT => leaks!) */
    ShBotPlacement strong[4] = {
        { 0, 9, 5, SH_DIR_RIGHT },
        { 1, 10, 5, SH_DIR_RIGHT },
        { 2, 9, 4, SH_DIR_RIGHT },
        { 3, 10, 4, SH_DIR_RIGHT },
    };
    ShBotPlacement weak[4] = {
        { 0, 12, 3, SH_DIR_LEFT },
        { 1, 12, 4, SH_DIR_LEFT },
        { 2, 12, 5, SH_DIR_LEFT },
        { 3, 12, 6, SH_DIR_LEFT },
    };
    ShBotPlacement medium[4] = {
        { 0, 9, 5, SH_DIR_RIGHT },
        { 1, 12, 4, SH_DIR_LEFT },
        { 2, 9, 4, SH_DIR_RIGHT },
        { 3, 12, 6, SH_DIR_LEFT },
    };

    /* 5A: 64-tick early pruning on non-boss field */
    {
        ShBattle *b = make_test_battle(&grid, wave, SH_BATTLE_NORMAL);
        ShRehearsalCandidate cands[2] = {
            { .placements = strong, .placement_count = 4 },
            { .placements = weak,   .placement_count = 4 },
        };
        ShRehearsalConfig cfg;
        sh_rehearsal_config_default(&cfg);
        cfg.seed = 100u;
        cfg.zero_complete = false; /* keep running candidate 1 so we observe pruning */
        cfg.adaptive = false;
        cfg.enable_prune = true;

        ShRehearsalResult res_pruned, res_unpruned;
        sh_rehearsal_run_serial(b, &cfg, cands, 2, &res_pruned);

        cfg.enable_prune = false;
        sh_rehearsal_run_serial(b, &cfg, cands, 2, &res_unpruned);

        CHECK(res_pruned.winner_index == 0, "pruned run selects strong candidate 0");
        CHECK(res_pruned.metrics[0].leaks == 0 && res_pruned.metrics[0].cleared, "strong candidate clears with 0 leaks");
        CHECK(res_pruned.pruned[1] == true && res_pruned.pruned_count == 1, "weak candidate pruned on non-boss");
        CHECK((res_pruned.ticks[1] & 63) == 0, "pruning occurred on exact 64-tick boundary");
        CHECK(res_pruned.ticks[1] < res_unpruned.ticks[1], "pruned run executed strictly fewer ticks");
        CHECK(res_unpruned.pruned[1] == false && res_unpruned.metrics[1].leaks > 0, "unpruned weak candidate leaks");
        sh_battle_destroy(b);
    }

    /* 5B: Never prune on boss/hidden fields */
    {
        ShBattle *b = make_test_battle(&grid, boss_wave, SH_BATTLE_BOSS);
        ShRehearsalCandidate cands[2] = {
            { .placements = strong, .placement_count = 4 },
            { .placements = weak,   .placement_count = 4 },
        };
        ShRehearsalConfig cfg;
        sh_rehearsal_config_default(&cfg);
        cfg.seed = 200u;
        cfg.enable_prune = true;
        cfg.zero_complete = true;
        cfg.adaptive = false;

        ShRehearsalResult res_boss;
        sh_rehearsal_run_serial(b, &cfg, cands, 2, &res_boss);

        CHECK(res_boss.evaluated == 2, "boss field evaluates all candidates (no zero_complete early stop)");
        CHECK(res_boss.pruned[0] == false && res_boss.pruned[1] == false && res_boss.pruned_count == 0,
              "boss field never prunes");
        CHECK(res_boss.metrics[0].boss > 0.0, "boss field records positive boss damage");
        CHECK(res_boss.winner_index == 0, "boss field picks candidate with higher boss damage");
        CHECK(res_boss.stop_reason == SH_STOP_DONE, "boss field ends with SH_STOP_DONE");

        /* Also verify SH_BATTLE_HIDDEN never prunes + boss batch_pool parity */
        ShBattle *bh = make_test_battle(&grid, boss_wave, SH_BATTLE_HIDDEN);
        ShRehearsalResult res_hid;
        sh_rehearsal_run_serial(bh, &cfg, cands, 2, &res_hid);
        CHECK(res_hid.pruned_count == 0 && res_hid.evaluated == 2, "hidden boss field never prunes");

        ShBattlePool *bpool = sh_pool_create(2);
        ShBattle *bwbs[2] = { b, make_test_battle(&grid, boss_wave, SH_BATTLE_BOSS) };
        ShRehearsalResult res_boss_par;
        sh_rehearsal_run_batch_pool(bpool, bwbs, 2, &cfg, cands, 2, &res_boss_par);
        CHECK(res_boss_par.winner_index == res_boss.winner_index &&
              fabs(res_boss_par.best.boss - res_boss.best.boss) < 1e-9 &&
              res_boss_par.pruned_count == 0,
              "boss field serial & 2T batch_pool produce identical winner & boss dmg");
        sh_battle_destroy(bwbs[1]);
        sh_pool_destroy(bpool);
        sh_battle_destroy(bh);
        sh_battle_destroy(b);
    }

    /* 5C: Adaptive zero_complete early stop & tick_budget stop */
    {
        ShBattle *b = make_test_battle(&grid, wave, SH_BATTLE_NORMAL);
        ShRehearsalCandidate cands[5] = {
            { .placements = weak,   .placement_count = 4 },
            { .placements = strong, .placement_count = 4 },
            { .placements = medium, .placement_count = 4 },
            { .placements = weak,   .placement_count = 4 },
            { .placements = weak,   .placement_count = 4 },
        };
        ShRehearsalConfig cfg;
        sh_rehearsal_config_default(&cfg);
        cfg.seed = 300u;
        cfg.zero_complete = true;
        cfg.adaptive = true;

        ShRehearsalResult res_zero;
        sh_rehearsal_run_serial(b, &cfg, cands, 5, &res_zero);
        CHECK(res_zero.stop_reason == SH_STOP_ZERO, "zero_complete stops with SH_STOP_ZERO");
        CHECK(res_zero.evaluated == 2, "zero_complete stops immediately after candidate 1 clears 0 leaks");
        CHECK(res_zero.winner_index == 1, "zero_complete picks candidate 1");

        /* Tick budget stop after stage=3 when no 0-leak candidate */
        ShRehearsalCandidate budget_cands[6] = {
            { .placements = weak,   .placement_count = 4 },
            { .placements = medium, .placement_count = 4 },
            { .placements = weak,   .placement_count = 4 },
            { .placements = weak,   .placement_count = 4 },
            { .placements = weak,   .placement_count = 4 },
            { .placements = weak,   .placement_count = 4 },
        };
        cfg.zero_complete = false;
        cfg.stage = 3;
        cfg.tick_budget = 100; /* guaranteed exceeded after 3 candidates */
        ShRehearsalResult res_budget;
        sh_rehearsal_run_serial(b, &cfg, budget_cands, 6, &res_budget);
        CHECK(res_budget.stop_reason == SH_STOP_BUDGET, "tick_budget stops with SH_STOP_BUDGET");
        CHECK(res_budget.evaluated == 3, "stage=3 guarantees 3 candidates evaluated before budget cutoff");
        sh_battle_destroy(b);
    }

    /* 5D: Identical winner between serial & multi-threaded batch pool + bots pool */
    {
        ShBattlePool *pool = sh_pool_create(4);
        ShBattle *wbs[4];
        for (int t = 0; t < 4; t++) wbs[t] = make_test_battle(&grid, wave, SH_BATTLE_NORMAL);

        ShRehearsalCandidate cands[6] = {
            { .placements = weak,   .placement_count = 4 },
            { .placements = medium, .placement_count = 4 },
            { .placements = weak,   .placement_count = 4 },
            { .placements = strong, .placement_count = 4 },
            { .placements = medium, .placement_count = 4 },
            { .placements = strong, .placement_count = 4 },
        };
        ShRehearsalConfig cfg;
        sh_rehearsal_config_default(&cfg);
        cfg.seed = 400u;
        cfg.enable_prune = true;
        cfg.zero_complete = true;
        cfg.adaptive = false;

        ShRehearsalResult r_ser, r_par;
        sh_rehearsal_run_serial(wbs[0], &cfg, cands, 6, &r_ser);
        sh_rehearsal_run_batch_pool(pool, wbs, 4, &cfg, cands, 6, &r_par);

        CHECK(r_ser.winner_index == r_par.winner_index && r_par.winner_index == 3,
              "serial & 4T batch_pool produce identical winner_index=3");
        CHECK(r_ser.best.leaks == r_par.best.leaks &&
              r_ser.best.killed == r_par.best.killed &&
              fabs(r_ser.best.score - r_par.best.score) < 1e-12,
              "serial & 4T batch_pool produce bit-identical best metrics");
        CHECK(r_ser.stop_reason == r_par.stop_reason && r_par.stop_reason == SH_STOP_ZERO,
              "serial & 4T batch_pool produce identical stop_reason");

        /* Multi-bot pool: 32 bots x 6 cands, 1T vs 4T bit-exact */
        ShBotRehearsalJob jobs[32];
        ShRehearsalResult out_1t[32], out_4t[32];
        for (int j = 0; j < 32; j++) {
            memset(&jobs[j], 0, sizeof(jobs[j]));
            jobs[j].cfg = cfg;
            jobs[j].cfg.seed = 1000u + (uint32_t)j;
            jobs[j].cfg.zero_complete = (j % 2 == 0);
            jobs[j].cands = cands;
            jobs[j].cand_count = 6;
        }
        sh_rehearsal_run_bots_pool(NULL, jobs, 32, wbs, 1, out_1t);
        sh_rehearsal_run_bots_pool(pool, jobs, 32, wbs, 4, out_4t);

        int mismatches = 0;
        for (int j = 0; j < 32; j++) {
            if (out_1t[j].winner_index != out_4t[j].winner_index ||
                out_1t[j].best.leaks != out_4t[j].best.leaks ||
                out_1t[j].best.killed != out_4t[j].best.killed ||
                out_1t[j].evaluated != out_4t[j].evaluated ||
                out_1t[j].pruned_count != out_4t[j].pruned_count ||
                out_1t[j].total_ticks != out_4t[j].total_ticks ||
                out_1t[j].stop_reason != out_4t[j].stop_reason) {
                mismatches++;
            }
        }
        CHECK(mismatches == 0, "1T vs 4T sh_rehearsal_run_bots_pool bit-exact across 32 bots");

        /* Also verify ShBotPlan candidate mode + worker_battles==NULL convenience fallback */
        ShBotPlan p_strong, p_weak;
        memset(&p_strong, 0, sizeof(p_strong));
        memset(&p_weak, 0, sizeof(p_weak));
        p_strong.count = 4;
        p_weak.count = 4;
        for (int k = 0; k < 4; k++) {
            p_strong.entries[k] = (ShBotPlanEntry){ strong[k].ally_idx, (int16_t)sh_tile_key(strong[k].board_r, strong[k].board_c), strong[k].dir };
            p_weak.entries[k]   = (ShBotPlanEntry){ weak[k].ally_idx,   (int16_t)sh_tile_key(weak[k].board_r,   weak[k].board_c),   weak[k].dir };
        }
        ShRehearsalCandidate plan_cands[2] = {
            { .plan = &p_weak },
            { .plan = &p_strong },
        };
        ShRehearsalResult r_plan;
        sh_rehearsal_run_serial(wbs[0], &cfg, plan_cands, 2, &r_plan);
        CHECK(r_plan.winner_index == 1 && r_plan.best.leaks == 0 && r_plan.stop_reason == SH_STOP_ZERO,
              "ShBotPlan candidate mode drives ShBattle directly");

        for (int t = 0; t < 4; t++) sh_battle_destroy(wbs[t]);
        sh_pool_destroy(pool);
    }

    sh_wave_template_destroy(wave);
    sh_wave_template_destroy(boss_wave);
    sh_grid_free(&grid);
}

int main(void) {
    test_formation_relations();
    test_preserves_and_better();
    test_refine_and_dedup();
    test_rehearsal_beats();
    test_rehearsal_integration();

    printf("[test_bot] %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
