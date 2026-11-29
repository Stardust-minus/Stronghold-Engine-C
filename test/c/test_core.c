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
        sh_grid_load_default_rows(&b->grid, ROWS, SH_ROWS);
        sh_grid_set_tile(&b->grid, 9, 3, (ShTile){ SH_HEIGHT_LOW, SH_BUILD_ALL, SH_PASS_ALL, SH_TERRAIN_NONE, SH_SPECIAL_NONE, 'r' });
        sh_grid_finalize_tiles(&b->grid);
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

    sh_battle_destroy(b1);
    sh_battle_destroy(b2);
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
    test_rl_simd();
    printf("[test_core] ALL C11 CORE TESTS PASSED (cpu_features=0x%x)\n", sh_rl_cpu_features());
    return 0;
}
