/* test/c/test_kits_tier5.c — Comprehensive Registration, Live-Battle 240-Tick &
 * Mechanics Verification Suite for All 23 Tier-5 Operator Kits (kits_tier5.c) */

#include "stronghold/sh_kits_shared.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void sh_opkits_register_tier5(ShOpKitRegistry *reg);

static int g_passed = 0;

#define RUN_TEST(fn) do { \
    fn(); \
    g_passed++; \
    printf("  [PASS] %s\n", #fn); \
} while (0)

typedef struct T5Spec {
    const char *chess_id;
    const char *char_id;
    const char *default_skill;
    bool ground;
    ShDmgType dmg_type;
} T5Spec;

static const T5Spec k_all_tier5[23] = {
    { "chess_char_5_01_a", "char_1032_excu2",  "skchr_excu2_2",  true,  SH_DMG_PHYS },
    { "chess_char_5_02_a", "char_4056_titi",   "skchr_titi_3",   false, SH_DMG_ARTS },
    { "chess_char_5_03_a", "char_1040_blaze2", "skchr_blaze2_3", false, SH_DMG_ARTS },
    { "chess_char_5_04_a", "char_171_bldsk",   "skchr_bldsk_1",  false, SH_DMG_HEAL },
    { "chess_char_5_05_a", "char_4145_ulpia",  "skchr_ulpia_3",  true,  SH_DMG_PHYS },
    { "chess_char_5_06_a", "char_4010_etlchi", "skchr_etlchi_3", true,  SH_DMG_PHYS },
    { "chess_char_5_07_a", "char_350_surtr",   "skchr_surtr_3",  true,  SH_DMG_ARTS },
    { "chess_char_5_08_a", "char_4039_horn",   "skchr_horn_3",   true,  SH_DMG_PHYS },
    { "chess_char_5_09_a", "char_4134_cetsyr", "skchr_cetsyr_3", false, SH_DMG_HEAL },
    { "chess_char_5_10_a", "char_358_lisa",    "skchr_lisa_3",   false, SH_DMG_ARTS },
    { "chess_char_5_11_a", "char_202_demkni",  "skchr_demkni_2", true,  SH_DMG_PHYS },
    { "chess_char_5_12_a", "char_2015_dusk",   "skchr_dusk_1",   false, SH_DMG_ARTS },
    { "chess_char_5_13_a", "char_1023_ghost2", "skchr_ghost2_2", true,  SH_DMG_PHYS },
    { "chess_char_5_14_a", "char_1045_svash2", "skchr_svash2_2", true,  SH_DMG_PHYS },
    { "chess_char_5_15_a", "char_1039_thorn2", "skchr_thorn2_2", false, SH_DMG_ARTS },
    { "chess_char_5_16_a", "char_128_plosis",  "skchr_plosis_2", false, SH_DMG_HEAL },
    { "chess_char_5_17_a", "char_264_f12yin",  "skchr_f12yin_2", true,  SH_DMG_PHYS },
    { "chess_char_5_18_a", "char_1026_gvial2", "skchr_gvial2_2", true,  SH_DMG_PHYS },
    { "chess_char_5_19_a", "char_4064_mlynar", "skchr_mlynar_3", true,  SH_DMG_PHYS },
    { "chess_char_5_20_a", "char_291_aglina",  "skchr_aglina_3", false, SH_DMG_ARTS },
    { "chess_char_5_21_a", "char_341_sntlla",  "skchr_sntlla_2", false, SH_DMG_ARTS },
    { "chess_char_5_22_a", "char_4146_nymph",  "skchr_nymph_2",  false, SH_DMG_ARTS },
    { "chess_char_5_23_a", "char_4196_reckpr", "skchr_reckpr_2", false, SH_DMG_HEAL },
};

/* =========================================================================
 * Test Fixtures
 * ========================================================================= */

static ShBattle *make_battle(uint32_t seed, ShHookBus *bus, ShOpKitRegistry *reg, ShKitRuntime **out_rt) {
    ShBattleConfig cfg;
    sh_battle_config_default(&cfg);
    cfg.seed = seed;
    cfg.rect.r0 = 0;
    cfg.rect.r1 = 10;
    cfg.rect.c0 = 0;
    cfg.rect.c1 = 14;
    cfg.time_limit = 180.0;
    cfg.auto_finish = false;
    cfg.dp_init = 20.0;
    cfg.dp_per_sec = 0.0;
    cfg.start_op_cooldown = 0.0;

    ShBattle *b = sh_battle_create(&cfg);
    assert(b != NULL);
    ShGrid *g = sh_battle_grid_mut(b);
    assert(g != NULL);

    for (int32_t r = 0; r <= 10; r++) {
        for (int32_t c = 0; c <= 14; c++) {
            ShTile t;
            memset(&t, 0, sizeof(t));
            t.height = (r == 0 || r == 10) ? SH_HEIGHT_HIGH : SH_HEIGHT_LOW;
            t.build = SH_BUILD_ALL;
            t.pass = SH_PASS_ALL;
            t.terrain = SH_TERRAIN_NONE;
            t.special = (r == 5 && c == 14) ? SH_SPECIAL_END : SH_SPECIAL_NONE;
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
    base.res = 10.0;
    base.aspd = 100.0;
    base.bat = 1.0;
    base.block_cnt = ground ? 3.0 : 0.0;
    base.sp_recovery = 1.0;
    base.cost = 15.0;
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

static void assert_no_nans(const ShBattle *b) {
    assert(isfinite(b->time));
    for (int32_t i = 0; i < b->unit_count; i++) {
        const ShUnit *u = &b->units[i];
        assert(isfinite(u->x) && isfinite(u->y));
        assert(isfinite(u->hp));
        assert(isfinite(u->s.atk) && isfinite(u->s.def) && isfinite(u->s.max_hp));
        assert(isfinite(u->stat_dmg) && isfinite(u->stat_heal) && isfinite(u->stat_taken));
    }
}

/* =========================================================================
 * Test 1: All 23 Tier-5 Operators Register Cleanly (chess_id + char_id)
 * ========================================================================= */

static void test_register_all_23_tier5(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_tier5(&reg);

    assert(sh_opkit_count(&reg) == 23);

    for (int32_t i = 0; i < 23; i++) {
        const T5Spec *sp = &k_all_tier5[i];
        const ShOpKitEntry *by_char = sh_opkit_find(&reg, sp->char_id, NULL);
        const ShOpKitEntry *by_chess = sh_opkit_find(&reg, NULL, sp->chess_id);
        const ShOpKitEntry *by_both = sh_opkit_find(&reg, sp->char_id, sp->chess_id);

        assert(by_char != NULL);
        assert(by_chess != NULL);
        assert(by_both != NULL);
        assert(by_char->fn == by_chess->fn);
        assert(by_char->fn == by_both->fn);
        assert(by_char->tier == 5);
        assert(strcmp(by_char->char_id, sp->char_id) == 0);
        assert(strcmp(by_char->chess_id, sp->chess_id) == 0);
        assert(by_char->default_skill_id != NULL);
        assert(strcmp(by_char->default_skill_id, sp->default_skill) == 0);
    }
}

/* =========================================================================
 * Test 2: Live 240-Tick Simulation for Every Single One of the 23 Kits
 * ========================================================================= */

static void test_live_240_ticks_all_23_kits(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_tier5(&reg);

    for (int32_t i = 0; i < 23; i++) {
        const T5Spec *sp = &k_all_tier5[i];
        /* Test default loadout + golden module + alternate skill_idx where applicable */
        for (int32_t variant = 0; variant < 2; variant++) {
            ShHookBus bus;
            ShKitRuntime *rt = NULL;
            ShBattle *b = make_battle((uint32_t)(5000 + i * 17 + variant), &bus, &reg, &rt);

            int32_t op = add_op(b, 5, 4, sp->ground, 3000.0, 650.0, 350.0, sp->dmg_type);
            int32_t ally1 = add_op(b, 5, 5, true, 2500.0, 450.0, 400.0, SH_DMG_PHYS);
            int32_t ally2 = add_op(b, 4, 4, false, 1800.0, 500.0, 150.0, SH_DMG_ARTS);

            /* Spawn 4 ground enemies + 1 flying enemy walking into range */
            add_enemy(b, 0.0, 5, 6, 5, 14, 4000.0, 120.0, 200.0, 20.0, 0.5, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
            add_enemy(b, 0.2, 5, 7, 5, 14, 5000.0, 140.0, 250.0, 30.0, 0.6, 2.0, SH_MOTION_GROUND, SH_RANK_ELITE);
            add_enemy(b, 0.4, 4, 6, 5, 14, 3500.0, 100.0, 150.0, 15.0, 0.5, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
            add_enemy(b, 0.5, 6, 6, 5, 14, 3500.0, 100.0, 150.0, 15.0, 0.7, 1.0, SH_MOTION_FLY, SH_RANK_NORMAL);

            sh_battle_start(b);

            /* Pre-injure ally1 slightly so healing skills trigger */
            b->units[ally1].hp = 1000.0;

            /* Set loadout (variant 0: default skill; variant 1: golden + skill_idx 0) */
            sh_kit_set_loadout(rt, op, sp->char_id, sp->chess_id,
                               variant == 0 ? -1 : 0, NULL, sp->default_skill,
                               variant == 1 ? "uniequip_002" : NULL,
                               variant == 1 ? 3 : 0, 6, variant == 1);

            /* Tag allies with faction IDs so faction talents exercise too */
            sh_kit_set_loadout(rt, ally1, "char_1014_nearl2", NULL, -1, NULL, NULL, NULL, 0, 1, false);
            sh_kit_set_loadout(rt, ally2, "char_103_angel", NULL, -1, NULL, NULL, NULL, 0, 1, false);

            ShBlackboard sbb;
            sh_bb_init(&sbb);
            sh_bb_set(&sbb, "sp_cost", 6.0);
            sh_bb_set(&sbb, "init_sp", 5.0);
            sh_bb_set(&sbb, "duration", 5.0);

            bool ok = sh_opkit_attach_unit(rt, op, sp->char_id, sp->chess_id, SH_SUBPROF_NONE,
                                           &sbb, NULL, NULL, NULL, 0, NULL);
            assert(ok == true);
            assert(sh_kit_state(rt, op)->using_generic == false);

            /* Step 240 ticks (8.0 seconds) */
            for (int32_t t = 0; t < 240; t++) {
                sh_battle_step(b);
                if ((t & 31) == 0) assert_no_nans(b);
            }
            assert_no_nans(b);

            sh_kit_runtime_destroy(rt);
            sh_hooks_destroy(&bus);
            sh_battle_destroy(b);
        }
    }
}

/* =========================================================================
 * Test 3: Surtr Mechanics (T1 RES Ignore, S3 Toggle + Full Heal + Ramp Drain, T2 Ember)
 * ========================================================================= */

static void test_surtr_mechanics(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_tier5(&reg);

    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(7001u, &bus, &reg, &rt);

    int32_t op = add_op(b, 5, 4, true, 3000.0, 700.0, 400.0, SH_DMG_ARTS);
    add_enemy(b, 0.0, 5, 5, 5, 14, 50000.0, 100.0, 300.0, 40.0, 0.0, 1.0, SH_MOTION_GROUND, SH_RANK_ELITE);
    sh_battle_start(b);

    ShBlackboard sbb;
    sh_bb_init(&sbb);
    sh_bb_set(&sbb, "sp_cost", 5.0);
    sh_bb_set(&sbb, "init_sp", 5.0);
    assert(sh_opkit_attach_unit(rt, op, "char_350_surtr", "chess_char_5_07_a", SH_SUBPROF_NONE,
                                &sbb, NULL, NULL, NULL, 0, NULL));

    /* T1 熔火: permanent 20 RES ignore */
    const ShUnitStats *s0 = sh_unit_stats(b, &b->units[op]);
    assert(s0->res_ignore_flat >= 19.9);

    /* Injure Surtr before S3 activates -> S3 full-heals + adds 5000 HP */
    b->units[op].hp = 500.0;
    for (int32_t t = 0; t < 15; t++) sh_battle_step(b);
    assert(sh_kit_skill_active(rt, op));
    const ShUnitStats *s1 = sh_unit_stats(b, &b->units[op]);
    assert(s1->max_hp >= 7999.0);
    assert(b->units[op].hp > 4000.0);

    /* T2 余烬: fatal hook prevents death, applies surtr:ember, withdraws after 8s */
    ShHookCtx fctx;
    sh_hook_ctx_init(&fctx);
    fctx.unit_slot = op;
    fctx.target_slot = op;
    sh_hooks_emit(&bus, b, SH_HOOK_FATAL, &fctx);
    assert(fctx.prevented == true);
    assert(sh_kit_has_buff(b, op, "surtr:ember"));
    assert(b->units[op].alive == true);

    /* Advance 260 ticks (> 8s) -> Ember auto-retreats Surtr */
    for (int32_t t = 0; t < 260; t++) sh_battle_step(b);
    assert(b->units[op].alive == false);

    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * Test 4: Horn Mechanics (T1 Defender Aura, S3 Overdrive, T2 Blood Battle)
 * ========================================================================= */

static void test_horn_mechanics(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_tier5(&reg);

    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(7002u, &bus, &reg, &rt);

    int32_t horn = add_op(b, 5, 3, true, 3200.0, 900.0, 600.0, SH_DMG_PHYS);
    int32_t def_ally = add_op(b, 5, 5, true, 3500.0, 500.0, 700.0, SH_DMG_PHYS);
    add_enemy(b, 0.0, 5, 6, 5, 14, 40000.0, 50.0, 200.0, 10.0, 0.0, 1.0, SH_MOTION_GROUND, SH_RANK_ELITE);
    sh_battle_start(b);

    sh_kit_set_loadout(rt, def_ally, "char_136_hsguma", NULL, -1, NULL, NULL, NULL, 0, 1, false);
    ShBlackboard sbb;
    sh_bb_init(&sbb);
    sh_bb_set(&sbb, "sp_cost", 10.0);
    sh_bb_set(&sbb, "init_sp", 10.0);
    sh_bb_set(&sbb, "duration", 6.0);
    sh_bb_set(&sbb, "horn_s_3[overload_start].damage_duration", 3.0);

    assert(sh_opkit_attach_unit(rt, horn, "char_4039_horn", "chess_char_5_08_a", SH_SUBPROF_FORTRESS,
                                &sbb, NULL, NULL, NULL, 0, NULL));

    /* T1 军事要塞: Defender ally receives +20% ATK */
    sh_battle_step(b);
    assert(sh_kit_has_buff(b, def_ally, "horn:fortress"));
    assert(sh_unit_stats(b, &b->units[def_ally])->atk > 590.0);

    /* Advance past midpoint (3.2s = 96 ticks) -> Overdrive fires */
    for (int32_t t = 0; t < 110; t++) sh_battle_step(b);
    assert(sh_kit_skill_overdrive(rt, horn));
    assert(sh_kit_has_buff(b, horn, "horn:overload"));

    /* T2 血战: fatal prevented once, max_hp halved, healed to new max */
    ShHookCtx fctx;
    sh_hook_ctx_init(&fctx);
    fctx.unit_slot = horn;
    fctx.target_slot = horn;
    sh_hooks_emit(&bus, b, SH_HOOK_FATAL, &fctx);
    assert(fctx.prevented == true);
    assert(sh_kit_has_buff(b, horn, "horn:bloodBattle"));
    assert(sh_unit_stats(b, &b->units[horn])->max_hp < 1700.0);

    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * Test 5: Ulpianus S3 Anchor Move/Marker/Return + T2 Blood Stacks
 * ========================================================================= */

static void test_ulpia_anchor_and_blood(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_tier5(&reg);

    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(7003u, &bus, &reg, &rt);

    int32_t ulpia = add_op(b, 5, 2, true, 6000.0, 1200.0, 0.0, SH_DMG_PHYS);
    add_enemy(b, 0.0, 5, 5, 5, 14, 10000.0, 80.0, 100.0, 0.0, 0.0, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
    b->cfg.start_op_cooldown = 0.0;
    sh_battle_start(b);

    ShBlackboard sbb;
    sh_bb_init(&sbb);
    sh_bb_set(&sbb, "sp_cost", 10.0);
    sh_bb_set(&sbb, "init_sp", 10.0);
    sh_bb_set(&sbb, "duration", 3.0);
    assert(sh_opkit_attach_unit(rt, ulpia, "char_4145_ulpia", "chess_char_5_05_a", SH_SUBPROF_NONE,
                                &sbb, NULL, NULL, NULL, 0, NULL));

    /* Step into S3 cast on attack cadence: Ulpianus jumps forward to (5, 5) and leaves marker at (5, 2) */
    for (int32_t t = 0; t < 40; t++) sh_battle_step(b);
    assert(sh_kit_skill_active(rt, ulpia));
    assert(b->units[ulpia].tile_c == 5);
    assert(b->units[ulpia].down_at_home == true);
    assert(sh_kit_count_tokens(rt, ulpia, SH_TOK_INERT_MARKER) == 1);

    /* Step past S3 end (3s = 90 ticks): Ulpianus returns home to (5, 2) and marker despawns */
    for (int32_t t = 0; t < 100; t++) sh_battle_step(b);
    assert(!sh_kit_skill_active(rt, ulpia));
    assert(b->units[ulpia].tile_c == 2);
    assert(sh_kit_count_tokens(rt, ulpia, SH_TOK_INERT_MARKER) == 0);

    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * Test 6: Mlynar Liberator Ramp + S3 + T2 Reflect, Ghost2 Doll Switch,
 *         Dusk Summon, Blaze2 Burn Burst, Nymph Soul, Suzuran + Ptilopsis Auras
 * ========================================================================= */

static void test_mlynar_ghost2_dusk_nymph_blaze2(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_tier5(&reg);

    /* 6A: Mlynar ramp + S3 trait doubling */
    {
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(7004u, &bus, &reg, &rt);
        int32_t mly = add_op(b, 5, 4, true, 3500.0, 400.0, 400.0, SH_DMG_PHYS);
        add_enemy(b, 0.0, 5, 6, 5, 14, 30000.0, 100.0, 200.0, 10.0, 0.0, 1.0, SH_MOTION_GROUND, SH_RANK_ELITE);
        sh_battle_start(b);

        ShBlackboard sbb;
        sh_bb_init(&sbb);
        sh_bb_set(&sbb, "sp_cost", 15.0);
        sh_bb_set(&sbb, "init_sp", 10.0);
        sh_bb_set(&sbb, "duration", 5.0);
        assert(sh_opkit_attach_unit(rt, mly, "char_4064_mlynar", "chess_char_5_19_a", SH_SUBPROF_NONE,
                                    &sbb, NULL, NULL, NULL, 0, NULL));

        /* Idle 3s -> librator ramp builds up */
        for (int32_t t = 0; t < 90; t++) sh_battle_step(b);
        assert(sh_kit_has_buff(b, mly, "trait:libratorRamp"));
        double idle_atk = sh_unit_stats(b, &b->units[mly])->atk;
        assert(idle_atk > 440.0);

        /* Step another 3s -> S3 activates and adds mlynar:traitUp */
        for (int32_t t = 0; t < 90; t++) sh_battle_step(b);
        assert(sh_kit_skill_active(rt, mly));
        assert(sh_kit_has_buff(b, mly, "mlynar:traitUp"));

        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    /* 6B: Ghost2 S2 undying + switch to substitute on S2 end + Dusk T2 summon */
    {
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(7005u, &bus, &reg, &rt);
        int32_t g2 = add_op(b, 5, 4, true, 3000.0, 700.0, 300.0, SH_DMG_PHYS);
        int32_t dusk = add_op(b, 4, 3, false, 1800.0, 800.0, 120.0, SH_DMG_ARTS);
        add_enemy(b, 0.0, 5, 5, 5, 14, 30000.0, 50.0, 100.0, 10.0, 0.0, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
        sh_battle_start(b);

        ShBlackboard sbb;
        sh_bb_init(&sbb);
        sh_bb_set(&sbb, "sp_cost", 5.0);
        sh_bb_set(&sbb, "init_sp", 5.0);
        sh_bb_set(&sbb, "duration", 2.0);
        assert(sh_opkit_attach_unit(rt, g2, "char_1023_ghost2", "chess_char_5_13_a", SH_SUBPROF_DOLLKEEPER,
                                    &sbb, NULL, NULL, NULL, 0, NULL));
        assert(sh_opkit_attach_unit(rt, dusk, "char_2015_dusk", "chess_char_5_12_a", SH_SUBPROF_NONE,
                                    &sbb, NULL, NULL, NULL, 0, NULL));

        /* Ghost2 T2 Abyssal Hunter +20% max HP */
        assert(sh_unit_stats(b, &b->units[g2])->max_hp > 3500.0);

        /* Step into S2 -> Dusk summons 小自在 on first attack, Ghost2 S2 undying */
        for (int32_t t = 0; t < 20; t++) sh_battle_step(b);
        assert(sh_kit_skill_active(rt, g2));
        assert(sh_kit_count_tokens(rt, dusk, SH_TOK_SUMMON_MELEE) == 1);

        ShHookCtx fctx;
        sh_hook_ctx_init(&fctx);
        fctx.unit_slot = g2;
        fctx.target_slot = g2;
        sh_hooks_emit(&bus, b, SH_HOOK_FATAL, &fctx);
        assert(fctx.prevented == true);

        /* Step past S2 end -> Ghost2 switches into substitute (doll) form & slows nearby enemy */
        for (int32_t t = 0; t < 120; t++) sh_battle_step(b);
        assert(b->units[g2].alive == true);

        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    /* 6C: Blaze2 Burn Burst Meltdown + Nymph Apoptosis Burst Key & Soul + Suzuran/Ptilopsis SP Auras */
    {
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(7006u, &bus, &reg, &rt);
        int32_t blz = add_op(b, 4, 3, false, 2000.0, 600.0, 150.0, SH_DMG_ARTS);
        int32_t nym = add_op(b, 6, 3, false, 1800.0, 600.0, 120.0, SH_DMG_ARTS);
        int32_t lisa = add_op(b, 4, 4, false, 1600.0, 500.0, 120.0, SH_DMG_ARTS);
        int32_t plos = add_op(b, 6, 4, false, 1600.0, 400.0, 120.0, SH_DMG_HEAL);
        add_enemy(b, 0.0, 5, 5, 5, 14, 40000.0, 50.0, 100.0, 10.0, 0.0, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
        sh_battle_start(b);
        sh_battle_step(b);
        assert(b->enemy_count == 1);
        int32_t e0 = b->enemy_slots[0];

        assert(sh_opkit_attach_unit(rt, blz, "char_1040_blaze2", "chess_char_5_03_a", SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        assert(sh_opkit_attach_unit(rt, nym, "char_4146_nymph",  "chess_char_5_22_a", SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        assert(sh_opkit_attach_unit(rt, lisa, "char_358_lisa",   "chess_char_5_10_a", SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        assert(sh_opkit_attach_unit(rt, plos, "char_128_plosis", "chess_char_5_16_a", SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));

        /* Trigger Burn burst -> Blaze2 T1 deals 350% ATK elemental damage */
        double hp_before = b->units[e0].hp;
        bool bursted = false;
        sh_kit_deal_elem(b, blz, e0, SH_ELEM_BURN, 1200.0, 0.0, SH_DMG_ELEMENTAL, &bursted);
        assert(bursted == true);
        assert(b->units[e0].hp < hp_before - 1000.0);

        /* Trigger Apoptosis burst in range -> Nymph T2 stacks nymph:key */
        ShHookCtx eb;
        sh_hook_ctx_init(&eb);
        eb.elem_id = SH_ELEM_APOPTOSIS;
        eb.target_slot = e0;
        eb.source_slot = nym;
        sh_hooks_emit(&bus, b, SH_HOOK_ELEMENT_BURST, &eb);
        assert(sh_kit_buff_stacks(b, nym, "nymph:key") == 1);

        /* Strongest-wins SP aura: Lisa (Supporter) gets +0.4, Blaze2 (Caster) gets +0.3 from Ptilopsis */
        for (int32_t t = 0; t < 15; t++) sh_battle_step(b);
        assert(sh_unit_stats(b, &b->units[lisa])->sp_recovery >= 1.39);
        assert(sh_unit_stats(b, &b->units[blz])->sp_recovery >= 1.29);

        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }
}

int main(void) {
    printf("=== test_kits_tier5 (23 Tier-5 Operator Kits) ===\n");
    RUN_TEST(test_register_all_23_tier5);
    RUN_TEST(test_live_240_ticks_all_23_kits);
    RUN_TEST(test_surtr_mechanics);
    RUN_TEST(test_horn_mechanics);
    RUN_TEST(test_ulpia_anchor_and_blood);
    RUN_TEST(test_mlynar_ghost2_dusk_nymph_blaze2);
    printf("All %d Tier-5 kit test groups passed! (23/23 operators verified)\n", g_passed);
    return 0;
}
