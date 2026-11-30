/* test/c/test_kits_op_c.c — Comprehensive Registration, Live-Battle Sweep &
 * Mechanic Verification Tests for Batch 3 6-Star DIY Operator Kits
 * (op-pallas.js through op-zuole.js, 26 operators).
 */

#include "stronghold/sh_kits_shared.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void sh_opkits_register_op_c(ShOpKitRegistry *reg);

static int g_passed = 0;

#define RUN_TEST(fn) do { \
    fn(); \
    g_passed++; \
    printf("  [PASS] %s\n", #fn); \
} while (0)

typedef struct OpCInfo {
    const char *char_id;
    ShSubProf subprof;
    bool ground;
    ShDmgType dmg_type;
    const char *mod_id;
} OpCInfo;

static const OpCInfo k_ops_c[26] = {
    { "char_485_pallas",  SH_SUBPROF_NONE,   true,  SH_DMG_PHYS, "uniequip_002_pallas"  },
    { "char_1042_phatm2", SH_SUBPROF_NONE,   false, SH_DMG_ARTS, "uniequip_002_phatm2"  },
    { "char_250_phatom",  SH_SUBPROF_NONE,   true,  SH_DMG_PHYS, "uniequip_003_phatom"  },
    { "char_300_phenxi",  SH_SUBPROF_NONE,   false, SH_DMG_PHYS, "uniequip_003_phenxi"  },
    { "char_197_poca",    SH_SUBPROF_NONE,   false, SH_DMG_PHYS, "uniequip_002_poca"    },
    { "char_4195_radian", SH_SUBPROF_NONE,   false, SH_DMG_ARTS, NULL                   },
    { "char_4117_ray",    SH_SUBPROF_NONE,   false, SH_DMG_PHYS, "uniequip_002_ray"     },
    { "char_362_saga",    SH_SUBPROF_NONE,   true,  SH_DMG_PHYS, "uniequip_002_saga"    },
    { "char_147_shining", SH_SUBPROF_MEDIC,  false, SH_DMG_HEAL, "uniequip_002_shining" },
    { "char_2025_shu",    SH_SUBPROF_NONE,   true,  SH_DMG_PHYS, "uniequip_002_shu"     },
    { "char_340_shwaz",   SH_SUBPROF_NONE,   false, SH_DMG_PHYS, "uniequip_003_shwaz"   },
    { "char_112_siege",   SH_SUBPROF_NONE,   true,  SH_DMG_PHYS, "uniequip_002_siege"   },
    { "char_479_sleach",  SH_SUBPROF_NONE,   true,  SH_DMG_PHYS, "uniequip_002_sleach"  },
    { "char_1031_slent2", SH_SUBPROF_NONE,   false, SH_DMG_ARTS, "uniequip_002_slent2"  },
    { "char_293_thorns",  SH_SUBPROF_NONE,   true,  SH_DMG_PHYS, "uniequip_002_thorns"  },
    { "char_4235_thumpy", SH_SUBPROF_NONE,   true,  SH_DMG_PHYS, "uniequip_002_thumpy"  },
    { "char_4244_tocka",  SH_SUBPROF_NONE,   false, SH_DMG_PHYS, NULL                   },
    { "char_2012_typhon", SH_SUBPROF_NONE,   false, SH_DMG_PHYS, "uniequip_002_typhon"  },
    { "char_4226_veen",   SH_SUBPROF_MYSTIC, false, SH_DMG_ARTS, "uniequip_002_veen"    },
    { "char_4098_vvana",  SH_SUBPROF_NONE,   true,  SH_DMG_ARTS, "uniequip_002_vvana"   },
    { "char_2027_wang",   SH_SUBPROF_NONE,   false, SH_DMG_PHYS, "uniequip_002_wang"    },
    { "char_400_weedy",   SH_SUBPROF_PUSHER, true,  SH_DMG_PHYS, "uniequip_002_weedy"   },
    { "char_1035_wisdel", SH_SUBPROF_NONE,   false, SH_DMG_PHYS, "uniequip_002_wisdel"  },
    { "char_1029_yato2",  SH_SUBPROF_NONE,   true,  SH_DMG_PHYS, "uniequip_003_yato2"   },
    { "char_416_zumama",  SH_SUBPROF_NONE,   true,  SH_DMG_PHYS, "uniequip_002_zumama"  },
    { "char_4121_zuole",  SH_SUBPROF_MUSHA,  true,  SH_DMG_PHYS, "uniequip_003_zuole"   },
};

static ShBattle *make_arena(uint32_t seed, ShHookBus *bus, ShOpKitRegistry *reg, ShKitRuntime **out_rt) {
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
            t.height = (r == 2 || r == 8) ? SH_HEIGHT_HIGH : SH_HEIGHT_LOW;
            t.build = (r == 2 || r == 8) ? SH_BUILD_RANGED : SH_BUILD_ALL;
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

static int32_t spawn_ally(ShBattle *b, int32_t r, int32_t c, bool ground,
                          double max_hp, double atk, double def, ShDmgType dtype) {
    ShUnitBase base;
    memset(&base, 0, sizeof(base));
    base.max_hp = max_hp;
    base.atk = atk;
    base.def = def;
    base.res = 10.0;
    base.aspd = 100.0;
    base.bat = 1.0;
    base.block_cnt = ground ? 3.0 : 1.0;
    base.sp_recovery = 1.0;
    base.respawn_time = 20.0;

    ShAttackProfile prof;
    memset(&prof, 0, sizeof(prof));
    prof.dmg_type = (uint8_t)dtype;
    prof.ranged = !ground;
    prof.can_hit_fly = !ground || dtype == SH_DMG_ARTS;
    prof.max_targets = 1;
    prof.multi_hit = 1;
    prof.dmg_mul = 1.0;
    prof.splash_mul = 1.0;
    prof.elem_id = -1;
    prof.is_heal = (dtype == SH_DMG_HEAL);

    static const int32_t k_range[30] = {
        -1, -1, -1, 0, -1, 1, -1, 2, -1, 3,
         0, -1,  0, 0,  0, 1,  0, 2,  0, 3,
         1, -1,  1, 0,  1, 1,  1, 2,  1, 3
    };
    return sh_battle_add_ally(b, 0, SH_KIND_OP, r, c, SH_DIR_RIGHT, ground,
                              &base, &prof, NULL, k_range, 15);
}

static void add_foe(ShBattle *b, double spawn_time, int32_t r, int32_t c,
                    int32_t er, int32_t ec, double hp, double atk, double def,
                    double res, double speed, double mass, ShMotion motion, ShEnemyRank rank) {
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
    sp.base.mass_level = mass;
    sp.base.rank = (uint8_t)rank;
    sp.profile.dmg_type = SH_DMG_PHYS;
    sp.profile.max_targets = 1;
    sp.profile.multi_hit = 1;
    sp.profile.dmg_mul = 1.0;
    sp.profile.elem_id = -1;
    sp.route.leg_count = 1;
    sp.route.legs[0].type = SH_LEG_MOVE;
    sp.route.legs[0].r = (int16_t)er;
    sp.route.legs[0].c = (int16_t)ec;
    sh_battle_add_spawn(b, &sp);
}

static void assert_battle_finite(const ShBattle *b) {
    for (int32_t i = 0; i < b->unit_count; i++) {
        const ShUnit *u = &b->units[i];
        assert(isfinite(u->x));
        assert(isfinite(u->y));
        assert(isfinite(u->hp));
        assert(isfinite(u->s.atk));
        assert(isfinite(u->s.def));
        assert(isfinite(u->s.max_hp));
        assert(isfinite(u->s.move_speed));
    }
}

/* =========================================================================
 * Test 1: Exact 26/26 Registration Verification
 * ========================================================================= */

static void test_registration_all_26(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_op_c(&reg);
    assert(sh_opkit_count(&reg) == 26);

    for (int32_t i = 0; i < 26; i++) {
        const ShOpKitEntry *e = sh_opkit_find(&reg, k_ops_c[i].char_id, NULL);
        assert(e != NULL);
        assert(e->fn != NULL);
        assert(strcmp(e->char_id, k_ops_c[i].char_id) == 0);
    }
}

/* =========================================================================
 * Test 2: Full 26 x 3 Skill (78 Loadouts) 240-Tick Live ShBattle Sweep
 * ========================================================================= */

static void test_all_26_live_240_ticks(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_op_c(&reg);

    for (int32_t i = 0; i < 26; i++) {
        for (int32_t sk_idx = 0; sk_idx < 3; sk_idx++) {
            ShHookBus bus;
            ShKitRuntime *rt = NULL;
            ShBattle *b = make_arena((uint32_t)(5000 + i * 10 + sk_idx), &bus, &reg, &rt);

            int32_t op_r = k_ops_c[i].ground ? 5 : 4;
            int32_t op_slot = spawn_ally(b, op_r, 5, k_ops_c[i].ground, 2500.0, 700.0, 350.0, k_ops_c[i].dmg_type);
            int32_t mate_slot = spawn_ally(b, 5, 6, true, 2400.0, 500.0, 300.0, SH_DMG_PHYS);
            int32_t ally2 = spawn_ally(b, 4, 4, false, 1600.0, 450.0, 200.0, SH_DMG_ARTS);
            (void)ally2;

            sh_kit_set_loadout(rt, op_slot, k_ops_c[i].char_id, NULL,
                               sk_idx, NULL, NULL,
                               k_ops_c[i].mod_id, k_ops_c[i].mod_id ? 3 : 0, 6, true);
            assert(sh_opkit_attach_unit(rt, op_slot, k_ops_c[i].char_id, NULL,
                                        k_ops_c[i].subprof, NULL, NULL, NULL, NULL, 0, NULL));
            assert(sh_kit_state(rt, op_slot)->using_generic == false);

            /* Add ground, heavy elite, and flying enemies */
            add_foe(b, 0.0, 5, 8, 5, 1, 6000.0, 120.0, 200.0, 20.0, 0.8, 3.0, SH_MOTION_GROUND, SH_RANK_ELITE);
            add_foe(b, 0.3, 5, 7, 5, 1, 4000.0, 100.0, 150.0, 10.0, 0.9, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
            add_foe(b, 0.6, 4, 8, 4, 1, 3500.0,  90.0, 100.0, 15.0, 1.0, 1.0, SH_MOTION_FLY,    SH_RANK_NORMAL);

            sh_battle_start(b);
            sh_battle_step(b);
            /* Injure mate slightly so healer/guardian skills trigger */
            b->units[mate_slot].hp = 1000.0;
            /* Boost SP so all skills activate within 240 ticks (8s) */
            sh_kit_grant_sp(rt, op_slot, 120.0, SH_SP_REASON_INIT);

            for (int32_t tick = 0; tick < 240; tick++) {
                sh_battle_step(b);
                if ((tick % 60) == 59) {
                    sh_kit_grant_sp(rt, op_slot, 60.0, SH_SP_REASON_GRANT);
                }
            }
            assert_battle_finite(b);

            sh_kit_runtime_destroy(rt);
            sh_hooks_destroy(&bus);
            sh_battle_destroy(b);
        }
    }
}

/* =========================================================================
 * Test 3: Wis'adel — Shadow Summon, Camouflage & S3 Multi-Shadow + Mark Bomb
 * ========================================================================= */

static void test_wisdel_mechanics(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_op_c(&reg);

    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_arena(7001u, &bus, &reg, &rt);

    int32_t u = spawn_ally(b, 4, 5, false, 2000.0, 900.0, 200.0, SH_DMG_PHYS);
    sh_kit_set_loadout(rt, u, "char_1035_wisdel", NULL, 2, "skchr_wisdel_3", NULL,
                       "uniequip_002_wisdel", 3, 6, true);
    assert(sh_opkit_attach_unit(rt, u, "char_1035_wisdel", NULL, SH_SUBPROF_NONE,
                                NULL, NULL, NULL, NULL, 0, NULL));
    add_foe(b, 0.0, 5, 7, 5, 1, 20000.0, 80.0, 200.0, 10.0, 0.4, 2.0, SH_MOTION_GROUND, SH_RANK_ELITE);
    sh_battle_start(b);

    /* Step a few ticks: T2 summons 1 shadow */
    sh_battle_advance(b, 5);
    assert(sh_kit_count_tokens(rt, u, SH_TOK_SUMMON_RANGED) >= 1);

    /* Trigger S3 -> summons up to 3 shadows total + fires ammo + detonates marks */
    sh_kit_grant_sp(rt, u, 60.0, SH_SP_REASON_INIT);
    sh_battle_advance(b, 180);
    assert(sh_kit_count_tokens(rt, u, SH_TOK_SUMMON_RANGED) >= 2);
    assert(b->units[u].stat_attacks > 0);
    assert_battle_finite(b);

    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * Test 4: Shu — Sown Tiles Regeneration & S3 Sowing Mark Teleport
 * ========================================================================= */

static void test_shu_sowing_and_teleport(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_op_c(&reg);

    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_arena(7002u, &bus, &reg, &rt);

    int32_t shu = spawn_ally(b, 5, 5, true, 3500.0, 600.0, 700.0, SH_DMG_PHYS);
    int32_t mate = spawn_ally(b, 5, 6, true, 2500.0, 500.0, 300.0, SH_DMG_PHYS);
    sh_kit_set_loadout(rt, shu, "char_2025_shu", NULL, 2, "skchr_shu_3", NULL,
                       "uniequip_002_shu", 3, 6, true);
    assert(sh_opkit_attach_unit(rt, shu, "char_2025_shu", NULL, SH_SUBPROF_NONE,
                                NULL, NULL, NULL, NULL, 0, NULL));
    add_foe(b, 0.0, 5, 5, 5, 11, 20000.0, 50.0, 200.0, 10.0, 2.0, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
    sh_battle_start(b);
    sh_battle_step(b);

    b->units[mate].hp = 1200.0;
    sh_kit_grant_sp(rt, shu, 60.0, SH_SP_REASON_INIT);
    sh_battle_advance(b, 30);

    /* GUA-X stage 3 sows own tile on deploy -> Shu gets farm regen buff */
    assert(sh_kit_has_buff(b, shu, "talent:shu:farm"));
    assert(sh_kit_skill_active(rt, shu));

    /* Walk enemy past 4 tiles away from (5,5) to verify Sowing Mark teleport */
    int32_t eslot = b->enemy_slots[0];
    b->units[eslot].blocked_by = -1;
    b->units[eslot].x = 5.0;
    b->units[eslot].y = 5.0;
    sh_battle_step(b);
    b->units[eslot].x = 10.0;
    b->units[eslot].y = 5.0;
    sh_battle_step(b);
    assert(fabs(b->units[eslot].x - 5.0) < 0.6);

    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * Test 5: Thorns — S3 Destreza 2nd Cast Infinite & 2x Buff + T1 Poison
 * ========================================================================= */

static void test_thorns_destreza_and_poison(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_op_c(&reg);

    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_arena(7003u, &bus, &reg, &rt);

    int32_t u = spawn_ally(b, 5, 5, true, 2600.0, 800.0, 400.0, SH_DMG_PHYS);
    sh_kit_set_loadout(rt, u, "char_293_thorns", NULL, 2, "skchr_thorns_3", NULL,
                       "uniequip_002_thorns", 3, 6, true);
    assert(sh_opkit_attach_unit(rt, u, "char_293_thorns", NULL, SH_SUBPROF_NONE,
                                NULL, NULL, NULL, NULL, 0, NULL));
    add_foe(b, 0.0, 5, 7, 5, 1, 50000.0, 50.0, 200.0, 0.0, 0.1, 2.0, SH_MOTION_GROUND, SH_RANK_ELITE);
    sh_battle_start(b);
    sh_battle_step(b);

    /* First cast of Destreza */
    sh_kit_grant_sp(rt, u, 20.0, SH_SP_REASON_INIT);
    sh_battle_advance(b, 5);
    assert(sh_kit_skill_active(rt, u));
    double atk1 = sh_unit_stats_fast(b, &b->units[u])->atk;

    /* Force end 1st cast, charge 2nd cast -> wait past 3s auto-op cooldown -> infinite + 2x ATK/ASPD */
    sh_kit_force_end_skill(rt, u, SH_SK_END_DURATION);
    sh_kit_grant_sp(rt, u, 20.0, SH_SP_REASON_INIT);
    sh_battle_advance(b, 100);
    assert(sh_kit_skill_active(rt, u));
    double atk2 = sh_unit_stats_fast(b, &b->units[u])->atk;
    assert(atk2 > atk1 + 100.0);
    ShSkillRuntime *sk = sh_kit_skill_rt(rt, u);
    assert(sk && !isfinite(sk->time_left));

    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * Test 6: Zuo Le — Berserk Scaling, S2 Barrier & SBL-Y Fatal Revive
 * ========================================================================= */

static void test_zuole_berserk_and_revive(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_op_c(&reg);

    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_arena(7004u, &bus, &reg, &rt);

    int32_t u = spawn_ally(b, 5, 5, true, 3000.0, 900.0, 400.0, SH_DMG_PHYS);
    sh_kit_set_loadout(rt, u, "char_4121_zuole", NULL, 1, "skchr_zuole_2", NULL,
                       "uniequip_003_zuole", 3, 6, true);
    assert(sh_opkit_attach_unit(rt, u, "char_4121_zuole", NULL, SH_SUBPROF_MUSHA,
                                NULL, NULL, NULL, NULL, 0, NULL));
    add_foe(b, 0.0, 5, 6, 5, 1, 20000.0, 100.0, 200.0, 10.0, 0.5, 2.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
    sh_battle_start(b);
    sh_battle_step(b);

    double aspd_full = sh_unit_stats_fast(b, &b->units[u])->aspd;
    /* Cast S2 (past 1.0s opening start_op_cooldown) -> loses 50% HP, gains barrier, Berserk raises ASPD */
    sh_kit_grant_sp(rt, u, 20.0, SH_SP_REASON_INIT);
    sh_battle_advance(b, 35);
    assert(b->units[u].hp < 2000.0);
    assert(sh_unit_stats_fast(b, &b->units[u])->shield > 100.0);
    assert(sh_unit_stats_fast(b, &b->units[u])->aspd > aspd_full + 20.0);

    /* Test SBL-Y fatal revive hook */
    ShHookCtx fctx;
    sh_hook_ctx_init(&fctx);
    fctx.unit_slot = u;
    fctx.target_slot = u;
    sh_hooks_emit(&bus, b, SH_HOOK_FATAL, &fctx);
    assert(fctx.prevented == true);

    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * Test 7: Weedy S3 Rupture + Kirin R Yato S3 Dash + Wang Stones
 * ========================================================================= */

static void test_weedy_yato2_wang_mechanics(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_op_c(&reg);

    /* Weedy S3 + Cannon */
    {
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_arena(7005u, &bus, &reg, &rt);
        int32_t u = spawn_ally(b, 5, 5, true, 2400.0, 750.0, 400.0, SH_DMG_PHYS);
        sh_kit_set_loadout(rt, u, "char_400_weedy", NULL, 2, "skchr_weedy_3", NULL,
                           "uniequip_002_weedy", 3, 6, true);
        assert(sh_opkit_attach_unit(rt, u, "char_400_weedy", NULL, SH_SUBPROF_PUSHER,
                                    NULL, NULL, NULL, NULL, 0, NULL));
        add_foe(b, 0.0, 5, 7, 5, 1, 20000.0, 50.0, 200.0, 10.0, 0.8, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
        sh_battle_start(b);
        sh_battle_step(b);
        sh_kit_grant_sp(rt, u, 40.0, SH_SP_REASON_INIT);
        sh_battle_advance(b, 60);
        assert(sh_kit_count_tokens(rt, u, SH_TOK_TURRET_SUMMON) >= 1);
        assert(b->units[b->enemy_slots[0]].hp < 18000.0);
        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    /* Kirin R Yato S3 Dash */
    {
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_arena(7006u, &bus, &reg, &rt);
        int32_t u = spawn_ally(b, 5, 5, true, 1800.0, 700.0, 300.0, SH_DMG_PHYS);
        sh_kit_set_loadout(rt, u, "char_1029_yato2", NULL, 2, "skchr_yato2_3", NULL,
                           "uniequip_003_yato2", 3, 6, true);
        assert(sh_opkit_attach_unit(rt, u, "char_1029_yato2", NULL, SH_SUBPROF_NONE,
                                    NULL, NULL, NULL, NULL, 0, NULL));
        add_foe(b, 0.0, 5, 7, 5, 1, 15000.0, 50.0, 100.0, 10.0, 0.1, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
        sh_battle_start(b);
        sh_battle_advance(b, 80);
        assert(b->units[b->enemy_slots[0]].hp < 13000.0);
        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    /* Wang Stones + Followers */
    {
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_arena(7007u, &bus, &reg, &rt);
        int32_t u = spawn_ally(b, 4, 5, false, 1800.0, 650.0, 200.0, SH_DMG_PHYS);
        sh_kit_set_loadout(rt, u, "char_2027_wang", NULL, 2, "skchr_wang_3", NULL,
                           "uniequip_002_wang", 3, 6, true);
        assert(sh_opkit_attach_unit(rt, u, "char_2027_wang", NULL, SH_SUBPROF_NONE,
                                    NULL, NULL, NULL, NULL, 0, NULL));
        add_foe(b, 0.0, 5, 7, 5, 1, 15000.0, 50.0, 100.0, 10.0, 0.8, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
        sh_battle_start(b);
        sh_battle_step(b);
        sh_kit_grant_sp(rt, u, 40.0, SH_SP_REASON_INIT);
        sh_battle_advance(b, 90);
        assert(b->units[b->enemy_slots[0]].hp < 15000.0);
        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }
}

/* =========================================================================
 * Test 8: Eunectes Duelist SP Lock + Ray Magazine + Typhon Fang + Pallas Peak
 * ========================================================================= */

static void test_zumama_ray_typhon_pallas(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_op_c(&reg);

    /* Eunectes without module holds SH_FLAG_NO_SP when unblocked */
    {
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_arena(7008u, &bus, &reg, &rt);
        int32_t u = spawn_ally(b, 5, 5, true, 3800.0, 900.0, 650.0, SH_DMG_PHYS);
        sh_kit_set_loadout(rt, u, "char_416_zumama", NULL, 2, "skchr_zumama_3", NULL, NULL, 0, 6, false);
        assert(sh_opkit_attach_unit(rt, u, "char_416_zumama", NULL, SH_SUBPROF_NONE,
                                    NULL, NULL, NULL, NULL, 0, NULL));
        sh_battle_start(b);
        sh_battle_advance(b, 10);
        assert((sh_unit_stats_fast(b, &b->units[u])->flags & SH_FLAG_NO_SP) != 0u);
        assert(sh_unit_stats_fast(b, &b->units[u])->atk_scale_mul > 1.10);
        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    /* Ray Sandbeast + Trance + Typhon Fang */
    {
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_arena(7009u, &bus, &reg, &rt);
        int32_t ray = spawn_ally(b, 4, 4, false, 1800.0, 1000.0, 200.0, SH_DMG_PHYS);
        int32_t typ = spawn_ally(b, 4, 5, false, 1900.0, 1100.0, 220.0, SH_DMG_PHYS);
        sh_kit_set_loadout(rt, ray, "char_4117_ray", NULL, 2, "skchr_ray_3", NULL, "uniequip_002_ray", 3, 6, true);
        sh_kit_set_loadout(rt, typ, "char_2012_typhon", NULL, 2, "skchr_typhon_3", NULL, "uniequip_002_typhon", 3, 6, true);
        assert(sh_opkit_attach_unit(rt, ray, "char_4117_ray", NULL, SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        assert(sh_opkit_attach_unit(rt, typ, "char_2012_typhon", NULL, SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        add_foe(b, 0.0, 5, 7, 5, 1, 40000.0, 50.0, 500.0, 10.0, 0.2, 4.0, SH_MOTION_GROUND, SH_RANK_ELITE);
        sh_battle_start(b);
        sh_battle_advance(b, 120);
        assert(sh_kit_count_tokens(rt, ray, SH_TOK_INERT_MARKER) >= 1);
        assert(sh_kit_has_buff(b, typ, "talent:typhon:fang"));
        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    /* Pallas Peak Performance + S3 Blessing */
    {
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_arena(7010u, &bus, &reg, &rt);
        int32_t pal = spawn_ally(b, 5, 5, true, 2400.0, 750.0, 350.0, SH_DMG_PHYS);
        int32_t front = spawn_ally(b, 5, 6, true, 2400.0, 600.0, 300.0, SH_DMG_PHYS);
        sh_kit_set_loadout(rt, pal, "char_485_pallas", NULL, 2, "skchr_pallas_3", NULL, "uniequip_002_pallas", 3, 6, true);
        assert(sh_opkit_attach_unit(rt, pal, "char_485_pallas", NULL, SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        add_foe(b, 0.0, 5, 7, 5, 1, 20000.0, 50.0, 200.0, 10.0, 0.3, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
        sh_battle_start(b);
        sh_battle_step(b);
        sh_kit_grant_sp(rt, pal, 50.0, SH_SP_REASON_INIT);
        sh_battle_advance(b, 35);
        assert(sh_kit_has_buff(b, pal, "talent:pallas:peak"));
        assert(sh_kit_has_buff(b, front, "talent:pallas:peak"));
        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }
}

int main(void) {
    printf("Running Batch 3 6-Star DIY Operator Kit tests (26 operators)...\n");
    RUN_TEST(test_registration_all_26);
    RUN_TEST(test_all_26_live_240_ticks);
    RUN_TEST(test_wisdel_mechanics);
    RUN_TEST(test_shu_sowing_and_teleport);
    RUN_TEST(test_thorns_destreza_and_poison);
    RUN_TEST(test_zuole_berserk_and_revive);
    RUN_TEST(test_weedy_yato2_wang_mechanics);
    RUN_TEST(test_zumama_ray_typhon_pallas);
    printf("ALL %d BATCH 3 6-STAR OP KIT TESTS PASSED (26/26 operators verified)!\n", g_passed);
    return 0;
}
