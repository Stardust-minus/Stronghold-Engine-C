/* test/c/test_core.c — Pure C11 unit & determinism smoke tests */

#include "stronghold/sh_sim.h"
#include "stronghold/sh_rl.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void test_detmath_and_rng(void) {
    assert(sh_round_half_even(2.5) == 2.0);
    assert(sh_round_half_even(3.5) == 4.0);
    assert(sh_round_half_even(-2.5) == -2.0);
    assert(sh_round_half_even(-3.5) == -4.0);
    assert(fabs(sh_hypot(3.0, 4.0) - 5.0) == 0.0);
    assert(isinf(sh_hypot(INFINITY, NAN)));
    assert(fabs(sh_powi(1.5, 4) - 5.0625) == 0.0);
    assert(fabs(sh_sin(0.0)) == 0.0);
    assert(fabs(sh_cos(0.0) - 1.0) == 0.0);
    assert(fabs(sh_atan2(1.0, 1.0) - 0.7853981633974483) < 1e-15);

    ShRng r1, r2;
    sh_rng_init(&r1, 42u);
    sh_rng_init(&r2, 42u);
    for (int i = 0; i < 1000; i++) {
        double a = sh_rng_next(&r1);
        double b = sh_rng_next(&r2);
        assert(a == b && a >= 0.0 && a < 1.0);
    }
    assert(r1.state == r2.state);
}

static void test_battle_determinism(void) {
    static const char *ROWS[SH_ROWS] = {
        "XXXXXXXXXXXXXXXXXXXXX",
        "XXXXXXXXXXXXXXXXXXXXX",
        "XXXXXXXXXXXXXXXXXXXXX",
        "XXXXXXXXXXXXXXXXXXXXX",
        "XXXXXXXXXXXXXXXXXXXXX",
        "XXXXXXXXXXXXXXXXXXXXX",
        "XXXXXXXXXXXXXXXXXXXXX",
        "XXXXXXXXXXXXXXXXXXXXX",
        "XXXXXXXXXXXXXXXXXXXXX",
        "XXE rrrrrrSXXXXXXXXXX",
        "XXrrrrrrrrSXXXXXXXXXX",
        "XXrrrrrrrrSXXXXXXXXXX",
        "XXrrrrrrrrSXXXXXXXXXX",
        "XXXXXXXXXXXXXXXXXXXXX",
        "XXXXXXXXXXXXXXXXXXXXX",
        "XXXXXXXXXXXXXXXXXXXXX",
        "XXXXXXXXXXXXXXXXXXXXX",
        "XXXXXXXXXXXXXXXXXXXXX",
        "XXXXXXXXXXXXXXXXXXXXX",
    };

    ShBattleConfig cfg;
    sh_battle_config_default(&cfg);
    cfg.seed = 1337u;
    cfg.time_limit = 60.0;

    ShBattle *b1 = sh_battle_create(&cfg);
    ShBattle *b2 = sh_battle_create(&cfg);
    assert(b1 && b2);

    ShBattle *bs[2] = { b1, b2 };
    for (int k = 0; k < 2; k++) {
        ShBattle *b = bs[k];
        sh_grid_load_default_rows(sh_battle_grid_mut(b), ROWS, SH_ROWS);
        sh_grid_set_tile(sh_battle_grid_mut(b), 9, 3, (ShTile){ SH_HEIGHT_LOW, SH_BUILD_ALL, SH_PASS_ALL, SH_TERRAIN_NONE, SH_SPECIAL_NONE, 'r' });
        sh_grid_finalize_tiles(sh_battle_grid_mut(b));
        int32_t p0 = sh_battle_add_player(b, 0, 0, false, false);

        ShUnitBase ob = { .max_hp = 2000, .atk = 400, .def = 200, .res = 10, .aspd = 100, .bat = 1.0, .block_cnt = 3, .sp_recovery = 1.0, .cost = 12, .respawn_time = 15 };
        ShAttackProfile op = { .dmg_type = SH_DMG_PHYS, .max_targets = 1, .multi_hit = 1, .dmg_mul = 1.0, .splash_mul = 1.0, .elem_id = -1 };
        ShSkill sk = { .enabled = true, .auto_cast = true, .sp_type = 0, .sp_cost = 10, .init_sp = 5, .duration = 5, .atk_pct_bonus = 0.5, .dmg_type_override = -1 };
        int32_t range_rc[] = { 0, 0, 0, 1 };
        sh_battle_add_ally(b, p0, SH_KIND_OP, 9, 5, SH_DIR_RIGHT, true, &ob, &op, &sk, range_rc, 2);

        for (int i = 0; i < 6; i++) {
            ShSpawnEntry sp;
            memset(&sp, 0, sizeof(sp));
            sp.time = 0.5 + i * 1.5;
            sp.player_idx = p0;
            sp.x = 10.0;
            sp.y = 10.0;
            sp.motion = SH_MOTION_GROUND;
            sp.precounted = true;
            sp.block_weight = 1;
            sp.lpr = 1;
            sp.base = (ShUnitBase){ .max_hp = 1200, .atk = 150, .def = 50, .res = 0, .aspd = 100, .bat = 1.5, .move_speed = 1.2 };
            sp.profile = (ShAttackProfile){ .dmg_type = SH_DMG_PHYS, .max_targets = 1, .multi_hit = 1, .dmg_mul = 1.0, .splash_mul = 1.0, .elem_id = -1 };
            sp.route.allow_diagonal = true;
            sp.route.leg_count = 1;
            sp.route.legs[0] = (ShRouteLeg){ .type = SH_LEG_MOVE, .r = 9, .c = 2 };
            sh_battle_add_spawn(b, &sp);
        }
    }

    ShBattleResult r1 = sh_battle_run_to_end(b1, 60.0);
    ShBattleResult r2 = sh_battle_run_to_end(b2, 60.0);
    assert(r1.reason == SH_END_CLEARED);
    assert(r1.killed == 6 && r1.leaked_count == 0);
    assert(r1.state_hash == r2.state_hash);
    assert(r1.tick_count == r2.tick_count);
    assert(r1.total_ally_dmg == r2.total_ally_dmg);

    /* Zero-malloc sh_battle_reset bit-exact replay verification */
    int32_t ucap_before = b1->unit_cap;
    int32_t rcap_before = b1->route_cap;
    int32_t scap_before = b1->spawn_cap;
    sh_battle_reset(b1, cfg.seed);
    ShBattleResult r3 = sh_battle_run_to_end(b1, 60.0);
    assert(r3.state_hash == r1.state_hash);
    assert(r3.tick_count == r1.tick_count);
    assert(r3.killed == r1.killed && r3.leaked_count == r1.leaked_count);
    assert(r3.total_ally_dmg == r1.total_ally_dmg);
    assert(r3.rng_state == r1.rng_state);
    assert(b1->unit_cap == ucap_before);
    assert(b1->route_cap == rcap_before);
    assert(b1->spawn_cap == scap_before);

    sh_battle_destroy(b1);
    sh_battle_destroy(b2);
}

static void test_wave_template_reset_and_recycling(void) {
    static const char *ROWS[SH_ROWS] = {
        "XXXXXXXXXXXXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX",
        "XXXXXXXXXXXXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX",
        "XXXXXXXXXXXXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX",
        "XXErrrrrrrSXXXXXXXXXX","XXrrrrrrrrSXXXXXXXXXX","XXrrrrrrrrSXXXXXXXXXX",
        "XXrrrrrrrrSXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX",
        "XXXXXXXXXXXXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX",
        "XXXXXXXXXXXXXXXXXXXXX",
    };

    /* Verify compact struct sizes */
    printf("[test_core] sizeof(ShBattle)=%zu B, sizeof(ShUnit)=%zu B, sizeof(ShSpawnEntry)=%zu B, sizeof(ShRoute)=%zu B, sizeof(ShAllyRange)=%zu B\n",
           sizeof(ShBattle), sizeof(ShUnit), sizeof(ShSpawnEntry), sizeof(ShRoute), sizeof(ShAllyRange));
    assert(sizeof(ShBattle) < 4096);
    assert(sizeof(ShUnit) < 900);
    assert(sizeof(ShSpawnEntry) < 900);
    assert(sizeof(ShRoute) < 256);

    ShGrid shared_grid;
    sh_grid_init(&shared_grid, (ShRect){ 9, 12, 0, 10 });
    sh_grid_load_default_rows(&shared_grid, ROWS, SH_ROWS);
    sh_grid_prewarm(&shared_grid);

    /* Build a 40-enemy sequential wave to exercise route free-list recycling */
    const int N_ENEMIES = 40;
    ShSpawnEntry entries[40];
    for (int i = 0; i < N_ENEMIES; i++) {
        memset(&entries[i], 0, sizeof(entries[i]));
        entries[i].time = 0.2 + i * 1.2;
        entries[i].player_idx = 0;
        entries[i].x = 10.0;
        entries[i].y = 9.0 + (i % 3);
        entries[i].motion = SH_MOTION_GROUND;
        entries[i].precounted = true;
        entries[i].block_weight = 1;
        entries[i].lpr = 1;
        entries[i].base = (ShUnitBase){ .max_hp = 900, .atk = 80, .def = 40, .res = 0, .aspd = 100, .bat = 1.5, .move_speed = 1.1 };
        entries[i].profile = (ShAttackProfile){ .dmg_type = SH_DMG_PHYS, .max_targets = 1, .multi_hit = 1, .dmg_mul = 1.0, .splash_mul = 1.0, .elem_id = -1 };
        entries[i].route.allow_diagonal = true;
        entries[i].route.leg_count = 1;
        entries[i].route.legs[0] = (ShRouteLeg){ .type = SH_LEG_MOVE, .r = 9, .c = 2 };
    }
    ShWaveTemplate *wt = sh_wave_template_create(entries, N_ENEMIES);
    assert(wt && wt->count == N_ENEMIES && wt->precounted_total == N_ENEMIES);

    ShBattleConfig cfg;
    sh_battle_config_default(&cfg);
    cfg.seed = 4242u;
    cfg.time_limit = 120.0;

    ShUnitBase ob = { .max_hp = 5000, .atk = 600, .def = 300, .res = 10, .aspd = 100, .bat = 0.9, .block_cnt = 3, .sp_recovery = 1.0, .cost = 12, .respawn_time = 15 };
    ShAttackProfile op = { .dmg_type = SH_DMG_PHYS, .max_targets = 1, .multi_hit = 1, .dmg_mul = 1.0, .splash_mul = 1.0, .elem_id = -1 };
    ShSkill sk = { .enabled = true, .auto_cast = true, .sp_type = 0, .sp_cost = 12, .init_sp = 6, .duration = 4, .atk_pct_bonus = 0.4, .dmg_type_override = -1 };
    int32_t range_rc[] = { 0, 0, 0, 1, 1, 0, -1, 0, 0, 2 };

    /* Battle A: shared_grid + shared_wave + sh_battle_reserve */
    ShBattle *ba = sh_battle_create(&cfg);
    sh_battle_attach_shared_grid(ba, &shared_grid);
    sh_battle_attach_shared_wave(ba, wt);
    assert(ba->owned_grid == NULL);
    assert(ba->spawns == NULL);
    assert(sh_battle_reserve(ba, N_ENEMIES + 2, 2, 12, 0));
    int32_t pa = sh_battle_add_player(ba, 0, 0, false, false);
    sh_battle_add_ally(ba, pa, SH_KIND_OP, 9, 5, SH_DIR_RIGHT, true, &ob, &op, &sk, range_rc, 5);
    sh_battle_add_ally(ba, pa, SH_KIND_OP, 10, 5, SH_DIR_RIGHT, true, &ob, &op, NULL, range_rc, 5);

    /* Battle B: owned grid + per-battle sh_battle_add_spawn (baseline) */
    ShBattle *bb = sh_battle_create(&cfg);
    sh_grid_load_default_rows(sh_battle_grid_mut(bb), ROWS, SH_ROWS);
    assert(bb->owned_grid != NULL);
    int32_t pb = sh_battle_add_player(bb, 0, 0, false, false);
    sh_battle_add_ally(bb, pb, SH_KIND_OP, 9, 5, SH_DIR_RIGHT, true, &ob, &op, &sk, range_rc, 5);
    sh_battle_add_ally(bb, pb, SH_KIND_OP, 10, 5, SH_DIR_RIGHT, true, &ob, &op, NULL, range_rc, 5);
    for (int i = 0; i < N_ENEMIES; i++) sh_battle_add_spawn(bb, &entries[i]);

    ShBattleResult ra = sh_battle_run_to_end(ba, 120.0);
    ShBattleResult rb = sh_battle_run_to_end(bb, 120.0);
    assert(ra.reason == SH_END_CLEARED);
    assert(ra.state_hash == rb.state_hash);
    assert(ra.tick_count == rb.tick_count);
    assert(ra.killed == rb.killed && ra.leaked_count == rb.leaked_count);
    assert(ba->owned_grid == NULL);
    assert(ba->spawns == NULL);
    /* Route free-list recycling: 40 enemies spawned, far fewer than 40 route slots allocated! */
    assert(ba->route_count < 20);
    assert(ba->route_cap == 12);

    /* Zero-malloc reset on shared-wave battle: repeat 3x bit-exact! */
    for (int rep = 0; rep < 3; rep++) {
        sh_battle_reset(ba, cfg.seed);
        ShBattleResult rr = sh_battle_run_to_end(ba, 120.0);
        assert(rr.state_hash == ra.state_hash);
        assert(rr.tick_count == ra.tick_count);
        assert(rr.killed == ra.killed);
        assert(ba->owned_grid == NULL);
        assert(ba->spawns == NULL);
        assert(ba->route_cap == 12);
    }

    /* CoW materialization: add_spawn on shared_wave battle + grid_mut on shared_grid battle */
    sh_battle_reset(ba, cfg.seed);
    ShSpawnEntry extra = entries[0];
    extra.time = 50.0;
    assert(sh_battle_add_spawn(ba, &extra) == N_ENEMIES);
    assert(ba->shared_wave == NULL && ba->spawns != NULL);
    assert(sh_battle_grid_mut(ba) != NULL && ba->owned_grid != NULL && ba->shared_grid == NULL);
    ShBattleResult rcow = sh_battle_run_to_end(ba, 120.0);
    assert(rcow.reason == SH_END_CLEARED && rcow.total == N_ENEMIES + 1);

    sh_battle_destroy(ba);
    sh_battle_destroy(bb);
    sh_wave_template_destroy(wt);
    sh_grid_free(&shared_grid);
}

static void test_rl_simd(void) {
    float A[6] = { 1, 2, 3, 4, 5, 6 };          /* 2 x 3 */
    float B[12] = { 1, 0, 0,  0, 1, 0,  0, 0, 1,  1, 1, 1 }; /* 4 x 3 */
    float bias[4] = { 0.5f, -0.5f, 1.0f, 2.0f };
    float C[8] = { 0 };
    sh_rl_sgemm_nt(A, B, bias, C, 2, 4, 3);
    assert(fabsf(C[0] - 1.5f) < 1e-6f);
    assert(fabsf(C[3] - 8.0f) < 1e-6f);
    assert(fabsf(C[7] - 17.0f) < 1e-6f);
}

int main(void) {
    test_detmath_and_rng();
    test_battle_determinism();
    test_wave_template_reset_and_recycling();
    test_rl_simd();
    printf("[test_core] ALL C23 CORE TESTS PASSED (cpu_features=0x%x)\n", sh_rl_cpu_features());
    return 0;
}
