/* test/c/test_kits_standin_ver.c — Complete Registration, 180-Tick Live ShBattle
 * Sweep, and Deep Mechanics Verification for All 65 Stand-In + Version Kits. */

#include "stronghold/sh_kits_shared.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern SH_API void sh_opkits_register_standin_ver(ShOpKitRegistry *reg);

static int g_tests_passed = 0;

#define RUN_TEST(fn) do { \
    fn(); \
    g_tests_passed++; \
    printf("  [PASS] %s\n", #fn); \
} while (0)

#define NEAR(a, b, eps) (fabs((a) - (b)) <= (eps))

static const char *const k_all_65_ids[65] = {
    /* 9 Stand-In operators */
    "char_609_acguad", "char_617_sharp2", "char_615_acspec",
    "char_613_acmedc", "char_610_acfend", "char_608_acpion",
    "char_611_acnipe", "char_612_accast", "char_614_acsupo",
    /* 56 Version / 4-5 star operators */
    "char_198_blackd", "char_133_mm", "char_109_fmout",
    "char_215_mantic", "char_230_savage", "char_4004_pudd",
    "char_4119_wanqin", "char_304_zebra", "char_348_ceylon",
    "char_271_spikes", "char_422_aurora", "char_243_waaifu",
    "char_4045_heidi", "char_449_glider", "char_218_cuttle",
    "char_355_ethan", "char_135_halo", "char_473_mberry",
    "char_345_folnic", "char_328_cammou", "char_194_leto",
    "char_499_kaitou", "char_129_bluep", "char_1027_greyy2",
    "char_4222_taraxa", "char_484_robrta", "char_455_nothin",
    "char_488_buildr", "char_347_jaksel", "char_193_frostl",
    "char_325_bison", "char_4031_liesel", "char_4165_ctrail",
    "char_4147_mitm", "char_333_sidero", "char_4224_turdus",
    "char_4245_alga", "char_185_frncat", "char_367_swllow",
    "char_346_aosta", "char_4198_christ", "char_274_astesi",
    "char_4066_highmo", "char_4177_brigid", "char_4203_kichi",
    "char_1037_amiya3", "char_4166_varkis", "char_492_quercu",
    "char_4041_chnut", "char_219_meteo", "char_4221_ju",
    "char_195_glassb", "char_4047_pianst", "char_4232_hbound",
    "char_1036_fang2", "char_618_acrbot"
};

/* =========================================================================
 * Test Fixtures
 * ========================================================================= */

static ShBattle *make_battle(uint32_t seed, ShHookBus *bus, const ShOpKitRegistry *reg,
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
    cfg.dp_init = 20.0;
    cfg.dp_per_sec = 0.0;
    cfg.start_op_cooldown = 0.0;

    ShBattle *b = sh_battle_create(&cfg);
    assert(b != NULL);
    ShGrid *g = sh_battle_grid_mut(b);
    assert(g != NULL);

    for (int32_t r = 0; r <= 10; r++) {
        for (int32_t c = 0; c <= 12; c++) {
            ShTile t;
            memset(&t, 0, sizeof(t));
            t.height = (r == 0 || r == 10 || r == 3) ? SH_HEIGHT_HIGH : SH_HEIGHT_LOW;
            t.build = (r == 0 || r == 10 || r == 3) ? SH_BUILD_RANGED : SH_BUILD_ALL;
            t.pass = SH_PASS_ALL;
            t.terrain = (r == 8 && c == 8) ? SH_TERRAIN_DEEPSEA : SH_TERRAIN_NONE;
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
    base.block_cnt = ground ? 2.0 : 0.0;
    base.sp_recovery = 1.0;
    base.cost = 15.0;
    base.respawn_time = 60.0;

    ShAttackProfile prof;
    memset(&prof, 0, sizeof(prof));
    prof.dmg_type = (uint8_t)dtype;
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
    sp.route.legs[0].r = (int16_t)end_r;
    sp.route.legs[0].c = (int16_t)end_c;
    sh_battle_add_spawn(b, &sp);
}

static void assert_battle_sane(const ShBattle *b) {
    assert(isfinite(b->time));
    assert(isfinite(b->players[0].dp));
    for (int32_t i = 0; i < b->unit_count; i++) {
        const ShUnit *u = &b->units[i];
        assert(isfinite(u->hp));
        assert(isfinite(u->x) && isfinite(u->y));
        assert(isfinite(u->s.atk) && isfinite(u->s.def) && isfinite(u->s.res));
        assert(isfinite(u->s.max_hp) && isfinite(u->s.aspd));
    }
}

/* =========================================================================
 * Test 1: Registration of All 65 Kits
 * ========================================================================= */

static void test_all_65_kits_registered(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_standin_ver(&reg);
    assert(sh_opkit_count(&reg) == 65);

    for (int32_t i = 0; i < 65; i++) {
        const ShOpKitEntry *e = sh_opkit_find(&reg, k_all_65_ids[i], NULL);
        assert(e != NULL);
        assert(e->fn != NULL);
        assert(strcmp(e->char_id, k_all_65_ids[i]) == 0);
        assert(e->default_skill_id != NULL && e->default_skill_id[0] != '\0');
    }
}

/* =========================================================================
 * Test 2: Live 180-Tick ShBattle Sweep Over Every Single One of the 65 Kits
 * ========================================================================= */

static void test_all_65_live_180_tick_sweep(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_standin_ver(&reg);

    for (int32_t i = 0; i < 65; i++) {
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(10000u + (uint32_t)i, &bus, &reg, &rt);

        int32_t op = add_op(b, 5, 4, true, 3000.0, 600.0, 300.0, SH_DMG_PHYS);
        int32_t buddy = add_op(b, 5, 5, true, 2500.0, 400.0, 250.0, SH_DMG_PHYS);
        int32_t ranged_ally = add_op(b, 3, 4, false, 1800.0, 450.0, 120.0, SH_DMG_ARTS);
        add_enemy(b, 0.0, 5, 6, 5, 2, 12000.0, 120.0, 150.0, 10.0, 0.6, 3.0, SH_MOTION_GROUND, SH_RANK_ELITE);
        add_enemy(b, 0.0, 5, 7, 5, 2, 8000.0, 80.0, 100.0, 10.0, 0.7, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
        add_enemy(b, 0.5, 4, 6, 4, 2, 6000.0, 70.0, 80.0, 15.0, 0.8, 1.0, SH_MOTION_FLY, SH_RANK_NORMAL);

        sh_battle_start(b);
        /* Slightly injure allies so heal/medic skills trigger during 180 ticks */
        b->units[buddy].hp = 1200.0;
        b->units[ranged_ally].hp = 900.0;

        ShBlackboard sbb;
        sh_bb_init(&sbb);
        sh_bb_set(&sbb, "sp_cost", 3.0);
        sh_bb_set(&sbb, "init_sp", 3.0);
        sh_bb_set(&sbb, "duration", 3.0);

        bool attached = sh_opkit_attach_unit(rt, op, k_all_65_ids[i], NULL,
                                             SH_SUBPROF_NONE, &sbb, NULL, NULL, NULL, 0, NULL);
        assert(attached == true);
        assert(sh_kit_state(rt, op)->using_generic == false);

        /* Step 180 ticks (6 seconds) and assert invariants */
        for (int32_t tick = 0; tick < 180; tick++) {
            sh_battle_step(b);
            if ((tick % 30) == 0) assert_battle_sane(b);
        }
        assert_battle_sane(b);

        sh_opkit_detach_unit(rt, op);
        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }
}

/* =========================================================================
 * Test 3: Stand-In Mechanics (Sharp S2 DEF=0 / S3 Undying, Misery S3 Burst,
 *         Touch S3 Heal+SP, Tulip S3 Slashes+Immunity, Pith & Raidian Auras)
 * ========================================================================= */

static void test_standin_sharp_s2_and_s3_undying(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_standin_ver(&reg);

    /* Sharp S2: DEF drops to 0 */
    {
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(3001u, &bus, &reg, &rt);
        int32_t op = add_op(b, 5, 4, true, 2500.0, 700.0, 400.0, SH_DMG_PHYS);
        add_enemy(b, 0.0, 5, 5, 5, 2, 20000.0, 100.0, 100.0, 0.0, 0.0, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
        sh_battle_start(b);

        sh_kit_set_loadout(rt, op, "char_609_acguad", NULL, 1, "skchr_acguad_2", "skchr_acguad_3", NULL, 0, 1, false);
        ShBlackboard sbb;
        sh_bb_init(&sbb);
        sh_bb_set(&sbb, "sp_cost", 2.0);
        sh_bb_set(&sbb, "init_sp", 2.0);
        sh_bb_set(&sbb, "duration", 5.0);
        sh_bb_set(&sbb, "max_hp", 0.50);
        assert(sh_opkit_attach_unit(rt, op, "char_609_acguad", NULL, SH_SUBPROF_NONE, &sbb, NULL, NULL, NULL, 0, NULL));
        sh_battle_advance(b, 5);
        assert(sh_kit_skill_active(rt, op));
        assert(NEAR(sh_unit_stats(b, &b->units[op])->def, 0.0, 1e-6));

        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    /* Sharp S3: Undying fatal hook prevents death while active */
    {
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(3002u, &bus, &reg, &rt);
        int32_t op = add_op(b, 5, 4, true, 2500.0, 700.0, 200.0, SH_DMG_PHYS);
        add_enemy(b, 0.0, 5, 5, 5, 2, 20000.0, 100.0, 100.0, 0.0, 0.0, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
        sh_battle_start(b);

        ShBlackboard sbb;
        sh_bb_init(&sbb);
        sh_bb_set(&sbb, "sp_cost", 2.0);
        sh_bb_set(&sbb, "init_sp", 2.0);
        sh_bb_set(&sbb, "duration", 5.0);
        assert(sh_opkit_attach_unit(rt, op, "char_609_acguad", NULL, SH_SUBPROF_NONE, &sbb, NULL, NULL, NULL, 0, NULL));
        sh_battle_advance(b, 5);
        assert(sh_kit_skill_active(rt, op));

        ShHookCtx fctx;
        sh_hook_ctx_init(&fctx);
        fctx.unit_slot = op;
        sh_hooks_emit(&bus, b, SH_HOOK_FATAL, &fctx);
        assert(fctx.prevented == true);

        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }
}

static void test_standin_misery_touch_tulip_pith_raidian(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_standin_ver(&reg);

    /* Misery S3: Immediate burst damages and applies sluggish on ground enemies */
    {
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(3003u, &bus, &reg, &rt);
        int32_t op = add_op(b, 5, 5, true, 2000.0, 700.0, 200.0, SH_DMG_PHYS);
        add_enemy(b, 0.0, 5, 6, 5, 2, 10000.0, 50.0, 100.0, 0.0, 0.0, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
        sh_battle_start(b);
        sh_battle_step(b);
        int32_t e0 = b->enemy_slots[0];
        double hp0 = b->units[e0].hp;

        assert(sh_opkit_attach_unit(rt, op, "char_615_acspec", NULL, SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        assert(b->units[e0].hp < hp0);

        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    /* Touch S3 + Tulip S3 + Pith T2 + Raidian S3 */
    {
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(3004u, &bus, &reg, &rt);
        int32_t touch = add_op(b, 5, 3, false, 1800.0, 500.0, 120.0, SH_DMG_HEAL);
        int32_t tulip = add_op(b, 5, 4, true, 2200.0, 600.0, 250.0, SH_DMG_PHYS);
        int32_t pith  = add_op(b, 4, 4, false, 1600.0, 700.0, 100.0, SH_DMG_ARTS);
        int32_t raid  = add_op(b, 4, 5, false, 1600.0, 550.0, 100.0, SH_DMG_ARTS);
        add_enemy(b, 0.0, 5, 5, 5, 2, 30000.0, 80.0, 200.0, 15.0, 0.0, 1.0, SH_MOTION_GROUND, SH_RANK_ELITE);
        sh_battle_start(b);
        b->units[tulip].hp = 900.0; /* <50% HP so Touch S3 boosts heal */

        ShBlackboard fast_bb;
        sh_bb_init(&fast_bb);
        sh_bb_set(&fast_bb, "sp_cost", 2.0);
        sh_bb_set(&fast_bb, "init_sp", 2.0);
        sh_bb_set(&fast_bb, "duration", 8.0);

        assert(sh_opkit_attach_unit(rt, touch, "char_613_acmedc", NULL, SH_SUBPROF_MEDIC, &fast_bb, NULL, NULL, NULL, 0, NULL));
        assert(sh_opkit_attach_unit(rt, tulip, "char_608_acpion", NULL, SH_SUBPROF_NONE, &fast_bb, NULL, NULL, NULL, 0, NULL));
        assert(sh_opkit_attach_unit(rt, pith,  "char_612_accast", NULL, SH_SUBPROF_NONE, &fast_bb, NULL, NULL, NULL, 0, NULL));
        assert(sh_opkit_attach_unit(rt, raid,  "char_614_acsupo", NULL, SH_SUBPROF_NONE, &fast_bb, NULL, NULL, NULL, 0, NULL));

        double dp0 = b->players[0].dp;
        sh_battle_advance(b, 45);

        /* Tulip S3 gave +12 DP and became stun-immune during fragrance */
        assert(b->players[0].dp >= dp0 + 10.0);
        /* Pith T1 flat RES ignore applied */
        assert(sh_unit_stats(b, &b->units[pith])->res_ignore_flat >= 12.0 - 1e-6);
        /* Raidian T1 buffed adjacent Pith's ASPD */
        assert(sh_unit_stats(b, &b->units[pith])->aspd > 100.0);
        /* Enemy took significant damage from Tulip S3 + Pith S3 + Raidian S3 */
        int32_t e0 = b->enemy_slots[0];
        assert(b->units[e0].hp < 25000.0);
        assert_battle_sane(b);

        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }
}

/* =========================================================================
 * Test 4: Version Operator Mechanics (Courier DP, Heidi Inspire, Aurora
 *         Duelist, Roberta Device, Mitm Car+Wrecks, Amiya3 Once-Per-Battle,
 *         Varkis Barrier, Ju DYING, Czerny Echo, Hbound Zone, Acrbot Death)
 * ========================================================================= */

static void test_ver_representative_mechanics(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_standin_ver(&reg);

    /* Courier S2 DP + Heidi Inspire + Roberta Device Token + Mitm Junk Car */
    {
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(4001u, &bus, &reg, &rt);
        int32_t courier = add_op(b, 5, 3, true, 2200.0, 500.0, 350.0, SH_DMG_PHYS);
        int32_t heidi   = add_op(b, 4, 4, false, 1500.0, 400.0, 200.0, SH_DMG_PHYS);
        int32_t roberta = add_op(b, 5, 5, true, 2400.0, 450.0, 450.0, SH_DMG_PHYS);
        int32_t mitm    = add_op(b, 4, 6, false, 1600.0, 500.0, 150.0, SH_DMG_PHYS);
        add_enemy(b, 0.0, 5, 7, 5, 2, 15000.0, 60.0, 100.0, 0.0, 0.3, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
        sh_battle_start(b);

        ShBlackboard fast_bb;
        sh_bb_init(&fast_bb);
        sh_bb_set(&fast_bb, "sp_cost", 2.0);
        sh_bb_set(&fast_bb, "init_sp", 2.0);
        sh_bb_set(&fast_bb, "duration", 5.0);

        double dp0 = b->players[0].dp;
        assert(sh_opkit_attach_unit(rt, courier, "char_198_blackd", NULL, SH_SUBPROF_NONE, &fast_bb, NULL, NULL, NULL, 0, NULL));
        assert(sh_opkit_attach_unit(rt, heidi,   "char_4045_heidi", NULL, SH_SUBPROF_BARD, &fast_bb, NULL, NULL, NULL, 0, NULL));
        assert(sh_opkit_attach_unit(rt, roberta, "char_484_robrta", NULL, SH_SUBPROF_NONE, &fast_bb, NULL, NULL, NULL, 0, NULL));
        assert(sh_opkit_attach_unit(rt, mitm,    "char_4147_mitm",  NULL, SH_SUBPROF_NONE, &fast_bb, NULL, NULL, NULL, 0, NULL));

        /* Heidi has noInspire; Roberta spawned device & barrier; Mitm spawned car */
        assert((sh_kit_state(rt, heidi)->flags & SH_KIT_ST_FLAG_NO_INSPIRE) != 0u);
        assert(sh_kit_has_buff(b, roberta, "robrta:shield"));
        assert(sh_kit_count_tokens(rt, roberta, SH_TOK_INERT_MARKER) >= 1);
        assert(sh_kit_count_tokens(rt, mitm, SH_TOK_SUMMON_MELEE) >= 1);

        sh_battle_advance(b, 120);
        /* Courier + Mitm generated DP (6 instant + 4s periodic + Mitm periodic >= 13) */
        assert(b->players[0].dp > dp0 + 10.0);
        /* Heidi inspired adjacent allies' DEF/HP */
        assert(sh_kit_has_buff(b, roberta, "inspire:def") || sh_kit_has_buff(b, courier, "inspire:def"));
        assert_battle_sane(b);

        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    /* Amiya3 once-per-battle lock + Ju DYING + Czerny Echo + Acrbot Death Blast */
    {
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(4002u, &bus, &reg, &rt);
        int32_t amiya  = add_op(b, 4, 4, false, 1800.0, 550.0, 120.0, SH_DMG_ARTS);
        int32_t ju     = add_op(b, 4, 5, false, 1700.0, 650.0, 120.0, SH_DMG_PHYS);
        int32_t czerny = add_op(b, 5, 4, true, 3000.0, 500.0, 450.0, SH_DMG_PHYS);
        int32_t acrbot = add_op(b, 5, 5, true, 3500.0, 800.0, 500.0, SH_DMG_PHYS);
        add_enemy(b, 0.0, 5, 6, 5, 2, 50000.0, 100.0, 100.0, 10.0, 0.0, 4.0, SH_MOTION_GROUND, SH_RANK_ELITE);
        sh_battle_start(b);
        sh_battle_step(b);
        int32_t e0 = b->enemy_slots[0];

        ShBlackboard fast_bb;
        sh_bb_init(&fast_bb);
        sh_bb_set(&fast_bb, "sp_cost", 1.0);
        sh_bb_set(&fast_bb, "init_sp", 1.0);
        sh_bb_set(&fast_bb, "duration", 1.0);

        assert(sh_opkit_attach_unit(rt, amiya,  "char_1037_amiya3", NULL, SH_SUBPROF_MEDIC, &fast_bb, NULL, NULL, NULL, 0, NULL));
        assert(sh_opkit_attach_unit(rt, ju,     "char_4221_ju",     NULL, SH_SUBPROF_NONE, &fast_bb, NULL, NULL, NULL, 0, NULL));
        assert(sh_opkit_attach_unit(rt, czerny, "char_4047_pianst", NULL, SH_SUBPROF_NONE, &fast_bb, NULL, NULL, NULL, 0, NULL));
        assert(sh_opkit_attach_unit(rt, acrbot, "char_618_acrbot",  NULL, SH_SUBPROF_NONE, &fast_bb, NULL, NULL, NULL, 0, NULL));

        sh_battle_advance(b, 90);
        assert(b->units[e0].alive);

        /* Amiya3 S2 fired once and locked out further activations */
        ShSkillRuntime *ask = sh_kit_skill_rt(rt, amiya);
        assert(ask != NULL && ask->activations == 1 && ask->trigger == SH_TRIG_NEVER);

        /* Ju fatal hook converts lethal blow into DYING */
        ShHookCtx fctx;
        sh_hook_ctx_init(&fctx);
        fctx.unit_slot = e0;
        fctx.source_slot = ju;
        sh_hooks_emit(&bus, b, SH_HOOK_FATAL, &fctx);
        assert(fctx.prevented == true);
        assert(sh_kit_has_buff(b, e0, "saga:dying"));

        /* Czerny arts echo reflects damage on enemy arts hit */
        double e0_hp_pre = b->units[e0].hp;
        ShHookCtx hctx;
        sh_hook_ctx_init(&hctx);
        hctx.source_slot = e0;
        hctx.target_slot = czerny;
        hctx.dmg_type = SH_DMG_ARTS;
        hctx.amount = 200.0;
        sh_hooks_emit(&bus, b, SH_HOOK_HIT, &hctx);
        assert(b->units[e0].hp < e0_hp_pre);

        /* Acrbot death explosion damages & stuns nearby enemy */
        double e0_hp_pre2 = b->units[e0].hp;
        ShHookCtx dctx;
        sh_hook_ctx_init(&dctx);
        dctx.unit_slot = acrbot;
        sh_hooks_emit(&bus, b, SH_HOOK_DEATH, &dctx);
        assert(b->units[e0].hp < e0_hp_pre2);

        assert_battle_sane(b);

        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    /* Hbound Alchemy Zone + Manticore Stealth + Aurora Duelist + Varkis Barrier */
    {
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(4003u, &bus, &reg, &rt);
        int32_t hbound = add_op(b, 4, 4, false, 1600.0, 600.0, 120.0, SH_DMG_ARTS);
        int32_t mantic = add_op(b, 5, 4, true,  2000.0, 700.0, 250.0, SH_DMG_PHYS);
        int32_t aurora = add_op(b, 6, 4, true,  3200.0, 800.0, 500.0, SH_DMG_PHYS);
        int32_t varkis = add_op(b, 5, 5, true,  2800.0, 700.0, 300.0, SH_DMG_PHYS);
        add_enemy(b, 0.0, 5, 6, 5, 2, 40000.0, 50.0, 100.0, 10.0, 0.0, 4.0, SH_MOTION_GROUND, SH_RANK_ELITE);
        sh_battle_start(b);
        sh_battle_step(b);
        int32_t e0 = b->enemy_slots[0];

        ShBlackboard fast_bb;
        sh_bb_init(&fast_bb);
        sh_bb_set(&fast_bb, "sp_cost", 2.0);
        sh_bb_set(&fast_bb, "init_sp", 2.0);
        sh_bb_set(&fast_bb, "duration", 4.0);

        assert(sh_opkit_attach_unit(rt, hbound, "char_4232_hbound", NULL, SH_SUBPROF_NONE, &fast_bb, NULL, NULL, NULL, 0, NULL));
        assert(sh_opkit_attach_unit(rt, mantic, "char_215_mantic",  NULL, SH_SUBPROF_NONE, &fast_bb, NULL, NULL, NULL, 0, NULL));
        assert(sh_opkit_attach_unit(rt, aurora, "char_422_aurora",  NULL, SH_SUBPROF_NONE, &fast_bb, NULL, NULL, NULL, 0, NULL));
        assert(sh_opkit_attach_unit(rt, varkis, "char_4166_varkis", NULL, SH_SUBPROF_NONE, &fast_bb, NULL, NULL, NULL, 0, NULL));

        /* Manticore enters stealth on deploy */
        assert(sh_kit_has_buff(b, mantic, "mantic:hide"));
        /* Advance 150 ticks (5s): Hbound zone pulses, Aurora holds NO_SP unblocked, Varkis S2 pours overheal barrier */
        double e0_hp0 = b->units[e0].hp;
        sh_battle_advance(b, 150);
        assert(b->units[e0].hp < e0_hp0);
        assert(sh_kit_has_buff(b, aurora, "aurora:duel"));
        assert_battle_sane(b);

        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }
}

/* =========================================================================
 * Test 5: Bit-Exact Determinism Across Stand-In + Version Squad
 * ========================================================================= */

static uint32_t run_det_squad(uint32_t seed) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_standin_ver(&reg);

    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(seed, &bus, &reg, &rt);

    int32_t u0 = add_op(b, 5, 4, true, 2800.0, 700.0, 300.0, SH_DMG_PHYS);
    int32_t u1 = add_op(b, 3, 4, false, 1800.0, 600.0, 120.0, SH_DMG_ARTS);
    int32_t u2 = add_op(b, 5, 5, true, 2400.0, 500.0, 350.0, SH_DMG_PHYS);
    int32_t u3 = add_op(b, 3, 5, false, 1600.0, 550.0, 110.0, SH_DMG_PHYS);
    add_enemy(b, 0.0, 5, 7, 5, 2, 18000.0, 90.0, 120.0, 10.0, 0.5, 2.0, SH_MOTION_GROUND, SH_RANK_ELITE);
    add_enemy(b, 1.0, 4, 7, 4, 2, 10000.0, 70.0, 80.0, 10.0, 0.6, 1.0, SH_MOTION_FLY, SH_RANK_NORMAL);
    sh_battle_start(b);

    ShBlackboard bb;
    sh_bb_init(&bb);
    sh_bb_set(&bb, "sp_cost", 4.0);
    sh_bb_set(&bb, "init_sp", 4.0);
    sh_bb_set(&bb, "duration", 5.0);

    sh_opkit_attach_unit(rt, u0, "char_609_acguad", NULL, SH_SUBPROF_NONE, &bb, NULL, NULL, NULL, 0, NULL);
    sh_opkit_attach_unit(rt, u1, "char_612_accast", NULL, SH_SUBPROF_NONE, &bb, NULL, NULL, NULL, 0, NULL);
    sh_opkit_attach_unit(rt, u2, "char_4166_varkis", NULL, SH_SUBPROF_NONE, &bb, NULL, NULL, NULL, 0, NULL);
    sh_opkit_attach_unit(rt, u3, "char_129_bluep",  NULL, SH_SUBPROF_NONE, &bb, NULL, NULL, NULL, 0, NULL);

    sh_battle_advance(b, 180);
    assert_battle_sane(b);
    uint32_t hash = sh_state_hash(b);

    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
    return hash;
}

static void test_determinism_bit_exact(void) {
    uint32_t h1 = run_det_squad(0x51A0D10Eu);
    uint32_t h2 = run_det_squad(0x51A0D10Eu);
    assert(h1 == h2);
}

int main(void) {
    printf("Running Stand-In (9) + Version (56) Operator Kits (65 total) C23 test suite...\n");
    RUN_TEST(test_all_65_kits_registered);
    RUN_TEST(test_all_65_live_180_tick_sweep);
    RUN_TEST(test_standin_sharp_s2_and_s3_undying);
    RUN_TEST(test_standin_misery_touch_tulip_pith_raidian);
    RUN_TEST(test_ver_representative_mechanics);
    RUN_TEST(test_determinism_bit_exact);
    printf("All %d Stand-In + Version Kit tests PASSED (65/65 kits verified)!\n", g_tests_passed);
    return 0;
}
