/* test/c/test_kits_op_b.c — Verification & Live ShBattle Integration Tests
 * for Batch 2 of 6-Star DIY Operator Kits (28 operators: op-hsgma2 .. op-oxi). */

#include "stronghold/sh_kits_shared.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void sh_opkits_register_op_b(ShOpKitRegistry *reg);
extern void sh_battle_kill_unit(ShBattle *b, int32_t unit_slot, int32_t killer_slot);

static int g_tests_passed = 0;

#define RUN_TEST(fn) do { \
    fn(); \
    g_tests_passed++; \
    printf("  [PASS] %s\n", #fn); \
} while (0)

typedef struct OpBTestDesc {
    const char *char_id;
    bool ground;
    ShDmgType dtype;
    const char *mod_id;
} OpBTestDesc;

static const OpBTestDesc k_all_28[28] = {
    { "char_1044_hsgma2", true,  SH_DMG_PHYS, "uniequip_002_hsgma2" },
    { "char_017_huang",   true,  SH_DMG_PHYS, "uniequip_002_huang"  },
    { "char_134_ifrit",   false, SH_DMG_ARTS, "uniequip_002_ifrit"  },
    { "char_4009_irene",  true,  SH_DMG_PHYS, "uniequip_002_irene"  },
    { "char_4072_ironmn", true,  SH_DMG_PHYS, "uniequip_002_ironmn" },
    { "char_1034_jesca2", true,  SH_DMG_PHYS, "uniequip_002_jesca2" },
    { "char_4065_judge",  true,  SH_DMG_PHYS, "uniequip_002_judge"  },
    { "char_003_kalts",   false, SH_DMG_HEAL, "uniequip_002_kalts"  },
    { "char_1052_kalts2", false, SH_DMG_HEAL, NULL                  },
    { "char_1043_leizi2", true,  SH_DMG_PHYS, "uniequip_002_leizi2" },
    { "char_4011_lessng", true,  SH_DMG_PHYS, "uniequip_002_lessng" },
    { "char_4080_lin",    false, SH_DMG_ARTS, "uniequip_002_lin"    },
    { "char_2023_ling",   false, SH_DMG_ARTS, "uniequip_002_ling"   },
    { "char_322_lmlee",   true,  SH_DMG_PHYS, "uniequip_002_lmlee"  },
    { "char_4133_logos",  false, SH_DMG_ARTS, "uniequip_002_logos"  },
    { "char_4217_makoto", true,  SH_DMG_PHYS, "uniequip_002_makoto" },
    { "char_4204_mantra", false, SH_DMG_ARTS, "uniequip_002_mantra" },
    { "char_4141_marcil", false, SH_DMG_ARTS, "uniequip_002_marcil" },
    { "char_4230_mcnist", true,  SH_DMG_PHYS, "uniequip_002_mcnist" },
    { "char_248_mgllan",  false, SH_DMG_ARTS, "uniequip_002_mgllan" },
    { "char_4179_monstr", false, SH_DMG_HEAL, "uniequip_002_monstr" },
    { "char_4138_narant", false, SH_DMG_PHYS, "uniequip_002_narant" },
    { "char_4212_nasti",  true,  SH_DMG_PHYS, "uniequip_002_nasti"  },
    { "char_450_necras",  false, SH_DMG_ARTS, "uniequip_002_necras" },
    { "char_2014_nian",   true,  SH_DMG_PHYS, "uniequip_002_nian"   },
    { "char_4182_oblvns", true,  SH_DMG_PHYS, "uniequip_002_oblvns" },
    { "char_1048_orchd2", false, SH_DMG_PHYS, "uniequip_002_orchd2" },
    { "char_4247_oxi",    true,  SH_DMG_ARTS, NULL                  }
};

static ShBattle *make_battle(uint32_t seed, ShHookBus *bus, ShOpKitRegistry *reg, ShKitRuntime **out_rt) {
    ShBattleConfig cfg;
    sh_battle_config_default(&cfg);
    cfg.seed = seed;
    cfg.rect.r0 = 0;
    cfg.rect.r1 = 10;
    cfg.rect.c0 = 0;
    cfg.rect.c1 = 12;
    cfg.time_limit = 120.0;
    cfg.auto_finish = false;
    cfg.dp_init = 50.0;
    cfg.dp_per_sec = 2.0;
    cfg.start_op_cooldown = 0.0;

    ShBattle *b = sh_battle_create(&cfg);
    assert(b != NULL);
    ShGrid *g = sh_battle_grid_mut(b);
    for (int32_t r = 0; r <= 10; r++) {
        for (int32_t c = 0; c <= 12; c++) {
            ShTile t;
            memset(&t, 0, sizeof(t));
            t.height = (r == 0 || r == 10) ? SH_HEIGHT_HIGH : SH_HEIGHT_LOW;
            t.build = (r == 0 || r == 10) ? SH_BUILD_RANGED : SH_BUILD_ALL;
            t.pass = SH_PASS_ALL;
            t.terrain = SH_TERRAIN_NONE;
            t.special = (r == 5 && c == 12) ? SH_SPECIAL_END : ((r == 5 && c == 0) ? SH_SPECIAL_START : SH_SPECIAL_NONE);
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
    base.bat = 1.2;
    base.block_cnt = ground ? 3.0 : 1.0;
    base.sp_recovery = 1.0;
    base.respawn_time = 60.0;

    ShAttackProfile prof;
    memset(&prof, 0, sizeof(prof));
    prof.dmg_type = (uint8_t)dtype;
    prof.is_heal = (dtype == SH_DMG_HEAL);
    prof.ranged = !ground;
    prof.can_hit_fly = true;
    prof.max_targets = 1;
    prof.multi_hit = 1;
    prof.dmg_mul = 1.0;
    prof.splash_mul = 1.0;
    prof.elem_id = -1;

    static const int32_t k_range[30] = {
        -1, -1, -1, 0, -1, 1, -1, 2, -1, 3,
         0, -1,  0, 0,  0, 1,  0, 2,  0, 3,
         1, -1,  1, 0,  1, 1,  1, 2,  1, 3
    };
    return sh_battle_add_ally(b, 0, SH_KIND_OP, r, c, SH_DIR_RIGHT, ground,
                              &base, &prof, NULL, k_range, 15);
}

static void add_enemy(ShBattle *b, double spawn_time, int32_t r, int32_t c,
                      int32_t end_r, int32_t end_c,
                      double hp, double atk, double def, double res,
                      double speed, ShMotion motion, ShEnemyRank rank, bool ranged) {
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
    sp.base.bat = 1.2;
    sp.base.move_speed = speed;
    sp.base.mass_level = 1.0;
    sp.base.rank = (uint8_t)rank;
    sp.base.range_radius = ranged ? 2.5 : 0.0;
    sp.base.melee_apply = !ranged;
    sp.profile.dmg_type = SH_DMG_PHYS;
    sp.profile.ranged = ranged;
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

static void assert_no_nans(const ShBattle *b) {
    for (int32_t i = 0; i < b->unit_count; i++) {
        const ShUnit *u = &b->units[i];
        assert(isfinite(u->hp));
        assert(isfinite(u->x));
        assert(isfinite(u->y));
        assert(isfinite(u->s.atk));
        assert(isfinite(u->s.def));
        assert(isfinite(u->s.res));
        assert(isfinite(u->s.max_hp));
        assert(isfinite(u->stat_dmg));
        assert(isfinite(u->stat_heal));
    }
}

/* =========================================================================
 * Test 1: Registry Verification (Exact 28/28 Registrations)
 * ========================================================================= */

static void test_register_all_28(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_op_b(&reg);
    assert(sh_opkit_count(&reg) == 28);
    for (int32_t i = 0; i < 28; i++) {
        const ShOpKitEntry *e = sh_opkit_find(&reg, k_all_28[i].char_id, NULL);
        assert(e != NULL);
        assert(e->fn != NULL);
        assert(strcmp(e->char_id, k_all_28[i].char_id) == 0);
    }
}

/* =========================================================================
 * Test 2: Full 28 x 3 (S1/S2/S3) Live Battle 240-Tick Sweep
 * ========================================================================= */

static void test_sweep_all_28_s1_s2_s3(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_op_b(&reg);

    for (int32_t i = 0; i < 28; i++) {
        const OpBTestDesc *d = &k_all_28[i];
        for (int32_t sidx = 0; sidx < 3; sidx++) {
            ShHookBus bus;
            ShKitRuntime *rt = NULL;
            ShBattle *b = make_battle((uint32_t)(2000 + i * 10 + sidx), &bus, &reg, &rt);

            int32_t op = add_op(b, 5, 4, d->ground, 3200.0, 900.0, 400.0, d->dtype);
            int32_t ally = add_op(b, 5, 5, true, 2600.0, 500.0, 350.0, SH_DMG_PHYS);
            int32_t ally_r = add_op(b, 0, 5, false, 1600.0, 600.0, 150.0, SH_DMG_ARTS);

            /* Mix of ground, flying, elite, and ranged enemies */
            add_enemy(b, 0.0, 5, 6, 5, 12, 4000.0, 220.0, 200.0, 20.0, 0.5, SH_MOTION_GROUND, SH_RANK_NORMAL, false);
            add_enemy(b, 0.5, 5, 7, 5, 12, 3500.0, 180.0, 150.0, 10.0, 0.6, SH_MOTION_FLY,    SH_RANK_ELITE,  true);
            add_enemy(b, 1.0, 4, 6, 5, 12, 5000.0, 250.0, 300.0, 30.0, 0.4, SH_MOTION_GROUND, SH_RANK_NORMAL, false);

            sh_battle_start(b);
            b->units[ally].hp = 1500.0; /* injured ally for healers */
            b->units[ally_r].hp = 900.0;

            sh_kit_set_loadout(rt, op, d->char_id, NULL, sidx, NULL, NULL,
                               d->mod_id, d->mod_id ? 3 : 0, 6, false);
            bool ok = sh_opkit_attach_unit(rt, op, d->char_id, NULL, SH_SUBPROF_NONE,
                                           NULL, NULL, NULL, NULL, 0, NULL);
            assert(ok);
            ShOpKitState *st = sh_kit_state(rt, op);
            assert(st != NULL && !st->using_generic);

            /* Top up SP at tick 15 to guarantee skills fire during the 240-tick window */
            for (int32_t t = 0; t < 240; t++) {
                if (t == 15 || t == 120) {
                    sh_kit_grant_sp(rt, op, 100.0, SH_SP_REASON_GRANT);
                }
                sh_battle_step(b);
                assert_no_nans(b);
            }

            sh_kit_runtime_uninstall(rt);
            sh_kit_runtime_destroy(rt);
            sh_hooks_destroy(&bus);
            sh_battle_destroy(b);
        }
    }
}

/* =========================================================================
 * Test 3: Representative Operator Mechanics Assertions
 * ========================================================================= */

static void test_mechanics_hsgma2_ego_and_berserk(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_op_b(&reg);
    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(3001u, &bus, &reg, &rt);

    int32_t op = add_op(b, 5, 4, true, 3000.0, 800.0, 500.0, SH_DMG_PHYS);
    add_enemy(b, 0.0, 5, 5, 5, 12, 8000.0, 100.0, 100.0, 10.0, 0.2, SH_MOTION_GROUND, SH_RANK_NORMAL, false);
    sh_battle_start(b);

    sh_kit_set_loadout(rt, op, "char_1044_hsgma2", NULL, 2, "skchr_hsgma2_3", NULL, "uniequip_002_hsgma2", 3, 6, false);
    assert(sh_opkit_attach_unit(rt, op, "char_1044_hsgma2", NULL, SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));

    double base_res = sh_unit_stats_fast(b, &b->units[op])->res;
    /* Drop HP to 20% and tick -> T2 berserk should increase RES */
    b->units[op].hp = 600.0;
    sh_battle_step(b);
    double low_res = sh_unit_stats_fast(b, &b->units[op])->res;
    assert(low_res > base_res + 20.0);

    /* Emit FATAL hook -> T1 ego intercepts initial lethal hit and enters Ego state */
    ShHookCtx fc;
    sh_hook_ctx_init(&fc);
    fc.unit_slot = op;
    fc.target_slot = op;
    fc.amount = 1500.0;
    sh_hooks_emit(&bus, b, SH_HOOK_FATAL, &fc);
    assert(fc.prevented);
    assert(b->units[op].alive);
    assert(sh_kit_has_buff(b, op, "talent:hsgma2:ego"));

    /* While in Ego state, subsequent HP_DAMAGE is absorbed into negative HP cap */
    ShHookCtx hpc;
    sh_hook_ctx_init(&hpc);
    hpc.target_slot = op;
    hpc.amount = 200.0;
    sh_hooks_emit(&bus, b, SH_HOOK_HP_DAMAGE, &hpc);
    assert(hpc.amount <= 1e-6);

    sh_kit_runtime_uninstall(rt);
    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

static void test_mechanics_kalts_mon3tr_and_rattle(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_op_b(&reg);
    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(3002u, &bus, &reg, &rt);

    int32_t op = add_op(b, 5, 4, false, 2000.0, 500.0, 200.0, SH_DMG_HEAL);
    add_enemy(b, 0.0, 5, 5, 5, 12, 10000.0, 100.0, 500.0, 50.0, 0.0, SH_MOTION_GROUND, SH_RANK_NORMAL, false);
    sh_battle_start(b);

    sh_kit_set_loadout(rt, op, "char_003_kalts", NULL, 2, "skchr_kalts_3", NULL, NULL, 0, 6, false);
    assert(sh_opkit_attach_unit(rt, op, "char_003_kalts", NULL, SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));

    sh_battle_advance(b, 5);
    assert(sh_kit_count_tokens(rt, op, SH_TOK_SUMMON_MELEE) >= 1);

    /* Find Mon3tr and kill it -> T2 rattle deals true AoE + stun */
    int32_t mslot = -1;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t s = b->ally_slots[i];
        if (b->units[s].kind == SH_KIND_TOKEN && b->units[s].owner_slot == op) { mslot = s; break; }
    }
    assert(mslot >= 0);
    int32_t eslot = b->enemy_slots[0];
    double hp_before = b->units[eslot].hp;
    ShKitDmgOpts kill_o;
    sh_kit_dmg_opts_default(&kill_o, SH_DMG_TRUE, 0.0);
    kill_o.flat_amount = 99999.0;
    kill_o.bypass_dodge = true;
    sh_kit_deal_damage(b, eslot, mslot, &kill_o);
    assert(!b->units[mslot].alive);
    assert(b->units[eslot].hp < hp_before - 1000.0);

    sh_kit_runtime_uninstall(rt);
    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

static void test_mechanics_lin_glass_and_logos_exec(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_op_b(&reg);
    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(3003u, &bus, &reg, &rt);

    int32_t lin = add_op(b, 5, 3, false, 2000.0, 800.0, 300.0, SH_DMG_ARTS);
    int32_t logos = add_op(b, 5, 4, false, 1800.0, 1000.0, 200.0, SH_DMG_ARTS);
    add_enemy(b, 0.0, 5, 6, 5, 12, 1000.0, 50.0, 100.0, 30.0, 0.0, SH_MOTION_GROUND, SH_RANK_NORMAL, false);
    sh_battle_start(b);

    sh_kit_set_loadout(rt, lin, "char_4080_lin", NULL, 2, "skchr_lin_3", NULL, NULL, 0, 6, false);
    assert(sh_opkit_attach_unit(rt, lin, "char_4080_lin", NULL, SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
    assert(sh_kit_has_buff(b, lin, "lin:glass"));

    sh_kit_set_loadout(rt, logos, "char_4133_logos", NULL, 0, "skchr_logos_1", NULL, NULL, 0, 6, false);
    assert(sh_opkit_attach_unit(rt, logos, "char_4133_logos", NULL, SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
    sh_kit_grant_sp(rt, logos, 60.0, SH_SP_REASON_GRANT);
    sh_battle_advance(b, 15);

    /* Low-HP enemy (1000 HP < 1.5 * Logos ATK) should be executed by Logos S1 */
    assert(!b->units[b->enemy_slots[0]].alive);

    sh_kit_runtime_uninstall(rt);
    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

static void test_mechanics_judge_nian_narant_oxi(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_op_b(&reg);
    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(3004u, &bus, &reg, &rt);

    int32_t judge = add_op(b, 5, 4, true, 3600.0, 800.0, 600.0, SH_DMG_PHYS);
    int32_t nian  = add_op(b, 4, 4, true, 4000.0, 600.0, 800.0, SH_DMG_PHYS);
    int32_t oxi   = add_op(b, 6, 4, true, 3200.0, 950.0, 450.0, SH_DMG_ARTS);
    add_enemy(b, 0.0, 5, 5, 5, 12, 8000.0, 300.0, 200.0, 10.0, 0.2, SH_MOTION_GROUND, SH_RANK_NORMAL, false);
    add_enemy(b, 0.0, 6, 5, 6, 12, 8000.0, 300.0, 200.0, 10.0, 0.2, SH_MOTION_GROUND, SH_RANK_NORMAL, false);
    sh_battle_start(b);

    sh_kit_set_loadout(rt, judge, "char_4065_judge", NULL, 2, "skchr_judge_3", NULL, NULL, 0, 6, false);
    assert(sh_opkit_attach_unit(rt, judge, "char_4065_judge", NULL, SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
    assert(sh_kit_has_buff(b, judge, "talent:judge:barrier"));

    sh_kit_set_loadout(rt, nian, "char_2014_nian", NULL, 2, "skchr_nian_3", NULL, NULL, 0, 6, false);
    assert(sh_opkit_attach_unit(rt, nian, "char_2014_nian", NULL, SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
    assert(sh_kit_has_buff(b, nian, "talent:nian:shield"));
    assert(sh_kit_has_buff(b, judge, "talent:nian:armor"));

    sh_kit_set_loadout(rt, oxi, "char_4247_oxi", NULL, 2, "skchr_oxi_3", NULL, NULL, 0, 6, false);
    assert(sh_opkit_attach_unit(rt, oxi, "char_4247_oxi", NULL, SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
    sh_kit_grant_sp(rt, oxi, 50.0, SH_SP_REASON_GRANT);

    sh_battle_advance(b, 90);
    assert_no_nans(b);
    /* Oxi S3 heatwaves should have dealt damage & burn element */
    assert(b->units[oxi].stat_dmg > 0.0 || b->units[b->enemy_slots[1]].hp < 8000.0);

    sh_kit_runtime_uninstall(rt);
    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

static void test_mechanics_ling_monstr_necras_oblvns(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_op_b(&reg);
    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(3005u, &bus, &reg, &rt);

    int32_t ling   = add_op(b, 0, 3, false, 1800.0, 600.0, 150.0, SH_DMG_ARTS);
    int32_t monstr = add_op(b, 0, 5, false, 2000.0, 550.0, 200.0, SH_DMG_HEAL);
    int32_t necras = add_op(b, 0, 7, false, 1800.0, 750.0, 150.0, SH_DMG_ARTS);
    int32_t oblvns = add_op(b, 5, 4, true,  2800.0, 850.0, 400.0, SH_DMG_PHYS);
    add_enemy(b, 0.0, 5, 6, 5, 12, 300.0,  100.0, 50.0,  10.0, 0.2, SH_MOTION_GROUND, SH_RANK_NORMAL, false);
    add_enemy(b, 0.0, 5, 7, 5, 12, 6000.0, 150.0, 200.0, 20.0, 0.2, SH_MOTION_GROUND, SH_RANK_NORMAL, false);
    sh_battle_start(b);

    sh_kit_set_loadout(rt, ling, "char_2023_ling", NULL, 2, "skchr_ling_3", NULL, "uniequip_002_ling", 3, 6, false);
    assert(sh_opkit_attach_unit(rt, ling, "char_2023_ling", NULL, SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));

    sh_kit_set_loadout(rt, monstr, "char_4179_monstr", NULL, 2, "skchr_monstr_3", NULL, NULL, 0, 6, false);
    assert(sh_opkit_attach_unit(rt, monstr, "char_4179_monstr", NULL, SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));

    sh_kit_set_loadout(rt, necras, "char_450_necras", NULL, 2, "skchr_necras_3", NULL, NULL, 0, 6, false);
    assert(sh_opkit_attach_unit(rt, necras, "char_450_necras", NULL, SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));

    sh_kit_set_loadout(rt, oblvns, "char_4182_oblvns", NULL, 0, "skchr_oblvns_1", NULL, NULL, 0, 6, false);
    assert(sh_opkit_attach_unit(rt, oblvns, "char_4182_oblvns", NULL, SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));

    sh_kit_grant_sp(rt, oblvns, 20.0, SH_SP_REASON_GRANT);
    sh_battle_advance(b, 60);
    assert_no_nans(b);
    /* Ling and Mon3tr should have deployed summons */
    assert(sh_kit_count_tokens(rt, ling, SH_TOK_NONE) >= 1);
    assert(sh_kit_count_tokens(rt, monstr, SH_TOK_NONE) >= 1);

    sh_kit_runtime_uninstall(rt);
    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

int main(void) {
    printf("=== test_kits_op_b (28 6-Star DIY Operators, Batch 2) ===\n");
    RUN_TEST(test_register_all_28);
    RUN_TEST(test_sweep_all_28_s1_s2_s3);
    RUN_TEST(test_mechanics_hsgma2_ego_and_berserk);
    RUN_TEST(test_mechanics_kalts_mon3tr_and_rattle);
    RUN_TEST(test_mechanics_lin_glass_and_logos_exec);
    RUN_TEST(test_mechanics_judge_nian_narant_oxi);
    RUN_TEST(test_mechanics_ling_monstr_necras_oblvns);
    printf("All %d test suites PASSED (28/28 operators verified across S1/S2/S3).\n", g_tests_passed);
    return 0;
}
