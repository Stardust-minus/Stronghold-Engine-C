/* test/c/test_kits_tier6.c — Comprehensive Verification & Live ShBattle Tests
 * for ALL 20 Tier 6 Flagship Operator Kits (src/core/kits/kits_tier6.c) */

#include "stronghold/sh_kits_shared.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void sh_opkits_register_tier6(ShOpKitRegistry *reg);

static int g_tests_passed = 0;

#define RUN_TEST(fn) do { \
    fn(); \
    g_tests_passed++; \
    printf("  [PASS] %s\n", #fn); \
} while (0)

typedef struct Tier6TestMeta {
    const char *char_id;
    const char *chess_id;
    bool ground;
    ShDmgType dmg_type;
    ShSubProf subprof;
} Tier6TestMeta;

static const Tier6TestMeta k_all_tier6[20] = {
    { "char_4193_lemuen", "chess_char_6_01_a", false, SH_DMG_PHYS, SH_SUBPROF_NONE  },
    { "char_1046_sbell2", "chess_char_6_02_a", false, SH_DMG_ARTS, SH_SUBPROF_NONE  },
    { "char_2026_yu",     "chess_char_6_03_a", true,  SH_DMG_PHYS, SH_SUBPROF_NONE  },
    { "char_1012_skadi2", "chess_char_6_04_a", false, SH_DMG_HEAL, SH_SUBPROF_BARD  },
    { "char_472_pasngr",  "chess_char_6_05_a", false, SH_DMG_ARTS, SH_SUBPROF_CHAIN },
    { "char_4058_pepe",   "chess_char_6_06_a", true,  SH_DMG_PHYS, SH_SUBPROF_NONE  },
    { "char_1019_siege2", "chess_char_6_07_a", true,  SH_DMG_ARTS, SH_SUBPROF_NONE  },
    { "char_1020_reed2",  "chess_char_6_08_a", false, SH_DMG_ARTS, SH_SUBPROF_MEDIC },
    { "char_245_cello",   "chess_char_6_09_a", false, SH_DMG_ARTS, SH_SUBPROF_NONE  },
    { "char_4146_nymph",  "chess_char_6_10_a", false, SH_DMG_ARTS, SH_SUBPROF_NONE  },
    { "char_249_mlyss",   "chess_char_6_11_a", false, SH_DMG_PHYS, SH_SUBPROF_NONE  },
    { "char_391_rosmon",  "chess_char_6_12_a", false, SH_DMG_PHYS, SH_SUBPROF_NONE  },
    { "char_1041_angel2", "chess_char_6_13_a", false, SH_DMG_PHYS, SH_SUBPROF_NONE  },
    { "char_4042_lumen",  "chess_char_6_14_a", false, SH_DMG_HEAL, SH_SUBPROF_MEDIC },
    { "char_4082_qiubai", "chess_char_6_15_a", true,  SH_DMG_PHYS, SH_SUBPROF_NONE  },
    { "char_1047_halo2",  "chess_char_6_16_a", false, SH_DMG_ARTS, SH_SUBPROF_NONE  },
    { "char_1014_nearl2", "chess_char_6_17_a", true,  SH_DMG_PHYS, SH_SUBPROF_NONE  },
    { "char_1038_whitw2", "chess_char_6_18_a", false, SH_DMG_ARTS, SH_SUBPROF_DRONE },
    { "char_4116_blkkgt", "chess_char_6_19_a", true,  SH_DMG_PHYS, SH_SUBPROF_NONE  },
    { "char_1016_agoat2", "chess_char_6_20_a", false, SH_DMG_HEAL, SH_SUBPROF_MEDIC },
};

/* =========================================================================
 * Fixture Builders
 * ========================================================================= */

static ShBattle *make_battle(uint32_t seed, ShHookBus *bus, ShOpKitRegistry *reg,
                             ShKitRuntime **out_rt) {
    ShBattleConfig cfg;
    sh_battle_config_default(&cfg);
    cfg.seed = seed;
    cfg.rect.r0 = 0;
    cfg.rect.r1 = 10;
    cfg.rect.c0 = 0;
    cfg.rect.c1 = 12;
    cfg.time_limit = 120.0;
    cfg.auto_finish = false;
    cfg.dp_init = 30.0;
    cfg.dp_per_sec = 1.0;
    cfg.start_op_cooldown = 0.0;

    ShBattle *b = sh_battle_create(&cfg);
    assert(b != NULL);
    ShGrid *g = sh_battle_grid_mut(b);
    assert(g != NULL);

    for (int32_t r = 0; r <= 10; r++) {
        for (int32_t c = 0; c <= 12; c++) {
            ShTile t;
            memset(&t, 0, sizeof(t));
            t.height = (r == 0 || r == 10) ? SH_HEIGHT_HIGH : SH_HEIGHT_LOW;
            t.build = (r == 0 || r == 10) ? SH_BUILD_RANGED : SH_BUILD_ALL;
            t.pass = SH_PASS_ALL;
            t.terrain = SH_TERRAIN_NONE;
            t.special = (r == 5 && c == 12) ? SH_SPECIAL_END : SH_SPECIAL_NONE;
            sh_grid_set_tile(g, r, c, t);
        }
    }
    sh_grid_finalize_tiles(g);
    sh_battle_add_player(b, 0, 0, false, true);

    sh_hooks_init(bus);
    sh_battle_attach_hooks(b, bus);
    ShKitRuntime *rt = sh_kit_runtime_create();
    assert(rt != NULL);
    assert(sh_kit_runtime_install(rt, b, bus, reg));
    *out_rt = rt;
    return b;
}

static int32_t add_op(ShBattle *b, int32_t r, int32_t c, bool ground,
                      double max_hp, double atk, double def, ShDmgType dtype) {
    ShUnitBase base;
    memset(&base, 0, sizeof(base));
    base.max_hp = max_hp;
    base.atk = atk;
    base.def = def;
    base.res = 15.0;
    base.aspd = 100.0;
    base.bat = 1.0;
    base.block_cnt = ground ? 3.0 : 0.0;
    base.sp_recovery = 1.0;
    base.respawn_time = 60.0;
    base.cost = 18.0;

    ShAttackProfile prof;
    memset(&prof, 0, sizeof(prof));
    prof.dmg_type = (uint8_t)dtype;
    prof.ranged = !ground;
    prof.can_hit_fly = true;
    prof.is_heal = (dtype == SH_DMG_HEAL);
    prof.max_targets = 1;
    prof.multi_hit = 1;
    prof.dmg_mul = 1.0;
    prof.splash_mul = 1.0;
    prof.elem_id = -1;

    static const int32_t k_range[42] = {
        -2, -1, -2, 0, -2, 1, -2, 2,
        -1, -1, -1, 0, -1, 1, -1, 2, -1, 3,
         0, -1,  0, 0,  0, 1,  0, 2,  0, 3,
         1, -1,  1, 0,  1, 1,  1, 2,  1, 3,
         2,  0,  2, 1
    };
    return sh_battle_add_ally(b, 0, SH_KIND_OP, r, c, SH_DIR_RIGHT, ground,
                              &base, &prof, NULL, k_range, 21);
}

static void add_enemy(ShBattle *b, double spawn_time, int32_t r, int32_t c,
                      int32_t end_r, int32_t end_c,
                      double hp, double atk, double def, double res,
                      double speed, double mass, ShMotion motion, ShEnemyRank rank) {
    ShSpawnEntry sp;
    memset(&sp, 0, sizeof(sp));
    sp.time = spawn_time;
    sp.player_idx = 0;
    sp.x = (double)c;
    sp.y = (double)r;
    sp.motion = (uint8_t)motion;
    sp.is_boss = (rank == SH_RANK_BOSS);
    sp.precounted = true;
    sp.block_weight = 1;
    sp.lpr = 1;
    sp.base.max_hp = hp;
    sp.base.atk = atk;
    sp.base.def = def;
    sp.base.res = res;
    sp.base.aspd = 100.0;
    sp.base.bat = 1.5;
    sp.base.move_speed = speed;
    sp.base.mass_level = mass;
    sp.base.rank = (uint8_t)rank;
    sp.profile.dmg_type = SH_DMG_PHYS;
    sp.profile.max_targets = 1;
    sp.profile.multi_hit = 1;
    sp.profile.dmg_mul = 1.0;
    sp.profile.elem_id = -1;
    sp.route.leg_count = 1;
    sp.route.legs[0].type = SH_LEG_MOVE;
    sp.route.legs[0].r = (int16_t)end_r;
    sp.route.legs[0].c = (int16_t)end_c;
    sh_battle_add_spawn(b, &sp);
}

static void assert_battle_sane(const ShBattle *b) {
    assert(isfinite(b->time));
    for (int32_t p = 0; p < b->player_count; p++) {
        assert(isfinite(b->players[p].dp));
    }
    for (int32_t i = 0; i < b->unit_count; i++) {
        const ShUnit *u = &b->units[i];
        assert(isfinite(u->x) && isfinite(u->y));
        assert(isfinite(u->hp));
        assert(isfinite(u->s.atk) && isfinite(u->s.def) && isfinite(u->s.max_hp));
    }
}

static bool unit_has_status(const ShBattle *b, int32_t slot, ShStatusId st) {
    const ShUnit *u = &b->units[slot];
    for (int32_t i = 0; i < u->buff_count; i++) {
        int32_t id = u->buff_ids[i];
        if (id >= 0 && id < b->buff_pool_count && b->buff_pool[id].status == (uint8_t)st) {
            return true;
        }
    }
    return false;
}

/* =========================================================================
 * Test 1: Registry Coverage — All 20 Tier 6 Operators (char_* & chess_*)
 * ========================================================================= */

static void test_tier6_registry_all_20(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_tier6(&reg);
    assert(sh_opkit_count(&reg) == 20);

    for (int32_t i = 0; i < 20; i++) {
        const ShOpKitEntry *by_char = sh_opkit_find(&reg, k_all_tier6[i].char_id, NULL);
        const ShOpKitEntry *by_chess_a = sh_opkit_find(&reg, NULL, k_all_tier6[i].chess_id);
        assert(by_char != NULL && by_char->fn != NULL);
        assert(by_chess_a != NULL && by_chess_a->fn == by_char->fn);
        assert(by_char->tier == 6);
        assert(by_char->default_skill_id != NULL && by_char->default_skill_id[0] != '\0');
        /* Normalized _b lookup should also match */
        char chess_b[64];
        snprintf(chess_b, sizeof(chess_b), "%s", k_all_tier6[i].chess_id);
        size_t len = strlen(chess_b);
        if (len >= 2 && chess_b[len - 1] == 'a') chess_b[len - 1] = 'b';
        const ShOpKitEntry *by_chess_b = sh_opkit_find(&reg, NULL, chess_b);
        assert(by_chess_b != NULL && by_chess_b->fn == by_char->fn);
    }
}

/* =========================================================================
 * Test 2: Full Matrix — All 20 Ops x S1/S2/S3 & Modules (300 ticks each)
 * ========================================================================= */

static void test_all_20_ops_s1_s2_s3_300_ticks(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_tier6(&reg);

    for (int32_t i = 0; i < 20; i++) {
        for (int32_t sk_idx = 0; sk_idx < 3; sk_idx++) {
            ShHookBus bus;
            ShKitRuntime *rt = NULL;
            ShBattle *b = make_battle((uint32_t)(6000 + i * 10 + sk_idx), &bus, &reg, &rt);

            /* Primary Tier 6 operator */
            int32_t op = add_op(b, 5, 4, k_all_tier6[i].ground, 2600.0, 800.0, 350.0,
                                k_all_tier6[i].dmg_type);
            /* Companion tank + companion caster in range for copy/inspire/heal/link */
            int32_t tank = add_op(b, 5, 5, true, 3200.0, 600.0, 600.0, SH_DMG_PHYS);
            int32_t caster = add_op(b, 4, 4, false, 1800.0, 900.0, 150.0, SH_DMG_ARTS);
            (void)tank;
            (void)caster;

            /* Mix of ground, elite, and flying enemies walking into range */
            add_enemy(b, 0.0, 5, 6, 5, 12, 12000.0, 260.0, 200.0, 20.0, 0.4, 2.0, SH_MOTION_GROUND, SH_RANK_ELITE);
            add_enemy(b, 0.1, 5, 7, 5, 12, 10000.0, 220.0, 150.0, 15.0, 0.4, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
            add_enemy(b, 0.2, 4, 6, 5, 12, 8000.0,  180.0, 100.0, 10.0, 0.5, 1.0, SH_MOTION_FLY,    SH_RANK_NORMAL);

            sh_battle_start(b);

            /* Injure tank slightly so healer skills trigger immediately */
            b->units[tank].hp = b->units[tank].s.max_hp * 0.5;
            b->units[tank].elem[SH_ELEM_BURN] = 300.0;

            assert(sh_kit_set_loadout(rt, op, k_all_tier6[i].char_id, k_all_tier6[i].chess_id,
                                      sk_idx, NULL, NULL, "mod_stage3", 3, 6, true));

            ShBlackboard sbb, tbb, mbb, tal[2];
            sh_bb_init(&sbb);
            sh_bb_set(&sbb, "sp_cost", 6.0);
            sh_bb_set(&sbb, "init_sp", 6.0);
            sh_bb_set(&sbb, "duration", 8.0);
            sh_bb_init(&tbb);
            sh_bb_set(&tbb, "sp", 1.0);
            sh_bb_set(&tbb, "damage_scale", 1.15);
            sh_bb_set(&tbb, "atk_scale_m", 0.10);
            sh_bb_set(&tbb, "attack_speed", 8.0);
            sh_bb_init(&mbb);
            sh_bb_set(&mbb, "damage_scale", 1.12);
            sh_bb_set(&mbb, "ep_damage_ratio", 0.12);
            sh_bb_set(&mbb, "sp_recovery_per_sec", 0.2);
            sh_bb_init(&tal[0]);
            sh_bb_init(&tal[1]);

            assert(sh_opkit_attach_unit(rt, op, k_all_tier6[i].char_id, k_all_tier6[i].chess_id,
                                        k_all_tier6[i].subprof, &sbb, &tbb, &mbb, tal, 2, NULL));
            assert(!rt->states[op].using_generic);

            for (int32_t tick = 0; tick < 300; tick++) {
                sh_battle_step(b);
            }
            assert_battle_sane(b);

            sh_opkit_detach_unit(rt, op);
            sh_kit_runtime_destroy(rt);
            sh_hooks_destroy(&bus);
            sh_battle_destroy(b);
        }
    }
}

/* =========================================================================
 * Test 3: Flagship Summon — Muelsyse Manifold Clone Copy + S3 DP/Buff
 * ========================================================================= */

static void test_flagship_mlyss_clone_copy(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_tier6(&reg);

    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(7001u, &bus, &reg, &rt);

    int32_t mlyss = add_op(b, 4, 4, false, 1600.0, 550.0, 150.0, SH_DMG_PHYS);
    int32_t ally = add_op(b, 5, 5, true, 3000.0, 900.0, 700.0, SH_DMG_PHYS);
    add_enemy(b, 0.0, 5, 6, 5, 12, 8000.0, 150.0, 100.0, 0.0, 0.3, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
    sh_battle_start(b);

    ShBlackboard sbb;
    sh_bb_init(&sbb);
    sh_bb_set(&sbb, "sp_cost", 10.0);
    sh_bb_set(&sbb, "init_sp", 10.0);
    sh_bb_set(&sbb, "cost", 15.0);
    sh_bb_set(&sbb, "atk", 0.8);
    sh_bb_set(&sbb, "duration", 10.0);

    assert(sh_kit_set_loadout(rt, mlyss, "char_249_mlyss", "chess_char_6_11_a", 2, NULL, NULL, NULL, 0, 1, false));
    assert(sh_opkit_attach_unit(rt, mlyss, "char_249_mlyss", "chess_char_6_11_a",
                                SH_SUBPROF_NONE, &sbb, NULL, NULL, NULL, 0, NULL));
    assert(sh_kit_set_loadout(rt, ally, "char_202_demkni", NULL, 0, NULL, NULL, NULL, 0, 1, false));

    double dp_before = b->players[0].dp;
    for (int32_t t = 0; t < 180; t++) sh_battle_step(b);
    assert_battle_sane(b);

    /* Verify Manifold Clone spawned and copied ally stats */
    assert(sh_kit_count_tokens(rt, mlyss, SH_TOK_CLONE_COPY) >= 1);
    bool found_copied = false;
    for (int32_t i = 0; i < b->ally_count; i++) {
        const ShTokenRuntime *tr = sh_token_find_runtime(&rt->tokens, b->ally_slots[i]);
        if (tr && tr->owner_slot == mlyss && tr->spec.archetype == SH_TOK_CLONE_COPY && tr->manifold_copied) {
            found_copied = true;
            assert(tr->manifold_copied_id == b->units[ally].id);
        }
    }
    assert(found_copied);
    /* Verify S3 generated DP */
    assert(b->players[0].dp > dp_before + 10.0);

    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * Test 4: Flagship Aura/Summon — Skadi2 Seaborn + Inspire + S3 True Tide
 * ========================================================================= */

static void test_flagship_skadi2_inspire_and_tide(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_tier6(&reg);

    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(7002u, &bus, &reg, &rt);

    int32_t skadi = add_op(b, 4, 4, false, 1500.0, 600.0, 200.0, SH_DMG_HEAL);
    int32_t ally = add_op(b, 5, 5, true, 2500.0, 500.0, 300.0, SH_DMG_PHYS);
    add_enemy(b, 0.0, 5, 6, 5, 12, 20000.0, 0.0, 2000.0, 90.0, 0.2, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
    sh_battle_start(b);

    ShBlackboard sbb;
    sh_bb_init(&sbb);
    sh_bb_set(&sbb, "sp_cost", 10.0);
    sh_bb_set(&sbb, "init_sp", 10.0);
    sh_bb_set(&sbb, "duration", 10.0);
    sh_bb_set(&sbb, "atk", 1.10);
    sh_bb_set(&sbb, "atk_scale", 0.70);
    sh_bb_set(&sbb, "hp_ratio", 0.05);

    assert(sh_kit_set_loadout(rt, skadi, "char_1012_skadi2", "chess_char_6_04_a", 2, NULL, NULL, NULL, 0, 1, false));
    assert(sh_opkit_attach_unit(rt, skadi, "char_1012_skadi2", "chess_char_6_04_a",
                                SH_SUBPROF_BARD, &sbb, NULL, NULL, NULL, 0, NULL));

    double base_ally_atk = sh_unit_stats(b, &b->units[ally])->atk;
    bool saw_inspire = false;
    bool saw_seaborn = false;
    bool saw_self_drain = false;
    for (int32_t t = 0; t < 180; t++) {
        sh_battle_step(b);
        if (sh_kit_count_tokens(rt, skadi, SH_TOK_SUMMON_RANGED) >= 1) saw_seaborn = true;
        if (sh_unit_stats(b, &b->units[ally])->atk > base_ally_atk + 300.0) saw_inspire = true;
        /* Skadi2 must never receive inspire herself */
        assert(!sh_kit_has_buff(b, skadi, "inspire"));
        if (b->units[skadi].hp < b->units[skadi].s.max_hp - 10.0) saw_self_drain = true;
    }
    assert_battle_sane(b);
    assert(saw_seaborn);
    assert(saw_inspire);
    assert(saw_self_drain);
    /* High-DEF/RES enemy must have taken significant S3 True damage */
    assert(b->enemy_count > 0 && b->units[b->enemy_slots[0]].hp < 18500.0);

    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * Test 5: Flagship Elemental Burst — Virtuosa/Cello Necrosis (Apoptosis) Burst
 * ========================================================================= */

static void test_flagship_cello_necrosis_burst(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_tier6(&reg);

    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(7003u, &bus, &reg, &rt);

    int32_t cello = add_op(b, 4, 4, false, 1800.0, 700.0, 150.0, SH_DMG_ARTS);
    add_enemy(b, 0.0, 5, 5, 5, 12, 25000.0, 0.0, 200.0, 20.0, 0.05, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
    sh_battle_start(b);

    ShBlackboard sbb, tal[2];
    sh_bb_init(&sbb);
    sh_bb_set(&sbb, "sp_cost", 3.0);
    sh_bb_set(&sbb, "init_sp", 3.0);
    sh_bb_set(&sbb, "atk_scale", 1.8);
    sh_bb_set(&sbb, "ep_damage_ratio", 1.2);
    sh_bb_init(&tal[0]);
    sh_bb_set(&tal[0], "ep_damage_ratio", 0.30);
    sh_bb_set(&tal[0], "sluggish", 0.6);
    sh_bb_init(&tal[1]);
    sh_bb_set(&tal[1], "ep_damage_scale", 1.30);
    sh_bb_set(&tal[1], "damage_scale", 1.10);

    assert(sh_kit_set_loadout(rt, cello, "char_245_cello", "chess_char_6_09_a", 0, NULL, NULL, NULL, 0, 1, false));
    assert(sh_opkit_attach_unit(rt, cello, "char_245_cello", "chess_char_6_09_a",
                                SH_SUBPROF_NONE, &sbb, NULL, NULL, tal, 2, NULL));

    bool saw_burst = false;
    for (int32_t t = 0; t < 240; t++) {
        sh_battle_step(b);
        if (b->enemy_count > 0 && unit_has_status(b, b->enemy_slots[0], SH_STATUS_APOPTOSIS_BURST)) {
            saw_burst = true;
        }
    }
    assert_battle_sane(b);
    assert(saw_burst);

    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * Test 6: Flagship Chain Bounce — Passenger S3 Storm + Multi-Target Chain
 * ========================================================================= */

static void test_flagship_pasngr_chain_storm(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_tier6(&reg);

    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(7004u, &bus, &reg, &rt);

    int32_t pasngr = add_op(b, 4, 4, false, 1800.0, 800.0, 150.0, SH_DMG_ARTS);
    /* 3 clustered enemies within chain bounce radius (1.7 tiles) */
    add_enemy(b, 0.0, 5, 5, 5, 12, 50000.0, 0.0, 100.0, 10.0, 0.05, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
    add_enemy(b, 0.0, 5, 6, 5, 12, 50000.0, 0.0, 100.0, 10.0, 0.05, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
    add_enemy(b, 0.0, 6, 5, 5, 12, 50000.0, 0.0, 100.0, 10.0, 0.05, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
    sh_battle_start(b);

    ShBlackboard sbb;
    sh_bb_init(&sbb);
    sh_bb_set(&sbb, "sp_cost", 10.0);
    sh_bb_set(&sbb, "init_sp", 10.0);
    sh_bb_set(&sbb, "duration", 4.0);
    sh_bb_set(&sbb, "interval", 0.5);
    sh_bb_set(&sbb, "atk_scale", 1.6);

    assert(sh_kit_set_loadout(rt, pasngr, "char_472_pasngr", "chess_char_6_05_a", 2, NULL, NULL, NULL, 0, 1, false));
    assert(sh_opkit_attach_unit(rt, pasngr, "char_472_pasngr", "chess_char_6_05_a",
                                SH_SUBPROF_CHAIN, &sbb, NULL, NULL, NULL, 0, NULL));

    bool saw_sluggish = false;
    for (int32_t t = 0; t < 180; t++) {
        sh_battle_step(b);
        for (int32_t i = 0; i < b->enemy_count; i++) {
            if (unit_has_status(b, b->enemy_slots[i], SH_STATUS_SLUGGISH)) saw_sluggish = true;
        }
    }
    assert_battle_sane(b);
    assert(saw_sluggish);

    int32_t damaged_cnt = b->killed;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        if (b->units[b->enemy_slots[i]].hp < 49500.0) damaged_cnt++;
    }
    assert(damaged_cnt == 3);

    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * Test 7: Flagship Ammo Skills — Lemuen S3 Bombardment & Angel2 S2 Steal/Radio
 * ========================================================================= */

static void test_flagship_ammo_lemuen_and_angel2(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_tier6(&reg);

    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(7005u, &bus, &reg, &rt);

    int32_t lem = add_op(b, 4, 4, false, 1800.0, 900.0, 150.0, SH_DMG_PHYS);
    int32_t ang = add_op(b, 5, 4, false, 2000.0, 750.0, 150.0, SH_DMG_PHYS);
    int32_t ally = add_op(b, 5, 5, true, 3000.0, 500.0, 500.0, SH_DMG_PHYS);
    add_enemy(b, 0.0, 5, 6, 5, 12, 30000.0, 0.0, 100.0, 0.0, 0.05, 1.0, SH_MOTION_GROUND, SH_RANK_ELITE);
    sh_battle_start(b);

    ShBlackboard sbb_l, sbb_a;
    sh_bb_init(&sbb_l);
    sh_bb_set(&sbb_l, "sp_cost", 5.0);
    sh_bb_set(&sbb_l, "init_sp", 5.0);
    sh_bb_set(&sbb_l, "attack@trigger_time", 4.0);
    sh_bb_set(&sbb_l, "attack@aim_interval", 0.25);
    sh_bb_set(&sbb_l, "attack@proj_atk_scale_1", 3.5);

    sh_bb_init(&sbb_a);
    sh_bb_set(&sbb_a, "sp_cost", 5.0);
    sh_bb_set(&sbb_a, "init_sp", 5.0);
    sh_bb_set(&sbb_a, "attack@trigger_time", 6.0);
    sh_bb_set(&sbb_a, "steal", 35.0);
    sh_bb_set(&sbb_a, "shield_max_hp_ratio", 0.5);
    sh_bb_set(&sbb_a, "shield_max_duration", 20.0);

    assert(sh_kit_set_loadout(rt, lem, "char_4193_lemuen", "chess_char_6_01_a", 2, NULL, NULL, NULL, 0, 1, false));
    assert(sh_opkit_attach_unit(rt, lem, "char_4193_lemuen", "chess_char_6_01_a",
                                SH_SUBPROF_NONE, &sbb_l, NULL, NULL, NULL, 0, NULL));
    assert(sh_kit_set_loadout(rt, ang, "char_1041_angel2", "chess_char_6_13_a", 1, NULL, NULL, NULL, 0, 1, false));
    assert(sh_opkit_attach_unit(rt, ang, "char_1041_angel2", "chess_char_6_13_a",
                                SH_SUBPROF_NONE, &sbb_a, NULL, NULL, NULL, 0, NULL));

    bool saw_barrier = false;
    bool saw_steal = false;
    for (int32_t t = 0; t < 240; t++) {
        sh_battle_step(b);
        if (sh_kit_has_buff(b, ang, "angel2:barrier")) saw_barrier = true;
        if (sh_kit_has_buff(b, ally, "angel2:stolen")) saw_steal = true;
    }
    assert_battle_sane(b);
    assert(saw_barrier);
    assert(saw_steal);
    /* Lemuen bombardment + Angel2 ammo burst must have heavily damaged or killed elite enemy */
    assert(b->killed >= 1 || (b->enemy_count > 0 && b->units[b->enemy_slots[0]].hp < 18000.0));

    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * Test 8: Flagship Virtual Drones (Whitw2 S3) + Blkkgt S3 Flurry + Lumen Cleanse
 * ========================================================================= */

static void test_flagship_whitw2_blkkgt_lumen(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_tier6(&reg);

    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(7006u, &bus, &reg, &rt);

    int32_t w2 = add_op(b, 4, 4, false, 1800.0, 700.0, 150.0, SH_DMG_ARTS);
    int32_t dgb = add_op(b, 5, 5, true, 2800.0, 750.0, 350.0, SH_DMG_PHYS);
    int32_t lum = add_op(b, 4, 5, false, 1700.0, 600.0, 150.0, SH_DMG_HEAL);
    add_enemy(b, 0.0, 5, 6, 5, 12, 35000.0, 0.0, 200.0, 10.0, 0.05, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
    sh_battle_start(b);

    ShBlackboard sbb;
    sh_bb_init(&sbb);
    sh_bb_set(&sbb, "sp_cost", 4.0);
    sh_bb_set(&sbb, "init_sp", 4.0);
    sh_bb_set(&sbb, "duration", 10.0);

    assert(sh_kit_set_loadout(rt, w2,  "char_1038_whitw2", "chess_char_6_18_a", 2, NULL, NULL, NULL, 0, 1, false));
    assert(sh_opkit_attach_unit(rt, w2, "char_1038_whitw2", "chess_char_6_18_a",
                                SH_SUBPROF_DRONE, &sbb, NULL, NULL, NULL, 0, NULL));
    assert(sh_kit_set_loadout(rt, dgb, "char_4116_blkkgt", "chess_char_6_19_a", 2, NULL, NULL, NULL, 0, 1, false));
    assert(sh_opkit_attach_unit(rt, dgb, "char_4116_blkkgt", "chess_char_6_19_a",
                                SH_SUBPROF_NONE, &sbb, NULL, NULL, NULL, 0, NULL));
    assert(sh_kit_set_loadout(rt, lum, "char_4042_lumen", "chess_char_6_14_a", 2, NULL, NULL, NULL, 0, 1, false));
    assert(sh_opkit_attach_unit(rt, lum, "char_4042_lumen", "chess_char_6_14_a",
                                SH_SUBPROF_MEDIC, &sbb, NULL, NULL, NULL, 0, NULL));

    /* Injure and stun Degenbrecher before her S3 starts so Lumen S3 triggers and cleanses her */
    b->units[dgb].hp = 2000.0;
    sh_kit_apply_status(b, dgb, -1, SH_STATUS_STUN, 10.0, 0.0);
    assert(sh_kit_has_abnormal(b, &b->units[dgb]));

    bool saw_cleansed = false;
    bool saw_resist = false;
    bool saw_dgb_invuln = false;
    for (int32_t t = 0; t < 240; t++) {
        sh_battle_step(b);
        if (!sh_kit_has_abnormal(b, &b->units[dgb])) saw_cleansed = true;
        if (unit_has_status(b, dgb, SH_STATUS_RESIST)) saw_resist = true;
        if (sh_kit_has_buff(b, dgb, "blkkgt:slashes")) saw_dgb_invuln = true;
    }
    assert_battle_sane(b);
    assert(saw_cleansed);
    assert(saw_resist);
    assert(saw_dgb_invuln);
    assert(b->killed >= 1 || (b->enemy_count > 0 && b->units[b->enemy_slots[0]].hp < 25000.0));

    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * Test 9: Flagship Burn/True/Veil — Yu S3 Wall, Siege2/Nearl2 Summons, Agoat2 Veil
 * ========================================================================= */

static void test_flagship_yu_siege2_nearl2_agoat2(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_tier6(&reg);

    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(7007u, &bus, &reg, &rt);

    int32_t yu = add_op(b, 5, 5, true, 4000.0, 700.0, 700.0, SH_DMG_PHYS);
    int32_t s2 = add_op(b, 4, 5, true, 3000.0, 800.0, 400.0, SH_DMG_ARTS);
    int32_t n2 = add_op(b, 6, 5, true, 3200.0, 900.0, 400.0, SH_DMG_PHYS);
    int32_t ag = add_op(b, 4, 4, false, 1800.0, 650.0, 150.0, SH_DMG_HEAL);
    add_enemy(b, 0.0, 5, 6, 5, 12, 40000.0, 200.0, 500.0, 50.0, 0.25, 1.0, SH_MOTION_GROUND, SH_RANK_ELITE);
    sh_battle_start(b);

    ShBlackboard sbb;
    sh_bb_init(&sbb);
    sh_bb_set(&sbb, "sp_cost", 4.0);
    sh_bb_set(&sbb, "init_sp", 4.0);
    sh_bb_set(&sbb, "duration", 12.0);
    sh_bb_set(&sbb, "atk_scale", 5.0);

    assert(sh_kit_set_loadout(rt, yu, "char_2026_yu",     "chess_char_6_03_a", 2, NULL, NULL, NULL, 0, 1, false));
    assert(sh_opkit_attach_unit(rt, yu, "char_2026_yu",     "chess_char_6_03_a", SH_SUBPROF_NONE,  &sbb, NULL, NULL, NULL, 0, NULL));
    assert(sh_kit_set_loadout(rt, s2, "char_1019_siege2", "chess_char_6_07_a", 2, NULL, NULL, NULL, 0, 1, false));
    assert(sh_opkit_attach_unit(rt, s2, "char_1019_siege2", "chess_char_6_07_a", SH_SUBPROF_NONE,  &sbb, NULL, NULL, NULL, 0, NULL));
    assert(sh_kit_set_loadout(rt, n2, "char_1014_nearl2", "chess_char_6_17_a", 2, NULL, NULL, NULL, 0, 1, false));
    assert(sh_opkit_attach_unit(rt, n2, "char_1014_nearl2", "chess_char_6_17_a", SH_SUBPROF_NONE,  &sbb, NULL, NULL, NULL, 0, NULL));
    assert(sh_kit_set_loadout(rt, ag, "char_1016_agoat2", "chess_char_6_20_a", 1, NULL, NULL, NULL, 0, 1, false));
    assert(sh_opkit_attach_unit(rt, ag, "char_1016_agoat2", "chess_char_6_20_a", SH_SUBPROF_MEDIC, &sbb, NULL, NULL, NULL, 0, NULL));

    b->units[yu].hp = b->units[yu].s.max_hp * 0.7;

    bool saw_vlion = false;
    bool saw_sword = false;
    bool saw_ash = false;
    for (int32_t t = 0; t < 240; t++) {
        sh_battle_step(b);
        if (sh_kit_count_tokens(rt, s2, SH_TOK_SUMMON_MELEE) >= 1) saw_vlion = true;
        if (sh_kit_count_tokens(rt, n2, SH_TOK_SUMMON_MELEE) >= 1) saw_sword = true;
        if (sh_kit_has_buff(b, yu, "agoat2:ash")) saw_ash = true;
    }
    assert_battle_sane(b);
    assert(saw_vlion);
    assert(saw_sword);
    assert(saw_ash);

    /* Verify Agoat2 S2 Elemental Veil blocks incoming elemental injury on Yu */
    double burn_before = b->units[yu].elem[SH_ELEM_BURN];
    sh_kit_deal_elem(b, -1, yu, SH_ELEM_BURN, 200.0, 0.0, SH_DMG_ELEMENTAL, NULL);
    assert(b->units[yu].elem[SH_ELEM_BURN] <= burn_before + 1.0);

    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

int main(void) {
    printf("Running Tier 6 Flagship Operator Kit Tests (20/20 operators)...\n");
    RUN_TEST(test_tier6_registry_all_20);
    RUN_TEST(test_all_20_ops_s1_s2_s3_300_ticks);
    RUN_TEST(test_flagship_mlyss_clone_copy);
    RUN_TEST(test_flagship_skadi2_inspire_and_tide);
    RUN_TEST(test_flagship_cello_necrosis_burst);
    RUN_TEST(test_flagship_pasngr_chain_storm);
    RUN_TEST(test_flagship_ammo_lemuen_and_angel2);
    RUN_TEST(test_flagship_whitw2_blkkgt_lumen);
    RUN_TEST(test_flagship_yu_siege2_nearl2_agoat2);
    printf("ALL %d TIER 6 TEST SUITES PASSED!\n", g_tests_passed);
    return 0;
}
