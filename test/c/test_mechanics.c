/* test/c/test_mechanics.c — Pure C23 unit tests for Displacement, Fear/Attract,
 * Portal Teleport Pickup, 6 Stage Terrains & Destructible Crates */

#include "stronghold/sh_mechanics.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_tests_passed = 0;

#define RUN_TEST(fn) do { fn(); g_tests_passed++; printf("  [PASS] %s\n", #fn); } while (0)
#define NEAR(a, b, eps) (fabs((a) - (b)) <= (eps))

static ShBattle *make_open_battle(uint32_t seed, ShRect rect) {
    ShBattleConfig cfg;
    sh_battle_config_default(&cfg);
    cfg.seed = seed;
    cfg.rect = rect;
    cfg.time_limit = 120.0;
    cfg.auto_finish = false;

    ShBattle *b = sh_battle_create(&cfg);
    assert(b != NULL);
    ShGrid *g = sh_battle_grid_mut(b);
    assert(g != NULL);
    sh_grid_init(g, rect);
    ShTile road = { SH_HEIGHT_LOW, SH_BUILD_ALL, SH_PASS_ALL, SH_TERRAIN_NONE, SH_SPECIAL_NONE, 'r' };
    for (int32_t r = rect.r0; r <= rect.r1; r++) {
        for (int32_t c = rect.c0; c <= rect.c1; c++) {
            sh_grid_set_tile(g, r, c, road);
        }
    }
    sh_grid_finalize_tiles(g);
    sh_battle_add_player(b, 0, 0, false, true);
    return b;
}

static int32_t spawn_test_enemy(ShBattle *b, double x, double y, double mass, double speed,
                                double hp, uint32_t immunities, ShMotion motion,
                                int32_t goal_r, int32_t goal_c) {
    ShSpawnEntry sp;
    memset(&sp, 0, sizeof(sp));
    sp.time = 0.0;
    sp.player_idx = 0;
    sp.x = x;
    sp.y = y;
    sp.motion = (uint8_t)motion;
    sp.precounted = true;
    sp.block_weight = 1;
    sp.lpr = 1;
    sp.base.max_hp = hp;
    sp.base.atk = 100.0;
    sp.base.def = 0.0;
    sp.base.res = 0.0;
    sp.base.aspd = 100.0;
    sp.base.bat = 1.0;
    sp.base.move_speed = speed;
    sp.base.mass_level = mass;
    sp.base.immunities = immunities;
    sp.base.melee_apply = true;
    sp.profile.dmg_type = SH_DMG_PHYS;
    sp.profile.max_targets = 1;
    sp.profile.multi_hit = 1;
    sp.profile.dmg_mul = 1.0;
    sp.profile.splash_mul = 1.0;
    sp.profile.elem_id = -1;
    sp.route.allow_diagonal = true;
    sp.route.leg_count = 1;
    sp.route.legs[0] = (ShRouteLeg){ .type = SH_LEG_MOVE, .r = (int16_t)goal_r, .c = (int16_t)goal_c };

    sh_battle_add_spawn(b, &sp);
    if (!b->started) sh_battle_start(b);
    int32_t before = b->enemy_count;
    sh_battle_step(b);
    assert(b->enemy_count == before + 1);
    return b->enemy_slots[b->enemy_count - 1];
}

/* =========================================================================
 * 1. Displacement Tests
 * ========================================================================= */

static void test_displacement_tables_and_force_level(void) {
    /* forceLevel = round(strength - mass) */
    assert(sh_force_level(1, 0.0) == 1);
    assert(sh_force_level(1, 1.0) == 0);
    assert(sh_force_level(1, 2.0) == -1);
    assert(sh_force_level(1, 3.0) == -2);
    assert(sh_force_level(1, 4.0) == -3);
    assert(sh_force_level(3, 0.0) == 3);
    assert(sh_force_level(5, 1.0) == 4);
    assert(sh_force_level(2, 1.5) == 1); /* JS Math.round(0.5) == 1 */
    assert(sh_force_level(1, 1.5) == 0); /* JS Math.round(-0.5) == 0 */

    /* PUSH_TILES (projectile column) */
    assert(sh_push_tiles(-4, false) == 0.0);
    assert(sh_push_tiles(-3, false) == 0.0);
    assert(sh_push_tiles(-2, false) == 0.12);
    assert(sh_push_tiles(-1, false) == 0.44);
    assert(sh_push_tiles(0,  false) == 1.7);
    assert(sh_push_tiles(1,  false) == 2.14);
    assert(sh_push_tiles(2,  false) == 2.96);
    assert(sh_push_tiles(3,  false) == 3.53);
    assert(sh_push_tiles(5,  false) == 3.53);

    /* PUSH_TILES_EFFECT (effect column) */
    assert(sh_push_tiles(-3, true) == 0.0);
    assert(sh_push_tiles(-2, true) == 0.085);
    assert(sh_push_tiles(-1, true) == 0.374);
    assert(sh_push_tiles(0,  true) == 1.562);
    assert(sh_push_tiles(1,  true) == 1.987);
    assert(sh_push_tiles(2,  true) == 2.773);
    assert(sh_push_tiles(3,  true) == 3.331);
    assert(sh_push_tiles(6,  true) == 3.331);

    /* Unbalance tables */
    assert(sh_push_unbalance(-3) == 0.0);
    assert(sh_push_unbalance(-2) == 0.2);
    assert(sh_push_unbalance(-1) == 0.4);
    assert(sh_push_unbalance(0)  == 0.8);
    assert(sh_push_unbalance(1)  == 0.9);
    assert(NEAR(sh_push_unbalance(2), 32.0 / 30.0, 1e-12));
    assert(NEAR(sh_push_unbalance(3), 35.0 / 30.0, 1e-12));
    assert(sh_pull_unbalance(-3) == 0.0);
    assert(sh_pull_unbalance(-2) == 0.5);
    assert(sh_pull_unbalance(-1) == 1.0);
    assert(sh_pull_unbalance(2)  == 1.0);
}

static void test_displacement_directional_penalties_and_flags(void) {
    ShBattle *b = make_open_battle(101u, (ShRect){ 0, 8, 0, 14 });
    ShUnitBase ab = { .max_hp = 2000, .atk = 100, .aspd = 100, .bat = 1.0, .block_cnt = 1 };
    ShAttackProfile ap = { .no_attack = true, .dmg_type = SH_DMG_PHYS, .max_targets = 1, .multi_hit = 1, .dmg_mul = 1.0, .splash_mul = 1.0, .elem_id = -1 };
    int32_t ally = sh_battle_add_ally(b, 0, SH_KIND_OP, 4, 4, SH_DIR_RIGHT, true, &ab, &ap, NULL, NULL, 0);
    sh_battle_start(b);

    /* Case A: On-axis directional push (0 deg, dist 1.0 >= 0.25): strength 1, mass 1 => level 0 => 1.7 tiles */
    int32_t e1 = spawn_test_enemy(b, 5.0, 4.0, 1.0, 0.0, 1000.0, 0u, SH_MOTION_GROUND, 4, 0);
    b->units[e1].x = 5.0; b->units[e1].y = 4.0;
    double m1 = sh_push_unit(b, ally, e1, 1, true, false);
    assert(NEAR(m1, 1.7, 1e-9));
    assert(NEAR(b->units[e1].x, 6.7, 1e-9));
    assert(NEAR(b->units[e1].y, 4.0, 1e-9));
    assert(NEAR(b->units[e1].unbalance_until - b->time, 0.8, 1e-9));

    /* Case B: Effect push (PUSH_TILES_EFFECT): level 0 => 1.562 tiles, unbalance still 0.8s */
    b->units[e1].x = 5.0; b->units[e1].y = 4.0; b->units[e1].unbalance_until = 0.0;
    double m1e = sh_push_unit(b, ally, e1, 1, true, true);
    assert(NEAR(m1e, 1.562, 1e-9));
    assert(NEAR(b->units[e1].x, 6.562, 1e-9));
    assert(NEAR(b->units[e1].unbalance_until - b->time, 0.8, 1e-9));

    /* Case C: >45 deg off dir (directly above ally at (4, 6), dir RIGHT): level -= 2 & becomes radial UP! */
    b->units[e1].x = 4.0; b->units[e1].y = 6.0; b->units[e1].unbalance_until = 0.0;
    double m2 = sh_push_unit(b, ally, e1, 2, true, false); /* base level = 2-1 = 1, penalty => -1 => 0.44 */
    assert(NEAR(m2, 0.44, 1e-9));
    assert(NEAR(b->units[e1].x, 4.0, 1e-9));
    assert(NEAR(b->units[e1].y, 6.44, 1e-9));
    assert(NEAR(b->units[e1].unbalance_until - b->time, 0.4, 1e-9));

    /* Case D: <0.25 tile from ally (at x=4.1, y=4.0): level -= 2 even on-axis */
    b->units[e1].x = 4.1; b->units[e1].y = 4.0; b->units[e1].unbalance_until = 0.0;
    double m3 = sh_push_unit(b, ally, e1, 2, true, false); /* level 1 -> -1 => 0.44 */
    assert(NEAR(m3, 0.44, 1e-9));
    assert(NEAR(b->units[e1].x, 4.54, 1e-9));

    /* Case E: fixed = true waives BOTH <0.25 and >45 deg penalties */
    b->units[e1].x = 4.0; b->units[e1].y = 4.1; b->units[e1].unbalance_until = 0.0;
    ShDisplaceOpts opt;
    memset(&opt, 0, sizeof(opt));
    opt.mode = SH_DISPLACE_PUSH;
    opt.strength = 2;
    opt.has_dir = true; opt.dir_x = 1.0; opt.dir_y = 0.0;
    opt.fixed = true;
    double m4 = sh_displace_unit(b, ally, e1, &opt); /* full level 1 => 2.14 along +X */
    assert(NEAR(m4, 2.14, 1e-9));
    assert(NEAR(b->units[e1].x, 6.14, 1e-9));
    assert(NEAR(b->units[e1].y, 4.1, 1e-9));

    /* Case F: fixed_angle = true waives >45 deg (at d=1.0), keeps <0.25 penalty */
    b->units[e1].x = 4.0; b->units[e1].y = 5.0; b->units[e1].unbalance_until = 0.0;
    opt.fixed = false; opt.fixed_angle = true;
    double m5 = sh_displace_unit(b, ally, e1, &opt); /* level 1 => 2.14 along +X */
    assert(NEAR(m5, 2.14, 1e-9));
    assert(NEAR(b->units[e1].x, 6.14, 1e-9));

    b->units[e1].x = 4.1; b->units[e1].y = 4.0; b->units[e1].unbalance_until = 0.0;
    double m6 = sh_displace_unit(b, ally, e1, &opt); /* d=0.1 < 0.25 => level -1 => 0.44 */
    assert(NEAR(m6, 0.44, 1e-9));

    /* Case G: inward radial push stops at SH_PULL_STOP_RADIUS (0.6708) */
    b->units[e1].x = 6.0; b->units[e1].y = 4.0; b->units[e1].unbalance_until = 0.0;
    memset(&opt, 0, sizeof(opt));
    opt.mode = SH_DISPLACE_PUSH;
    opt.strength = 3; /* level 2 => 2.96, capped to 2.0 - 0.6708 = 1.3292 */
    opt.inward = true;
    double m7 = sh_displace_unit(b, ally, e1, &opt);
    assert(NEAR(m7, 2.0 - SH_PULL_STOP_RADIUS, 1e-9));
    assert(NEAR(b->units[e1].x, 4.0 + SH_PULL_STOP_RADIUS, 1e-9));

    sh_battle_destroy(b);
}

static void test_displacement_wall_stop_unblock_and_immunities(void) {
    ShBattle *b = make_open_battle(102u, (ShRect){ 0, 6, 0, 10 });
    /* Place solid high wall '#' at (3, 7) */
    ShTile wall = { SH_HEIGHT_HIGH, SH_BUILD_NONE, SH_PASS_FLY, SH_TERRAIN_NONE, SH_SPECIAL_NONE, '#' };
    sh_grid_set_tile(sh_battle_grid_mut(b), 3, 7, wall);
    sh_grid_finalize_tiles(sh_battle_grid_mut(b));

    ShUnitBase ab = { .max_hp = 5000, .atk = 0, .aspd = 100, .bat = 1.0, .block_cnt = 2 };
    ShAttackProfile ap = { .no_attack = true, .dmg_type = SH_DMG_PHYS, .max_targets = 1, .multi_hit = 1, .dmg_mul = 1.0, .splash_mul = 1.0, .elem_id = -1 };
    int32_t ally = sh_battle_add_ally(b, 0, SH_KIND_OP, 3, 4, SH_DIR_RIGHT, true, &ab, &ap, NULL, NULL, 0);
    sh_battle_start(b);

    /* Enemy blocked by ally at (3, 4.4), pushed +X toward wall at (3, 7) */
    int32_t e = spawn_test_enemy(b, 4.4, 3.0, 0.0, 1.0, 1000.0, 0u, SH_MOTION_GROUND, 3, 0);
    sh_battle_step(b);
    assert(b->units[e].blocked_by == ally);
    assert(b->units[ally].blocking_count == 1);
    b->units[e].swing_active = true;
    b->units[e].atk_stand_until = b->time + 5.0;
    b->routes[b->units[e].route_idx].plan_valid = true;
    b->units[e].fast_walk_ready = true;

    /* Strength 3, mass 0 => level 3 => 3.53 tiles, but wall at c=7 blocks at nx >= 6.5 (round(6.5)=7) */
    double moved = sh_push_unit(b, ally, e, 3, true, false);
    assert(moved > 1.9 && moved < 2.2);
    assert(sh_js_round_i32(b->units[e].x) == 6);
    assert(b->units[e].blocked_by == -1);
    assert(b->units[ally].blocking_count == 0);
    assert(b->units[ally].block_used == 0);
    assert(b->units[e].swing_active == false);
    assert(b->units[e].atk_stand_until == -INFINITY);
    assert(b->routes[b->units[e].route_idx].plan_valid == false);
    assert(b->units[e].fast_walk_ready == false);
    assert(NEAR(b->units[e].unbalance_until - b->time, 35.0 / 30.0, 1e-9));

    /* Verify enemy holds position during unbalance over real sh_battle_step ticks, then resumes */
    double x_after_push = b->units[e].x;
    for (int i = 0; i < 15; i++) sh_battle_step(b);
    assert(NEAR(b->units[e].x, x_after_push, 1e-9));
    for (int i = 0; i < 40; i++) sh_battle_step(b);
    assert(b->units[e].x < x_after_push - 0.1); /* resumed walking toward goal (3, 0) */

    /* Wall stop at step 0 => 0 movement, 0.1s unbalance floor! */
    b->units[e].x = 6.45; b->units[e].y = 3.0; b->units[e].unbalance_until = 0.0;
    double m_wall0 = sh_push_unit(b, ally, e, 3, true, false);
    assert(m_wall0 == 0.0);
    assert(NEAR(b->units[e].unbalance_until - b->time, SH_UNBALANCE_MIN, 1e-9));

    /* Static body: 0 movement, 0.1s floor on push, 1.0s on pull */
    int32_t es = spawn_test_enemy(b, 5.0, 3.0, 1.0, 0.0, 1000.0, SH_IMMUNE_STATIC_BODY, SH_MOTION_GROUND, 3, 0);
    b->units[es].x = 5.0; b->units[es].y = 3.0; b->units[es].unbalance_until = 0.0;
    assert(sh_push_unit(b, ally, es, 2, true, false) == 0.0);
    assert(NEAR(b->units[es].unbalance_until - b->time, SH_UNBALANCE_MIN, 1e-9));
    b->units[es].unbalance_until = 0.0;
    assert(sh_pull_unit(b, ally, es, 2, 4.0, 3.0) == 0.0);
    assert(NEAR(b->units[es].unbalance_until - b->time, 1.0, 1e-9));

    /* Immunities: SH_IMMUNE_PUSH blocks push (allows pull), SH_IMMUNE_PULL blocks pull, SH_IMMUNE_DISPLACE & UNSTOPPABLE block both */
    int32_t ep = spawn_test_enemy(b, 5.0, 2.0, 0.0, 0.0, 1000.0, SH_IMMUNE_PUSH, SH_MOTION_GROUND, 2, 0);
    b->units[ep].x = 5.0; b->units[ep].y = 2.0;
    assert(sh_push_unit(b, ally, ep, 3, false, false) == 0.0);
    assert(sh_pull_unit(b, ally, ep, 3, 2.0, 2.0) > 1.0);

    int32_t eq = spawn_test_enemy(b, 5.0, 2.0, 0.0, 0.0, 1000.0, SH_IMMUNE_PULL, SH_MOTION_GROUND, 2, 0);
    b->units[eq].x = 5.0; b->units[eq].y = 2.0;
    assert(sh_pull_unit(b, ally, eq, 3, 2.0, 2.0) == 0.0);
    assert(sh_push_unit(b, ally, eq, 3, false, false) > 1.0);

    int32_t ed = spawn_test_enemy(b, 5.0, 2.0, 0.0, 0.0, 1000.0, SH_IMMUNE_DISPLACE, SH_MOTION_GROUND, 2, 0);
    b->units[ed].x = 5.0; b->units[ed].y = 2.0;
    assert(sh_push_unit(b, ally, ed, 5, false, false) == 0.0);
    assert(sh_pull_unit(b, ally, ed, 5, 2.0, 2.0) == 0.0);

    /* SH_FLAG_UNSTOPPABLE buff blocks displacement */
    int32_t eu = spawn_test_enemy(b, 5.0, 2.0, 0.0, 0.0, 1000.0, 0u, SH_MOTION_GROUND, 2, 0);
    b->units[eu].x = 5.0; b->units[eu].y = 2.0;
    ShBuff ubuff;
    memset(&ubuff, 0, sizeof(ubuff));
    ubuff.key_hash = sh_key_hash("unstoppable");
    ubuff.duration = INFINITY;
    ubuff.flags = SH_FLAG_UNSTOPPABLE;
    sh_unit_add_buff(b, &b->units[eu], &ubuff);
    assert(sh_push_unit(b, ally, eu, 5, false, false) == 0.0);

    /* Pull to front: stops at SH_PULL_STOP_RADIUS around ally, and skips if already blocked by ally */
    int32_t epf = spawn_test_enemy(b, 6.0, 3.0, 1.0, 0.0, 1000.0, 0u, SH_MOTION_GROUND, 3, 0);
    b->units[epf].x = 6.0; b->units[epf].y = 3.0;
    double mp = sh_pull_to_front(b, ally, epf, 1); /* level 0 => pull to 4.5, stop at 4.0 + 0.6708 = 4.6708 */
    assert(NEAR(mp, 6.0 - (4.0 + SH_PULL_STOP_RADIUS), 1e-6));
    assert(NEAR(b->units[epf].x, 4.0 + SH_PULL_STOP_RADIUS, 1e-6));

    /* Enemy blocked by puller: pullToFront returns 0 and does NOT unblock */
    b->units[epf].x = 4.3; b->units[epf].y = 3.0; b->units[epf].unbalance_until = 0.0;
    b->units[epf].move_hold_until = 0.0; b->units[epf].last_block_gen = 0u;
    sh_battle_step(b);
    assert(b->units[epf].blocked_by == ally);
    assert(sh_pull_to_front(b, ally, epf, 3) == 0.0);
    assert(b->units[epf].blocked_by == ally);
    assert(b->units[epf].unbalance_until == 0.0);

    /* Weak pull (-1 => 35% of d0, -2 => 0.03 crawl) */
    b->units[epf].x = 6.0; b->units[epf].y = 2.0; b->units[epf].unbalance_until = 0.0;
    double mpw = sh_pull_unit(b, ally, epf, 0, 4.0, 2.0); /* level -1 => 0.35 * 2.0 = 0.7 */
    assert(NEAR(mpw, 0.7, 1e-9));
    assert(NEAR(b->units[epf].unbalance_until - b->time, 1.0, 1e-9));

    b->units[epf].x = 6.0; b->units[epf].y = 2.0; b->units[epf].unbalance_until = 0.0;
    double mpc = sh_pull_unit(b, ally, epf, -1, 4.0, 2.0); /* level -2 => 0.03 crawl, 0.5s unbalance */
    assert(NEAR(mpc, SH_PULL_CRAWL, 1e-9));
    assert(NEAR(b->units[epf].unbalance_until - b->time, 0.5, 1e-9));

    /* Flyer passes over high wall '#' */
    int32_t ef = spawn_test_enemy(b, 6.0, 3.0, 0.0, 0.0, 1000.0, 0u, SH_MOTION_FLY, 3, 0);
    b->units[ef].x = 6.0; b->units[ef].y = 3.0;
    double mfly = sh_push_unit(b, ally, ef, 1, true, false); /* level 1 => 2.14 straight across wall at c=7 */
    assert(NEAR(mfly, 2.14, 1e-9));
    assert(NEAR(b->units[ef].x, 8.14, 1e-9));

    sh_battle_destroy(b);
}

/* =========================================================================
 * 2. Fear & Attract Movement Tests
 * ========================================================================= */

static void test_fear_away_fan_bfs_and_movement(void) {
    ShBattle *b = make_open_battle(201u, (ShRect){ 0, 8, 0, 12 });
    /* Mark (4, 0) as END tile so reachableTiles must exclude it */
    ShTile endt = { SH_HEIGHT_LOW, SH_BUILD_NONE, SH_PASS_ALL, SH_TERRAIN_NONE, SH_SPECIAL_END, 'E' };
    sh_grid_set_tile(sh_battle_grid_mut(b), 4, 0, endt);
    sh_grid_finalize_tiles(sh_battle_grid_mut(b));

    int32_t e = spawn_test_enemy(b, 5.0, 4.0, 1.0, 2.0, 1000.0, 0u, SH_MOTION_GROUND, 4, 0);
    ShUnit *eu = &b->units[e];
    eu->x = 5.0; eu->y = 4.0;

    /* Stamp fear from source at (3.0, 4.0) -> away direction is +X (ux=1, uy=0) */
    ShFearState fs;
    sh_fear_state_init(&fs);
    sh_fear_stamp(b, eu, &fs, 3.0, 4.0, false);

    int16_t tiles[SH_FEAR_MAX_REACHABLE];
    int32_t tn = sh_fear_reachable_tiles(b, eu, &fs, tiles, SH_FEAR_MAX_REACHABLE);
    assert(tn > 0);
    for (int32_t i = 0; i < tn; i++) {
        int32_t r = tiles[i] / SH_COLS;
        int32_t c = tiles[i] % SH_COLS;
        /* Every tile must lie in the 90-deg +X fan: (c - 5) >= |r - 4| - 1e-9 and dist <= 10 */
        double vx = (double)c - 5.0, vy = (double)r - 4.0;
        double L = sh_hypot(vx, vy);
        assert(L <= SH_FEAR_RADIUS + 1e-9);
        if (L > 1e-9) assert(vx >= SH_SQRT1_2 * L - 1e-9);
        assert(sh_battle_grid_ro(b)->tiles[tiles[i]].special != SH_SPECIAL_END);
        if (i > 0) assert(tiles[i] > tiles[i - 1]); /* strictly row-major */
    }

    /* 5-step BFS check with obstacle wall */
    const ShGrid *g = sh_battle_grid_ro(b);
    assert(sh_fear_steps_between(g, SH_MOTION_GROUND, 4 * SH_COLS + 5, 4 * SH_COLS + 10, 5) == 5);
    assert(sh_fear_steps_between(g, SH_MOTION_GROUND, 4 * SH_COLS + 5, 4 * SH_COLS + 11, 5) == -1);
    sh_grid_set_obstacle(sh_battle_grid_mut(b), 4, 6, true, false);
    assert(sh_fear_steps_between(sh_battle_grid_ro(b), SH_MOTION_GROUND, 4 * SH_COLS + 5, 4 * SH_COLS + 6, 5) == -1);
    assert(sh_fear_steps_between(sh_battle_grid_ro(b), SH_MOTION_GROUND, 4 * SH_COLS + 5, 4 * SH_COLS + 7, 5) == 4); /* detour around (4,6) */

    /* Step fear movement: enemy flees into the +X fan and picks jittered checkpoints */
    for (int i = 0; i < 90; i++) {
        sh_fear_step(b, eu, &fs, SH_TICK);
    }
    assert(eu->x >= 4.75);
    assert(fs.has_target);

    /* Self-fear: empty reachable tiles -> flutters strictly inside own tile +-0.25 */
    eu->x = 5.0; eu->y = 4.0;
    sh_fear_stamp_unit(b, eu, &fs, eu);
    assert(fs.self_fear == true);
    assert(sh_fear_reachable_tiles(b, eu, &fs, tiles, SH_FEAR_MAX_REACHABLE) == 0);
    for (int i = 0; i < 60; i++) {
        sh_fear_step(b, eu, &fs, SH_TICK);
        assert(eu->x >= 4.75 - 1e-9 && eu->x <= 5.25 + 1e-9);
        assert(eu->y >= 3.75 - 1e-9 && eu->y <= 4.25 + 1e-9);
    }

    /* Ending fear clears state and invalidates route */
    sh_fear_end(b, eu, &fs);
    assert(!fs.active);
    assert(!b->routes[eu->route_idx].plan_valid);

    /* Determinism check: two seeded battles produce identical fear trajectories */
    ShBattle *ba = make_open_battle(777u, (ShRect){ 0, 8, 0, 12 });
    ShBattle *bb = make_open_battle(777u, (ShRect){ 0, 8, 0, 12 });
    int32_t ea = spawn_test_enemy(ba, 4.0, 4.0, 1.0, 2.0, 1000.0, 0u, SH_MOTION_GROUND, 4, 0);
    int32_t eb = spawn_test_enemy(bb, 4.0, 4.0, 1.0, 2.0, 1000.0, 0u, SH_MOTION_GROUND, 4, 0);
    ba->units[ea].x = 4.0; ba->units[ea].y = 4.0;
    bb->units[eb].x = 4.0; bb->units[eb].y = 4.0;
    ShFearState fsa, fsb;
    sh_fear_state_init(&fsa); sh_fear_state_init(&fsb);
    sh_fear_stamp(ba, &ba->units[ea], &fsa, 2.0, 4.0, false);
    sh_fear_stamp(bb, &bb->units[eb], &fsb, 2.0, 4.0, false);
    for (int i = 0; i < 120; i++) {
        sh_fear_step(ba, &ba->units[ea], &fsa, SH_TICK);
        sh_fear_step(bb, &bb->units[eb], &fsb, SH_TICK);
        assert(ba->units[ea].x == bb->units[eb].x);
        assert(ba->units[ea].y == bb->units[eb].y);
    }
    assert(ba->rng.state == bb->rng.state);
    sh_battle_destroy(ba);
    sh_battle_destroy(bb);

    sh_battle_destroy(b);
}

static void test_attract_movement_and_release(void) {
    ShBattle *b = make_open_battle(202u, (ShRect){ 0, 6, 0, 10 });
    /* Wall at (3, 5) forces attracted enemy to route around obstacle */
    sh_grid_set_obstacle(sh_battle_grid_mut(b), 3, 5, true, false);

    int32_t e = spawn_test_enemy(b, 7.0, 3.0, 1.0, 2.0, 1000.0, 0u, SH_MOTION_GROUND, 3, 0);
    ShUnit *eu = &b->units[e];
    eu->x = 7.0; eu->y = 3.0;

    ShFearState fs;
    sh_fear_state_init(&fs);
    sh_attract_set(&fs, 3, 3);

    for (int i = 0; i < 240; i++) {
        sh_attract_step(b, eu, &fs, SH_TICK);
        /* Must never enter obstacle tile (3, 5) */
        assert(!(sh_js_round_i32(eu->y) == 3 && sh_js_round_i32(eu->x) == 5));
    }
    assert(NEAR(eu->x, 3.0, 1e-6));
    assert(NEAR(eu->y, 3.0, 1e-6));
    assert(eu->moving == false); /* holds position once arrived */

    /* External displacement triggers re-plan back to attract target */
    eu->x = 6.0; eu->y = 3.0;
    sh_attract_step(b, eu, &fs, SH_TICK);
    assert(eu->moving == true);

    /* Release attract: route resets so enemy re-plans toward its own goal */
    b->routes[eu->route_idx].plan_valid = true;
    sh_attract_end(b, eu, &fs);
    assert(!fs.has_attract);
    assert(!b->routes[eu->route_idx].plan_valid);

    sh_battle_destroy(b);
}

/* =========================================================================
 * 3. Portal Teleport, 6 Stage Terrains & Crate Destruction Tests
 * ========================================================================= */

static void test_portal_pickup_full_battle_execution(void) {
    ShBattle *b = make_open_battle(301u, (ShRect){ 0, 6, 0, 20 });
    ShGrid *g = sh_battle_grid_mut(b);

    /* Boss-field layout:
     * telin at (1, 3)
     * telouts at (2, 10) [dist = hypot(1,7) = 7.071] and (5, 10) [dist = hypot(4,7) = 8.062 -> FARTHEST!]
     * ends at (2, 2) [dist = hypot(1,-1) = 1.414 -> NEAREST!] and (2, 18) [dist = hypot(1,15) = 15.033] */
    ShTile t_in  = { SH_HEIGHT_LOW, SH_BUILD_NONE, SH_PASS_ALL, SH_TERRAIN_NONE, SH_SPECIAL_TELIN,  'I' };
    ShTile t_out = { SH_HEIGHT_LOW, SH_BUILD_NONE, SH_PASS_ALL, SH_TERRAIN_NONE, SH_SPECIAL_TELOUT, 'O' };
    ShTile t_end = { SH_HEIGHT_LOW, SH_BUILD_NONE, SH_PASS_ALL, SH_TERRAIN_NONE, SH_SPECIAL_END,    'E' };
    sh_grid_set_tile(g, 1, 3,  t_in);
    sh_grid_set_tile(g, 2, 10, t_out);
    sh_grid_set_tile(g, 5, 10, t_out);
    sh_grid_set_tile(g, 2, 2,  t_end);
    sh_grid_set_tile(g, 2, 18, t_end);
    sh_grid_finalize_tiles(g);

    /* Enemy starts at (1, 5) and walks to telin (1, 3) as its ONLY route leg */
    int32_t e = spawn_test_enemy(b, 5.0, 1.0, 1.0, 2.0, 1000.0, 0u, SH_MOTION_GROUND, 1, 3);
    ShUnit *eu = &b->units[e];

    bool saw_pickup = false;
    bool saw_hidden = false;
    double hide_start = -1.0;
    double reappear_time = -1.0;
    double reappear_x = -1.0, reappear_y = -1.0;

    for (int tick = 0; tick < 900 && eu->alive; tick++) {
        sh_portal_tick(b, b->dt);
        if (!saw_pickup && eu->route_idx >= 0 && b->routes[eu->route_idx].leg_count == 5) {
            saw_pickup = true;
            const ShRouteSpec *rs = &b->spawns[b->routes[eu->route_idx].spawn_idx].route;
            assert(rs->legs[1].type == SH_LEG_DISAPPEAR);
            assert(rs->legs[2].type == SH_LEG_WAIT && NEAR(rs->legs[2].wait_time, 3.0, 1e-9));
            assert(rs->legs[3].type == SH_LEG_APPEAR && rs->legs[3].r == 5 && rs->legs[3].c == 10);
            assert(rs->legs[4].type == SH_LEG_MOVE && rs->legs[4].r == 2 && rs->legs[4].c == 2);
        }
        sh_battle_step(b);
        if (eu->alive && eu->hidden && !saw_hidden) {
            saw_hidden = true;
            hide_start = b->time;
        }
        if (eu->alive && saw_hidden && !eu->hidden && reappear_time < 0.0) {
            reappear_time = b->time;
            reappear_x = eu->x;
            reappear_y = eu->y;
        }
    }

    assert(saw_pickup);
    assert(saw_hidden);
    assert(reappear_time > hide_start);
    assert(NEAR(reappear_time - hide_start, 3.0, 0.07)); /* 3.0s portal wait */
    assert(NEAR(reappear_x, 10.0, 0.1));                 /* appeared at farthest telout (5, 10) */
    assert(NEAR(reappear_y, 5.0, 0.1));
    assert(!eu->alive && b->leaked_count == 1);          /* walked to nearest end (2, 2) and leaked */
    assert(NEAR(eu->x, 2.0, 0.1) && NEAR(eu->y, 2.0, 0.1));

    /* Exact row-major tie-break check: two equidistant telouts -> earlier (r, c) wins */
    ShBattle *b2 = make_open_battle(302u, (ShRect){ 0, 6, 0, 10 });
    ShGrid *g2 = sh_battle_grid_mut(b2);
    sh_grid_set_tile(g2, 3, 5, t_in);
    sh_grid_set_tile(g2, 3, 2, t_out); /* dist 3.0, r=3, c=2 (row-major first) */
    sh_grid_set_tile(g2, 3, 8, t_out); /* dist 3.0, r=3, c=8 (tie) */
    sh_grid_set_tile(g2, 1, 5, t_end); /* dist 2.0, r=1, c=5 (row-major first) */
    sh_grid_set_tile(g2, 5, 5, t_end); /* dist 2.0, r=5, c=5 (tie) */
    sh_grid_finalize_tiles(g2);

    int32_t e2 = spawn_test_enemy(b2, 5.0, 3.0, 1.0, 0.0, 1000.0, 0u, SH_MOTION_GROUND, 3, 5);
    b2->units[e2].x = 5.0; b2->units[e2].y = 3.0;
    assert(sh_portal_pickup(b2, &b2->units[e2]) == true);
    const ShRouteSpec *rs2 = &b2->spawns[b2->routes[b2->units[e2].route_idx].spawn_idx].route;
    assert(rs2->legs[3].r == 3 && rs2->legs[3].c == 2);
    assert(rs2->legs[4].r == 1 && rs2->legs[4].c == 5);
    /* Calling again is idempotent (returns false) */
    assert(sh_portal_pickup(b2, &b2->units[e2]) == false);

    /* Shared-wave CoW materialization test for sh_portal_pickup */
    ShBattle *b3 = make_open_battle(303u, (ShRect){ 0, 6, 0, 10 });
    ShGrid *g3 = sh_battle_grid_mut(b3);
    sh_grid_set_tile(g3, 3, 5, t_in);
    sh_grid_set_tile(g3, 3, 8, t_out);
    sh_grid_set_tile(g3, 1, 5, t_end);
    sh_grid_finalize_tiles(g3);
    ShSpawnEntry sp3;
    memset(&sp3, 0, sizeof(sp3));
    sp3.time = 0.0; sp3.player_idx = 0; sp3.x = 5.0; sp3.y = 3.0;
    sp3.motion = SH_MOTION_GROUND; sp3.precounted = true; sp3.block_weight = 1; sp3.lpr = 1;
    sp3.base = (ShUnitBase){ .max_hp = 500, .atk = 50, .aspd = 100, .bat = 1.0, .move_speed = 0.0 };
    sp3.profile = (ShAttackProfile){ .dmg_type = SH_DMG_PHYS, .max_targets = 1, .multi_hit = 1, .dmg_mul = 1.0, .splash_mul = 1.0, .elem_id = -1 };
    sp3.route.allow_diagonal = true; sp3.route.leg_count = 1;
    sp3.route.legs[0] = (ShRouteLeg){ .type = SH_LEG_MOVE, .r = 3, .c = 5 };
    ShWaveTemplate *wt3 = sh_wave_template_create(&sp3, 1);
    sh_battle_attach_shared_wave(b3, wt3);
    sh_battle_start(b3);
    sh_battle_step(b3);
    assert(b3->shared_wave == wt3 && b3->enemy_count == 1);
    assert(sh_portal_pickup(b3, &b3->units[b3->enemy_slots[0]]) == true);
    assert(b3->shared_wave == NULL && b3->spawns != NULL);
    sh_battle_destroy(b3);
    sh_wave_template_destroy(wt3);

    sh_battle_destroy(b);
    sh_battle_destroy(b2);
}

static void test_six_stage_terrains(void) {
    ShBattle *b = make_open_battle(401u, (ShRect){ 0, 6, 0, 14 });
    ShGrid *g = sh_battle_grid_mut(b);

    /* Place all 6 terrain types at dedicated columns on row 3 */
    ShTile t_mire   = { SH_HEIGHT_LOW, SH_BUILD_ALL,  SH_PASS_ALL, SH_TERRAIN_MIRE,       SH_SPECIAL_NONE, 'm' };
    ShTile t_smog   = { SH_HEIGHT_LOW, SH_BUILD_ALL,  SH_PASS_ALL, SH_TERRAIN_SMOG,       SH_SPECIAL_NONE, 'g' };
    ShTile t_deep   = { SH_HEIGHT_LOW, SH_BUILD_NONE, SH_PASS_ALL, SH_TERRAIN_DEEPSEA,    SH_SPECIAL_NONE, 'd' };
    ShTile t_infect = { SH_HEIGHT_LOW, SH_BUILD_ALL,  SH_PASS_ALL, SH_TERRAIN_INFECTION,  SH_SPECIAL_NONE, 'i' };
    ShTile t_speed  = { SH_HEIGHT_LOW, SH_BUILD_ALL,  SH_PASS_ALL, SH_TERRAIN_SPEEDUP,    SH_SPECIAL_NONE, 'z' };
    ShTile t_grass  = { SH_HEIGHT_LOW, SH_BUILD_ALL,  SH_PASS_ALL, SH_TERRAIN_DUEL_GRASS, SH_SPECIAL_NONE, 'w' };

    sh_grid_set_tile(g, 3, 2,  t_mire);
    sh_grid_set_tile(g, 3, 4,  t_smog);
    sh_grid_set_tile(g, 3, 6,  t_deep);
    sh_grid_set_tile(g, 3, 8,  t_infect);
    sh_grid_set_tile(g, 3, 10, t_speed);
    sh_grid_set_tile(g, 3, 12, t_grass);
    sh_grid_finalize_tiles(g);

    ShUnitBase ob = { .max_hp = 2000, .atk = 500, .def = 100, .aspd = 100, .bat = 1.0, .block_cnt = 1 };
    ShAttackProfile op = { .no_attack = true, .dmg_type = SH_DMG_PHYS, .max_targets = 1, .multi_hit = 1, .dmg_mul = 1.0, .splash_mul = 1.0, .elem_id = -1 };
    int32_t a_mire   = sh_battle_add_ally(b, 0, SH_KIND_OP, 3, 2,  SH_DIR_RIGHT, true, &ob, &op, NULL, NULL, 0);
    int32_t a_smog   = sh_battle_add_ally(b, 0, SH_KIND_OP, 3, 4,  SH_DIR_RIGHT, true, &ob, &op, NULL, NULL, 0);
    int32_t a_infect = sh_battle_add_ally(b, 0, SH_KIND_OP, 3, 8,  SH_DIR_RIGHT, true, &ob, &op, NULL, NULL, 0);
    int32_t a_speed  = sh_battle_add_ally(b, 0, SH_KIND_OP, 3, 10, SH_DIR_RIGHT, true, &ob, &op, NULL, NULL, 0);
    int32_t a_grass  = sh_battle_add_ally(b, 0, SH_KIND_OP, 3, 12, SH_DIR_RIGHT, true, &ob, &op, NULL, NULL, 0);
    sh_battle_start(b);

    /* Spawn enemies positioned on each terrain (speed 0 so they stay put until we move them) */
    int32_t e_mire_l = spawn_test_enemy(b, 2.0, 3.0, 1.0, 0.0, 2000.0, 0u, SH_MOTION_GROUND, 3, 0); /* light */
    int32_t e_mire_h = spawn_test_enemy(b, 2.0, 3.0, 3.0, 0.0, 2000.0, 0u, SH_MOTION_GROUND, 3, 0); /* heavy >= 3 */
    int32_t e_smog   = spawn_test_enemy(b, 4.0, 3.0, 1.0, 0.0, 2000.0, 0u, SH_MOTION_GROUND, 3, 0);
    int32_t e_deep   = spawn_test_enemy(b, 6.0, 3.0, 1.0, 0.0, 2000.0, 0u, SH_MOTION_GROUND, 3, 0);
    int32_t e_deep_f = spawn_test_enemy(b, 6.0, 3.0, 1.0, 0.0, 2000.0, 0u, SH_MOTION_FLY,    3, 0);
    int32_t e_infect = spawn_test_enemy(b, 8.0, 3.0, 1.0, 0.0, 2000.0, 0u, SH_MOTION_GROUND, 3, 0);
    int32_t e_speed  = spawn_test_enemy(b, 10.0, 3.0, 1.0, 0.0, 2000.0, 0u, SH_MOTION_GROUND, 3, 0);
    int32_t e_grass  = spawn_test_enemy(b, 12.0, 3.0, 1.0, 0.0, 2000.0, 0u, SH_MOTION_GROUND, 3, 0);

    /* Set non-zero base move speeds on enemies to observe move multipliers clearly */
    b->spawns[b->units[e_mire_l].spawn_idx].base.move_speed = 1.0;
    b->spawns[b->units[e_mire_h].spawn_idx].base.move_speed = 1.0;
    b->spawns[b->units[e_deep].spawn_idx].base.move_speed = 1.0;
    b->spawns[b->units[e_speed].spawn_idx].base.move_speed = 1.0;
    b->units[e_mire_l].dirty = true;
    b->units[e_mire_h].dirty = true;
    b->units[e_deep].dirty = true;
    b->units[e_speed].dirty = true;

    /* Initial terrain tick (t = entry) */
    sh_terrains_tick(b, 0.0);

    /* 1. MIRE: 1 stack on entry for light enemy & ally, 2 stacks for heavy enemy */
    assert(NEAR(sh_unit_stats(b, &b->units[a_mire])->aspd, 95.0, 1e-9));
    assert(NEAR(sh_unit_stats(b, &b->units[e_mire_l])->aspd, 95.0, 1e-9));
    assert(NEAR(sh_unit_stats(b, &b->units[e_mire_l])->move_speed, 0.95, 1e-9));
    assert(NEAR(sh_unit_stats(b, &b->units[e_mire_h])->aspd, 90.0, 1e-9));
    assert(NEAR(sh_unit_stats(b, &b->units[e_mire_h])->move_speed, 0.90, 1e-9));

    /* 2. SMOG: ally gets STEALTH, enemy does NOT */
    assert((sh_unit_stats(b, &b->units[a_smog])->flags & SH_FLAG_STEALTH) != 0u);
    assert((sh_unit_stats(b, &b->units[e_smog])->flags & SH_FLAG_STEALTH) == 0u);

    /* 3. DEEPSEA: ground enemy gets -60 ASPD & 0.6x move, flyer unaffected */
    assert(NEAR(sh_unit_stats(b, &b->units[e_deep])->aspd, 40.0, 1e-9));
    assert(NEAR(sh_unit_stats(b, &b->units[e_deep])->move_speed, 0.6, 1e-9));
    assert(NEAR(sh_unit_stats(b, &b->units[e_deep_f])->aspd, 100.0, 1e-9));

    /* 4. INFECTION: +20% ATK & +20 ASPD on both ally and enemy */
    assert(NEAR(sh_unit_stats(b, &b->units[a_infect])->atk, 600.0, 1e-9));
    assert(NEAR(sh_unit_stats(b, &b->units[a_infect])->aspd, 120.0, 1e-9));
    assert(NEAR(sh_unit_stats(b, &b->units[e_infect])->atk, 120.0, 1e-9));
    assert(NEAR(sh_unit_stats(b, &b->units[e_infect])->aspd, 120.0, 1e-9));

    /* 5. SPEEDUP: ally gets +25 ASPD, enemy gets 1.5x move speed (no ASPD) */
    assert(NEAR(sh_unit_stats(b, &b->units[a_speed])->aspd, 125.0, 1e-9));
    assert(NEAR(sh_unit_stats(b, &b->units[e_speed])->move_speed, 1.5, 1e-9));
    assert(NEAR(sh_unit_stats(b, &b->units[e_speed])->aspd, 100.0, 1e-9));

    /* 6. DUEL GRASS: both ally and unblocked enemy get STEALTH */
    assert((sh_unit_stats(b, &b->units[a_grass])->flags & SH_FLAG_STEALTH) != 0u);
    assert((sh_unit_stats(b, &b->units[e_grass])->flags & SH_FLAG_STEALTH) != 0u);

    /* Advance 2.0 seconds (60 ticks) of terrain ticks */
    double deep_hp0 = b->units[e_deep].hp;
    double inf_ehp0 = b->units[e_infect].hp;
    double inf_ahp0 = b->units[a_infect].hp;
    for (int i = 0; i < 60; i++) {
        b->tick_count++;
        b->time = (double)b->tick_count * SH_TICK;
        sh_terrains_tick(b, SH_TICK);
    }

    /* After 2.0s: mire light=3 stacks (-15 ASPD, 0.85x), heavy=6 stacks (-30 ASPD, 0.70x) */
    assert(NEAR(sh_unit_stats(b, &b->units[e_mire_l])->aspd, 85.0, 1e-9));
    assert(NEAR(sh_unit_stats(b, &b->units[e_mire_l])->move_speed, 0.85, 1e-9));
    assert(NEAR(sh_unit_stats(b, &b->units[e_mire_h])->aspd, 70.0, 1e-9));
    assert(NEAR(sh_unit_stats(b, &b->units[e_mire_h])->move_speed, 0.70, 1e-9));

    /* Deepsea dealt 2 * 40 = 80 true dmg; flyer untouched */
    assert(NEAR(deep_hp0 - b->units[e_deep].hp, 80.0, 1e-9));
    assert(NEAR(b->units[e_deep_f].hp, 2000.0, 1e-9));

    /* Infection dealt 2 * 70 = 140 true dmg to both ally and enemy */
    assert(NEAR(inf_ehp0 - b->units[e_infect].hp, 140.0, 1e-9));
    assert(NEAR(inf_ahp0 - b->units[a_infect].hp, 140.0, 1e-9));

    /* Advance 4 more seconds (total 6.0s): heavy enemy caps cleanly at 10 stacks (-50 ASPD, 0.50x move) */
    for (int i = 0; i < 120; i++) {
        b->tick_count++;
        b->time = (double)b->tick_count * SH_TICK;
        sh_terrains_tick(b, SH_TICK);
    }
    assert(NEAR(sh_unit_stats(b, &b->units[e_mire_h])->aspd, 50.0, 1e-9));
    assert(NEAR(sh_unit_stats(b, &b->units[e_mire_h])->move_speed, 0.50, 1e-9));

    /* Move enemies OFF their terrain tiles -> verify leave semantics */
    b->units[e_mire_h].x = 0.0; b->units[e_mire_h].y = 0.0;
    b->units[e_deep].x   = 0.0; b->units[e_deep].y   = 0.0;
    b->units[e_infect].x = 0.0; b->units[e_infect].y = 0.0;
    b->units[e_speed].x  = 0.0; b->units[e_speed].y  = 0.0;
    b->units[e_grass].x  = 0.0; b->units[e_grass].y  = 0.0;
    sh_terrains_tick(b, SH_TICK);

    /* Mire, deepsea, duelGrass clear on leaving */
    assert(NEAR(sh_unit_stats(b, &b->units[e_mire_h])->aspd, 100.0, 1e-9));
    assert(NEAR(sh_unit_stats(b, &b->units[e_mire_h])->move_speed, 1.0, 1e-9));
    assert(NEAR(sh_unit_stats(b, &b->units[e_deep])->aspd, 100.0, 1e-9));
    assert(NEAR(sh_unit_stats(b, &b->units[e_deep])->move_speed, 1.0, 1e-9));
    assert((sh_unit_stats(b, &b->units[e_grass])->flags & SH_FLAG_STEALTH) == 0u);

    /* Speedup & infection PERSIST after walking off! */
    assert(NEAR(sh_unit_stats(b, &b->units[e_speed])->move_speed, 1.5, 1e-9));
    assert(NEAR(sh_unit_stats(b, &b->units[e_infect])->atk, 120.0, 1e-9));
    double hp_after_leave = b->units[e_infect].hp;
    for (int i = 0; i < 30; i++) {
        b->tick_count++;
        b->time = (double)b->tick_count * SH_TICK;
        sh_terrains_tick(b, SH_TICK);
    }
    assert(NEAR(hp_after_leave - b->units[e_infect].hp, 70.0, 1e-9));

    sh_battle_destroy(b);
}

static void test_crate_destruction(void) {
    /* Narrow 1-row corridor (row 2, cols 0..8) with a crate at (2, 4) */
    ShBattle *b = make_open_battle(501u, (ShRect){ 2, 2, 0, 8 });
    sh_battle_start(b);

    int32_t crate = sh_crate_spawn(b, 0, 2, 4, 100.0);
    assert(crate >= 0);
    assert((sh_battle_grid_ro(b)->obstacle[2 * SH_COLS + 4] & SH_OB_CRATE) != 0u);
    assert(b->occ[2 * SH_COLS + 4] == crate);

    /* Spawn enemy at (2, 6) walking to (2, 0); it gets blocked by the crate at (2, 4) */
    int32_t e = spawn_test_enemy(b, 6.0, 2.0, 1.0, 2.0, 1000.0, 0u, SH_MOTION_GROUND, 2, 0);
    for (int i = 0; i < 120 && b->units[e].blocked_by < 0; i++) sh_battle_step(b);
    assert(b->units[e].blocked_by == crate);
    assert(b->units[crate].alive);

    /* Incremental damage: 40 + 40 = 80 (still alive, obstacle remains), +30 => destroyed & obstacle cleared */
    uint32_t ver_before = sh_battle_grid_ro(b)->version;
    assert(sh_crate_damage_blocked(b, crate, e, 40.0) == false);
    assert(NEAR(b->units[crate].hp, 60.0, 1e-9));
    assert((sh_battle_grid_ro(b)->obstacle[2 * SH_COLS + 4] & SH_OB_CRATE) != 0u);

    assert(sh_crate_damage_blocked(b, crate, e, 40.0) == false);
    assert(NEAR(b->units[crate].hp, 20.0, 1e-9));

    assert(sh_crate_damage_blocked(b, crate, e, 30.0) == true);
    assert(!b->units[crate].alive);
    assert(b->units[e].blocked_by == -1);
    assert(b->occ[2 * SH_COLS + 4] == -1);
    assert((sh_battle_grid_ro(b)->obstacle[2 * SH_COLS + 4] & SH_OB_CRATE) == 0u);
    assert(sh_battle_grid_ro(b)->version > ver_before);

    /* Enemy resumes walking straight through (2, 4) all the way to (2, 0) and leaks */
    for (int i = 0; i < 300 && b->units[e].alive; i++) sh_battle_step(b);
    assert(!b->units[e].alive && b->leaked_count == 1);

    /* Also test harmless walker (atk = 0) auto-breaking a crate via sh_terrains_tick */
    int32_t crate2 = sh_crate_spawn(b, 0, 2, 4, 100.0);
    assert(crate2 >= 0);
    int32_t e2 = spawn_test_enemy(b, 5.0, 2.0, 1.0, 2.0, 1000.0, 0u, SH_MOTION_GROUND, 2, 0);
    b->spawns[b->units[e2].spawn_idx].base.atk = 0.0;
    b->units[e2].dirty = true;
    for (int i = 0; i < 120 && b->units[crate2].alive; i++) {
        sh_battle_step(b);
        sh_terrains_tick(b, b->dt);
    }
    assert(!b->units[crate2].alive);
    assert((sh_battle_grid_ro(b)->obstacle[2 * SH_COLS + 4] & SH_OB_CRATE) == 0u);

    sh_battle_destroy(b);
}

static void test_smog_and_duel_grass_combat_stealth(void) {
    /* Verify SMOG hides ground ally from ranged enemy, and DUEL_GRASS hides unblocked enemy from ranged ally */
    ShBattle *b = make_open_battle(402u, (ShRect){ 0, 4, 0, 8 });
    ShGrid *g = sh_battle_grid_mut(b);
    ShTile t_smog  = { SH_HEIGHT_LOW, SH_BUILD_ALL, SH_PASS_ALL, SH_TERRAIN_SMOG,       SH_SPECIAL_NONE, 'g' };
    ShTile t_grass = { SH_HEIGHT_LOW, SH_BUILD_ALL, SH_PASS_ALL, SH_TERRAIN_DUEL_GRASS, SH_SPECIAL_NONE, 'w' };
    sh_grid_set_tile(g, 2, 2, t_smog);
    sh_grid_set_tile(g, 2, 5, t_grass);
    sh_grid_finalize_tiles(g);

    ShUnitBase ob = { .max_hp = 2000, .atk = 200, .def = 0, .aspd = 100, .bat = 1.0, .block_cnt = 1 };
    ShAttackProfile op = { .ranged = true, .dmg_type = SH_DMG_PHYS, .max_targets = 1, .multi_hit = 1, .dmg_mul = 1.0, .splash_mul = 1.0, .elem_id = -1 };
    int32_t range_rc[] = { 0, 0, 0, 1, 0, 2, 0, 3, 0, 4 };
    int32_t ally = sh_battle_add_ally(b, 0, SH_KIND_OP, 2, 2, SH_DIR_RIGHT, true, &ob, &op, NULL, range_rc, 5);
    sh_battle_start(b);

    /* Ranged enemy standing on duel grass (2, 5), range 4.0 covers ally at (2, 2) */
    ShSpawnEntry sp;
    memset(&sp, 0, sizeof(sp));
    sp.time = 0.0;
    sp.player_idx = 0;
    sp.x = 5.0; sp.y = 2.0;
    sp.motion = SH_MOTION_GROUND;
    sp.precounted = true;
    sp.block_weight = 1;
    sp.lpr = 1;
    sp.base = (ShUnitBase){ .max_hp = 2000, .atk = 150, .aspd = 100, .bat = 1.0, .move_speed = 0.0, .range_radius = 4.0, .melee_apply = false };
    sp.profile = (ShAttackProfile){ .ranged = true, .dmg_type = SH_DMG_PHYS, .max_targets = 1, .multi_hit = 1, .dmg_mul = 1.0, .splash_mul = 1.0, .elem_id = -1 };
    sp.route.allow_diagonal = true;
    sp.route.leg_count = 1;
    sp.route.legs[0] = (ShRouteLeg){ .type = SH_LEG_MOVE, .r = 2, .c = 0 };
    sh_battle_add_spawn(b, &sp);

    /* Spawn enemy and apply terrain buffs before any attacks settle */
    sh_battle_step(b);
    int32_t e = b->enemy_slots[0];
    b->units[ally].hp = 2000.0;
    b->units[e].hp = 2000.0;
    sh_terrains_tick(b, 0.0);

    /* Run 60 ticks (2.0s): ally is stealthed by SMOG, enemy is stealthed by DUEL_GRASS => NEITHER takes damage! */
    for (int i = 0; i < 60; i++) {
        sh_terrains_tick(b, b->dt);
        sh_battle_step(b);
    }
    assert(NEAR(b->units[ally].hp, 2000.0, 1e-9));
    assert(NEAR(b->units[e].hp, 2000.0, 1e-9));

    /* Move enemy off duel grass onto regular road (2, 4): now ally can shoot it! */
    b->units[e].x = 4.0; b->units[e].y = 2.0;
    sh_terrains_tick(b, b->dt);
    for (int i = 0; i < 45; i++) {
        sh_terrains_tick(b, b->dt);
        sh_battle_step(b);
    }
    assert(b->units[e].hp < 2000.0);
    assert(NEAR(b->units[ally].hp, 2000.0, 1e-9)); /* ally still hidden in SMOG! */

    sh_battle_destroy(b);
}

int main(void) {
    printf("[test_mechanics] Running C23 mechanics tests...\n");
    RUN_TEST(test_displacement_tables_and_force_level);
    RUN_TEST(test_displacement_directional_penalties_and_flags);
    RUN_TEST(test_displacement_wall_stop_unblock_and_immunities);
    RUN_TEST(test_fear_away_fan_bfs_and_movement);
    RUN_TEST(test_attract_movement_and_release);
    RUN_TEST(test_portal_pickup_full_battle_execution);
    RUN_TEST(test_six_stage_terrains);
    RUN_TEST(test_smog_and_duel_grass_combat_stealth);
    RUN_TEST(test_crate_destruction);
    printf("[test_mechanics] ALL %d MECHANICS TEST SUITES PASSED!\n", g_tests_passed);
    return 0;
}
