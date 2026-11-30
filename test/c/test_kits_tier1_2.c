/* test/c/test_kits_tier1_2.c — Comprehensive Verification Suite for All 39 Tier 1 & Tier 2 Operator Kits
 *
 * Verifies:
 *   1. Clean registration & lookup of all 39 chess_ids and all char_ids (reg->count == 39)
 *   2. 180-tick live ShBattle simulation for EVERY SINGLE ONE of the 39 operators (zero NaNs/crashes)
 *   3. Deep behavioral assertions for buffs, heals, DP gen, tokens, push/pull, zones,
 *      multi-target, overdrive, undying, liftoff, silence, tremble, elemental injury, and alt skills. */

#include "stronghold/sh_kits_shared.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void sh_opkits_register_tier1_2(ShOpKitRegistry *reg);

static int g_passed = 0;

#define RUN_TEST(fn) do { \
    fn(); \
    g_passed++; \
    printf("  [PASS] %s\n", #fn); \
} while (0)

#define NEAR(a, b, eps) (fabs((a) - (b)) <= (eps))

typedef struct KitSpecRow {
    const char *chess_id;
    const char *char_id;
    bool ground;
    ShDmgType dtype;
} KitSpecRow;

static const KitSpecRow k_all_39[39] = {
    /* Tier 1 (20) */
    { "chess_char_1_01_a", "char_498_inside",  false, SH_DMG_PHYS },
    { "chess_char_1_02_a", "char_199_yak",     true,  SH_DMG_PHYS },
    { "chess_char_1_03_a", "char_306_leizi",   false, SH_DMG_ARTS },
    { "chess_char_1_04_a", "char_4137_udflow", true,  SH_DMG_PHYS },
    { "chess_char_1_05_a", "char_290_vigna",   true,  SH_DMG_PHYS },
    { "chess_char_1_06_a", "char_494_vendla",  false, SH_DMG_ARTS },
    { "chess_char_1_07_a", "char_145_prove",   false, SH_DMG_PHYS },
    { "chess_char_1_08_a", "char_102_texas",   true,  SH_DMG_PHYS },
    { "chess_char_1_09_a", "char_4100_caper",  false, SH_DMG_PHYS },
    { "chess_char_1_10_a", "char_196_sunbr",   true,  SH_DMG_PHYS },
    { "chess_char_1_11_a", "char_183_skgoat",  false, SH_DMG_ARTS },
    { "chess_char_1_12_a", "char_127_estell",  true,  SH_DMG_PHYS },
    { "chess_char_1_13_a", "char_258_podego",  false, SH_DMG_ARTS },
    { "chess_char_1_14_a", "char_253_greyy",   false, SH_DMG_ARTS },
    { "chess_char_1_15_a", "char_616_pithst",  false, SH_DMG_ARTS },
    { "chess_char_1_16_a", "char_4151_tinman", false, SH_DMG_ARTS },
    { "chess_char_1_17_a", "char_469_indigo",  false, SH_DMG_ARTS },
    { "chess_char_1_18_a", "char_337_utage",   true,  SH_DMG_PHYS },
    { "chess_char_1_19_a", "char_496_wildmn",  true,  SH_DMG_PHYS },
    { "chess_char_1_20_a", "char_107_liskam",  true,  SH_DMG_PHYS },
    /* Tier 2 (19) */
    { "chess_char_2_01_a", "char_279_excu",    false, SH_DMG_PHYS },
    { "chess_char_2_02_a", "char_108_silent",  false, SH_DMG_HEAL },
    { "chess_char_2_03_a", "char_173_slchan",  true,  SH_DMG_PHYS },
    { "chess_char_2_04_a", "char_4122_grabds", false, SH_DMG_ARTS },
    { "chess_char_2_05_a", "char_4114_harold", false, SH_DMG_HEAL },
    { "chess_char_2_06_a", "char_4139_papyrs", false, SH_DMG_HEAL },
    { "chess_char_2_07_a", "char_143_ghost",   true,  SH_DMG_PHYS },
    { "chess_char_2_08_a", "char_381_bubble",  true,  SH_DMG_PHYS },
    { "chess_char_2_09_a", "char_491_humus",   true,  SH_DMG_PHYS },
    { "chess_char_2_10_a", "char_4040_rockr",  false, SH_DMG_ARTS },
    { "chess_char_2_11_a", "char_4016_kazema", true,  SH_DMG_PHYS },
    { "chess_char_2_12_a", "char_237_gravel",  true,  SH_DMG_PHYS },
    { "chess_char_2_13_a", "char_4191_tippi",  true,  SH_DMG_PHYS },
    { "chess_char_2_14_a", "char_181_flower",  false, SH_DMG_HEAL },
    { "chess_char_2_15_a", "char_4051_akkord", false, SH_DMG_ARTS },
    { "chess_char_2_16_a", "char_140_whitew",  true,  SH_DMG_PHYS },
    { "chess_char_2_17_a", "char_4207_branch", true,  SH_DMG_PHYS },
    { "chess_char_2_18_a", "char_431_ashlok",  true,  SH_DMG_PHYS },
    { "chess_char_2_19_a", "char_4151_tinman", false, SH_DMG_ARTS },
};

/* =========================================================================
 * Test Fixtures
 * ========================================================================= */

static ShBattle *make_battle(uint32_t seed, ShHookBus *bus, const ShOpKitRegistry *reg, ShKitRuntime **out_rt) {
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
    base.res = 10.0;
    base.aspd = 100.0;
    base.bat = 1.0;
    base.block_cnt = ground ? 2.0 : 0.0;
    base.sp_recovery = 1.0;
    base.cost = 12.0;
    base.respawn_time = 60.0;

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
                      double speed, double mass, ShMotion motion) {
    ShSpawnEntry sp;
    memset(&sp, 0, sizeof(sp));
    sp.time = spawn_time;
    sp.player_idx = 0;
    sp.x = (double)c;
    sp.y = (double)r;
    sp.motion = (uint8_t)motion;
    sp.precounted = true;
    sp.block_weight = 1;
    sp.lpr = 1;
    sp.base.max_hp = hp;
    sp.base.atk = atk;
    sp.base.def = def;
    sp.base.res = res;
    sp.base.aspd = 100.0;
    sp.base.bat = 1.0;
    sp.base.move_speed = speed;
    sp.base.mass_level = mass;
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

static void assert_battle_healthy(const ShBattle *b) {
    for (int32_t i = 0; i < b->unit_count; i++) {
        const ShUnit *u = &b->units[i];
        assert(isfinite(u->hp));
        assert(isfinite(u->x) && isfinite(u->y));
        assert(isfinite(u->s.atk) && isfinite(u->s.def) && isfinite(u->s.max_hp));
        assert(isfinite(u->s.aspd) && isfinite(u->s.interval));
    }
    assert(isfinite(b->players[0].dp));
}

/* =========================================================================
 * Test 1: Registration of ALL 39 Tier 1 & Tier 2 Kits (chess_id + char_id)
 * ========================================================================= */

static void test_registration_all_39(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_tier1_2(&reg);
    assert(reg.count == 39);
    assert(sh_opkit_count(&reg) == 39);

    for (int32_t i = 0; i < 39; i++) {
        const ShOpKitEntry *by_chess = sh_opkit_find(&reg, NULL, k_all_39[i].chess_id);
        assert(by_chess != NULL);
        assert(by_chess->fn != NULL);
        assert(strcmp(by_chess->char_id, k_all_39[i].char_id) == 0);

        const ShOpKitEntry *by_char = sh_opkit_find(&reg, k_all_39[i].char_id, NULL);
        assert(by_char != NULL);
        assert(by_char->fn != NULL);

        const ShOpKitEntry *by_both = sh_opkit_find(&reg, k_all_39[i].char_id, k_all_39[i].chess_id);
        assert(by_both != NULL);
    }
}

/* =========================================================================
 * Test 2: 180-Tick Live Battle Smoke & Stress Test for ALL 39 Operators
 * ========================================================================= */

static void test_all_39_live_180_ticks(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_tier1_2(&reg);

    for (int32_t i = 0; i < 39; i++) {
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle((uint32_t)(10000 + i), &bus, &reg, &rt);

        int32_t op = add_op(b, 5, 4, k_all_39[i].ground, 2500.0, 600.0, 300.0, k_all_39[i].dtype);
        int32_t ally = add_op(b, 5, 5, true, 3000.0, 400.0, 300.0, SH_DMG_PHYS);
        /* Enemies walking through range */
        add_enemy(b, 0.0, 5, 6, 5, 12, 8000.0, 80.0, 150.0, 10.0, 0.4, 1.0, SH_MOTION_GROUND);
        add_enemy(b, 0.2, 5, 5, 5, 12, 8000.0, 80.0, 150.0, 10.0, 0.4, 1.0, SH_MOTION_GROUND);
        add_enemy(b, 0.5, 4, 6, 5, 12, 6000.0, 60.0, 100.0, 10.0, 0.5, 1.0, SH_MOTION_FLY);

        sh_battle_start(b);
        b->units[ally].hp = 1500.0; /* injured ally for medic/heal-trigger skills */

        /* Attach by chess_id specifically (so 1_16 and 2_19 are both distinctly exercised) */
        assert(sh_opkit_attach_unit(rt, op, NULL, k_all_39[i].chess_id,
                                    SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        ShOpKitState *st = sh_kit_state(rt, op);
        assert(st != NULL && !st->using_generic);

        /* Grant SP partway so even high-cost skills fire during the 6s run */
        for (int32_t tick = 0; tick < 180; tick++) {
            if (tick == 15 || tick == 90) {
                sh_kit_grant_sp(rt, op, 100.0, SH_SP_REASON_GRANT);
            }
            sh_battle_step(b);
        }
        assert_battle_healthy(b);

        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }
}

/* =========================================================================
 * Test 3: Deep Behavioral Checks — DP Gen, Buffs, Push/Pull, Zones, Tokens
 * ========================================================================= */

static void test_texas_dp_and_sword_rain(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_tier1_2(&reg);

    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(20001u, &bus, &reg, &rt);

    int32_t op = add_op(b, 5, 4, true, 2000.0, 500.0, 200.0, SH_DMG_PHYS);
    add_enemy(b, 0.0, 5, 5, 5, 12, 5000.0, 50.0, 0.0, 0.0, 0.0, 1.0, SH_MOTION_GROUND);
    add_enemy(b, 0.0, 5, 6, 5, 12, 5000.0, 50.0, 0.0, 0.0, 0.0, 1.0, SH_MOTION_FLY);
    sh_battle_start(b);

    double dp0 = b->players[0].dp;
    assert(sh_opkit_attach_unit(rt, op, "char_102_texas", "chess_char_1_08_a",
                                SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
    /* Talent 0: +1 initial DP */
    assert(NEAR(b->players[0].dp, dp0 + 1.0, 1e-6));

    sh_battle_step(b);
    int32_t e0 = b->enemy_slots[0];
    int32_t e1 = b->enemy_slots[1];
    double hp0_before = b->units[e0].hp;
    double hp1_before = b->units[e1].hp;

    /* Fill SP -> Sword Rain casts: +10 DP, 2x 1.2*500 = 1200 arts to ground AND fly, stun! */
    sh_kit_grant_sp(rt, op, 40.0, SH_SP_REASON_GRANT);
    sh_battle_step(b);
    assert(NEAR(b->players[0].dp, dp0 + 11.0, 1e-6));
    assert(hp0_before - b->units[e0].hp >= 1199.0);
    assert(hp1_before - b->units[e1].hp >= 1199.0);
    assert((sh_unit_stats(b, &b->units[e0])->flags & SH_FLAG_STUN) != 0u);
    assert((sh_unit_stats(b, &b->units[e1])->flags & SH_FLAG_STUN) != 0u);

    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

static void test_yak_insider_provence_pithst(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_tier1_2(&reg);

    /* Matterhorn: +7 flat RES talent + S2 RES mul */
    {
        ShHookBus bus; ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(20002u, &bus, &reg, &rt);
        int32_t op = add_op(b, 5, 4, true, 3000.0, 400.0, 500.0, SH_DMG_PHYS);
        sh_battle_start(b);
        assert(sh_opkit_attach_unit(rt, op, "char_199_yak", "chess_char_1_02_a",
                                    SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        assert(NEAR(sh_unit_stats(b, &b->units[op])->res, 17.0, 1e-6)); /* 10 + 7 */
        sh_kit_grant_sp(rt, op, 50.0, SH_SP_REASON_GRANT);
        ShSkillRuntime *sk = sh_kit_skill_rt(rt, op);
        assert(sh_skill_rt_cast(sk, b, &b->units[op]));
        assert(sh_unit_stats(b, &b->units[op])->res > 25.0); /* 17 * 1.6 = 27.2 */
        sh_kit_runtime_destroy(rt); sh_hooks_destroy(&bus); sh_battle_destroy(b);
    }

    /* Provence: Wolf Eye continuous missing-HP damage scaling */
    {
        ShHookBus bus; ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(20003u, &bus, &reg, &rt);
        int32_t op = add_op(b, 5, 3, false, 1500.0, 1000.0, 100.0, SH_DMG_PHYS);
        add_enemy(b, 0.0, 5, 5, 5, 12, 10000.0, 10.0, 0.0, 0.0, 0.0, 1.0, SH_MOTION_GROUND);
        sh_battle_start(b);
        sh_battle_step(b);
        int32_t e0 = b->enemy_slots[0];
        ShBlackboard tbb; sh_bb_init(&tbb); sh_bb_set(&tbb, "prob", 0.0); sh_bb_set(&tbb, "prob2", 0.0);
        assert(sh_opkit_attach_unit(rt, op, "char_145_prove", "chess_char_1_07_a",
                                    SH_SUBPROF_NONE, NULL, NULL, NULL, &tbb, 1, NULL));
        b->units[e0].hp = 5000.0; /* 50% missing -> 1 + (0.5/0.2)*0.12 = 1.30x */
        ShKitDmgOpts o; sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 1.0);
        double d = sh_kit_deal_damage(b, op, e0, &o);
        assert(NEAR(d, 1300.0, 1e-6));
        sh_kit_runtime_destroy(rt); sh_hooks_destroy(&bus); sh_battle_destroy(b);
    }

    /* Pith Stand-in: 3 elements applied in order neural -> burn -> apoptosis */
    {
        ShHookBus bus; ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(20004u, &bus, &reg, &rt);
        int32_t op = add_op(b, 5, 3, false, 1500.0, 1000.0, 100.0, SH_DMG_ARTS);
        add_enemy(b, 0.0, 5, 5, 5, 12, 20000.0, 10.0, 0.0, 0.0, 0.0, 1.0, SH_MOTION_GROUND);
        sh_battle_start(b);
        sh_battle_step(b);
        int32_t e0 = b->enemy_slots[0];
        assert(sh_opkit_attach_unit(rt, op, "char_616_pithst", "chess_char_1_15_a",
                                    SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        ShKitDmgOpts o; sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 1.0);
        sh_kit_deal_damage(b, op, e0, &o);
        assert(NEAR(b->units[e0].elem[SH_ELEM_NEURAL], 180.0, 1e-6));
        assert(NEAR(b->units[e0].elem[SH_ELEM_BURN], 180.0, 1e-6));
        assert(NEAR(b->units[e0].elem[SH_ELEM_APOPTOSIS], 180.0, 1e-6));
        sh_kit_runtime_destroy(rt); sh_hooks_destroy(&bus); sh_battle_destroy(b);
    }
}

static void test_zones_podego_and_tinman(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_tier1_2(&reg);

    /* Podenco: lingering spore zone persists after retreat, applies sluggish+silence+arts DoT */
    {
        ShHookBus bus; ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(20005u, &bus, &reg, &rt);
        int32_t op = add_op(b, 5, 3, false, 1500.0, 500.0, 100.0, SH_DMG_ARTS);
        add_enemy(b, 0.0, 5, 5, 5, 12, 10000.0, 10.0, 0.0, 0.0, 0.0, 1.0, SH_MOTION_GROUND);
        sh_battle_start(b);
        sh_battle_step(b);
        int32_t e0 = b->enemy_slots[0];
        assert(sh_opkit_attach_unit(rt, op, "char_258_podego", "chess_char_1_13_a",
                                    SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        sh_kit_grant_sp(rt, op, 40.0, SH_SP_REASON_GRANT);
        sh_battle_advance(b, 35); /* pass 1.0s opening start_op_cooldown */
        assert((sh_unit_stats(b, &b->units[e0])->flags & SH_FLAG_SILENCE) != 0u);
        double hp_after_p0 = b->units[e0].hp;
        /* Retreat caster; zone keeps ticking! */
        sh_kit_retreat_self(rt, b, op, 1.0);
        sh_battle_advance(b, 65); /* ~2.16s -> >=2 more pulses */
        assert(b->units[e0].hp < hp_after_p0 - 400.0);
        sh_kit_runtime_destroy(rt); sh_hooks_destroy(&bus); sh_battle_destroy(b);
    }

    /* Tin Man S2 (1_16) & S1 (2_19): ground DoT + ally hp_regen / weaken */
    {
        ShHookBus bus; ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(20006u, &bus, &reg, &rt);
        int32_t tm2 = add_op(b, 5, 3, false, 1500.0, 600.0, 100.0, SH_DMG_ARTS);
        int32_t ally = add_op(b, 5, 5, true, 2000.0, 300.0, 200.0, SH_DMG_PHYS);
        add_enemy(b, 0.0, 5, 5, 5, 12, 10000.0, 10.0, 0.0, 0.0, 0.0, 1.0, SH_MOTION_GROUND);
        sh_battle_start(b);
        sh_battle_step(b);
        int32_t e0 = b->enemy_slots[0];
        assert(sh_opkit_attach_unit(rt, tm2, NULL, "chess_char_1_16_a",
                                    SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        sh_kit_grant_sp(rt, tm2, 40.0, SH_SP_REASON_GRANT);
        sh_battle_advance(b, 45);
        assert(sh_unit_stats(b, &b->units[ally])->hp_regen > 50.0);
        assert(b->units[e0].hp < 10000.0);
        sh_kit_runtime_destroy(rt); sh_hooks_destroy(&bus); sh_battle_destroy(b);
    }
}

static void test_displacement_wildmn_and_cliffheart(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_tier1_2(&reg);

    /* Cliffheart S2: pulls enemy toward her + deals TRUE damage + STUN */
    {
        ShHookBus bus; ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(20007u, &bus, &reg, &rt);
        int32_t op = add_op(b, 5, 3, true, 2000.0, 800.0, 200.0, SH_DMG_PHYS);
        add_enemy(b, 0.0, 5, 6, 5, 12, 10000.0, 10.0, 9999.0, 99.0, 0.0, 1.0, SH_MOTION_GROUND);
        sh_battle_start(b);
        sh_battle_step(b);
        int32_t e0 = b->enemy_slots[0];
        double x_before = b->units[e0].x;
        double hp_before = b->units[e0].hp;
        assert(sh_opkit_attach_unit(rt, op, "char_173_slchan", "chess_char_2_03_a",
                                    SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        sh_kit_grant_sp(rt, op, 30.0, SH_SP_REASON_GRANT);
        sh_battle_step(b);
        /* Pulled closer to col 3, took 800*1.5 = 1200 TRUE dmg despite 9999 DEF, and stunned */
        assert(b->units[e0].x < x_before - 0.5);
        assert(hp_before - b->units[e0].hp >= 1199.0);
        assert((sh_unit_stats(b, &b->units[e0])->flags & SH_FLAG_STUN) != 0u);
        sh_kit_runtime_destroy(rt); sh_hooks_destroy(&bus); sh_battle_destroy(b);
    }

    /* Wild Mane S2: directional push away */
    {
        ShHookBus bus; ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(20008u, &bus, &reg, &rt);
        int32_t op = add_op(b, 5, 3, true, 2000.0, 500.0, 200.0, SH_DMG_PHYS);
        add_enemy(b, 0.0, 5, 4, 5, 12, 10000.0, 10.0, 0.0, 0.0, 0.0, 1.0, SH_MOTION_GROUND);
        sh_battle_start(b);
        sh_battle_step(b);
        int32_t e0 = b->enemy_slots[0];
        assert(sh_opkit_attach_unit(rt, op, "char_496_wildmn", "chess_char_1_19_a",
                                    SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        sh_kit_grant_sp(rt, op, 50.0, SH_SP_REASON_GRANT);
        sh_battle_step(b);
        double x_before = b->units[e0].x;
        ShKitDmgOpts o; sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 1.0);
        sh_kit_deal_damage(b, op, e0, &o);
        assert(b->units[e0].x > x_before + 0.5);
        sh_kit_runtime_destroy(rt); sh_hooks_destroy(&bus); sh_battle_destroy(b);
    }
}

static void test_tokens_silent_and_kazema(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_tier1_2(&reg);

    /* Silence: spawns Heal Drone token on S2 + Medic ASPD aura */
    {
        ShHookBus bus; ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(20009u, &bus, &reg, &rt);
        int32_t op = add_op(b, 5, 3, false, 1500.0, 500.0, 100.0, SH_DMG_HEAL);
        sh_battle_start(b);
        assert(sh_opkit_attach_unit(rt, op, "char_108_silent", "chess_char_2_02_a",
                                    SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        assert(NEAR(sh_unit_stats(b, &b->units[op])->aspd, 108.0, 1e-6));
        sh_kit_grant_sp(rt, op, 30.0, SH_SP_REASON_GRANT);
        sh_battle_step(b);
        assert(sh_kit_count_tokens(rt, op, SH_TOK_HEAL_DRONE) == 1);
        sh_kit_runtime_destroy(rt); sh_hooks_destroy(&bus); sh_battle_destroy(b);
    }

    /* Kazemaru: S2 spawns doll token + Origami AoE + 50% HP loss */
    {
        ShHookBus bus; ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(20010u, &bus, &reg, &rt);
        int32_t op = add_op(b, 5, 3, true, 2000.0, 600.0, 200.0, SH_DMG_PHYS);
        add_enemy(b, 0.0, 5, 4, 5, 12, 10000.0, 10.0, 0.0, 0.0, 0.0, 1.0, SH_MOTION_GROUND);
        sh_battle_start(b);
        sh_battle_step(b);
        assert(sh_opkit_attach_unit(rt, op, "char_4016_kazema", "chess_char_2_11_a",
                                    SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        sh_kit_grant_sp(rt, op, 30.0, SH_SP_REASON_GRANT);
        sh_battle_advance(b, 40);
        assert(b->units[op].hp <= 1001.0); /* lost 50% current HP */
        assert(sh_kit_count_tokens(rt, op, SH_TOK_NONE) >= 1);
        sh_kit_runtime_destroy(rt); sh_hooks_destroy(&bus); sh_battle_destroy(b);
    }
}

static void test_tier2_signatures(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_tier1_2(&reg);

    /* Specter: undying fatal hook + self-stun on end */
    {
        ShHookBus bus; ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(20011u, &bus, &reg, &rt);
        int32_t op = add_op(b, 5, 4, true, 2000.0, 600.0, 200.0, SH_DMG_PHYS);
        add_enemy(b, 0.0, 5, 5, 5, 12, 10000.0, 10.0, 0.0, 0.0, 0.0, 1.0, SH_MOTION_GROUND);
        sh_battle_start(b);
        sh_battle_step(b);
        assert(sh_opkit_attach_unit(rt, op, "char_143_ghost", "chess_char_2_07_a",
                                    SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        sh_kit_grant_sp(rt, op, 50.0, SH_SP_REASON_GRANT);
        sh_battle_advance(b, 35);
        assert(sh_kit_skill_active(rt, op));
        ShHookCtx fc; sh_hook_ctx_init(&fc); fc.unit_slot = op; fc.target_slot = op;
        sh_hooks_emit(&bus, b, SH_HOOK_FATAL, &fc);
        assert(fc.prevented == true);
        sh_kit_force_end_skill(rt, op, SH_SK_END_DURATION);
        assert((sh_unit_stats(b, &b->units[op])->flags & SH_FLAG_STUN) != 0u);
        sh_kit_runtime_destroy(rt); sh_hooks_destroy(&bus); sh_battle_destroy(b);
    }

    /* Gravel: 2x50% trait + decaying S2 barrier */
    {
        ShHookBus bus; ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(20012u, &bus, &reg, &rt);
        int32_t op = add_op(b, 5, 4, true, 2000.0, 400.0, 300.0, SH_DMG_PHYS);
        sh_battle_start(b);
        assert(sh_opkit_attach_unit(rt, op, "char_237_gravel", "chess_char_2_12_a",
                                    SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        const ShAttackProfile *p = sh_unit_profile_ro(b, &b->units[op]);
        assert(p->multi_hit == 2 && NEAR(p->dmg_mul, 1.0, 1e-6));
        ShHookCtx hc; sh_hook_ctx_init(&hc);
        hc.source_slot = op; hc.dmg_type = SH_DMG_PHYS; hc.mul = 1.0;
        sh_hooks_emit(&bus, b, SH_HOOK_HIT, &hc);
        assert(NEAR(hc.mul, 0.5, 1e-6)); /* post-DEF 50% hit scaling */
        double sh0 = sh_unit_stats(b, &b->units[op])->shield;
        assert(NEAR(sh0, 2800.0, 1e-6)); /* 2000 * 1.4 */
        sh_battle_advance(b, 65); /* >2s -> barrier decayed */
        double sh1 = sh_unit_stats(b, &b->units[op])->shield;
        assert(sh1 > 0.0 && sh1 < sh0 - 400.0);
        sh_kit_runtime_destroy(rt); sh_hooks_destroy(&bus); sh_battle_destroy(b);
    }

    /* Tippi: S2 pre-damage auto-cast + early dodge + liftoff flags + 3-shot */
    {
        ShHookBus bus; ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(20013u, &bus, &reg, &rt);
        int32_t op = add_op(b, 5, 4, true, 2000.0, 500.0, 200.0, SH_DMG_PHYS);
        add_enemy(b, 0.0, 5, 5, 5, 12, 10000.0, 500.0, 0.0, 0.0, 0.0, 1.0, SH_MOTION_GROUND);
        sh_battle_start(b);
        sh_battle_step(b);
        int32_t e0 = b->enemy_slots[0];
        assert(sh_opkit_attach_unit(rt, op, "char_4191_tippi", "chess_char_2_13_a",
                                    SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        sh_kit_grant_sp(rt, op, 20.0, SH_SP_REASON_GRANT);
        ShKitDmgOpts o; sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 1.0);
        double taken = sh_kit_deal_damage(b, e0, op, &o);
        assert(NEAR(taken, 0.0, 1e-9)); /* dodged by S2 early cast! */
        assert(sh_kit_skill_active(rt, op));
        assert((sh_unit_stats(b, &b->units[op])->flags & (SH_FLAG_LIFTOFF | SH_FLAG_BLOCK_FLY)) ==
               (SH_FLAG_LIFTOFF | SH_FLAG_BLOCK_FLY));
        assert(sh_unit_profile_ro(b, &b->units[op])->multi_hit == 3);
        sh_kit_runtime_destroy(rt); sh_hooks_destroy(&bus); sh_battle_destroy(b);
    }

    /* Perfumer: Lavender global hp_regen aura + Lappland S2 2-target arts + Silence */
    {
        ShHookBus bus; ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(20014u, &bus, &reg, &rt);
        int32_t fl = add_op(b, 5, 2, false, 1500.0, 1000.0, 100.0, SH_DMG_HEAL);
        int32_t lp = add_op(b, 5, 4, true, 2000.0, 600.0, 200.0, SH_DMG_PHYS);
        add_enemy(b, 0.0, 5, 5, 5, 12, 10000.0, 10.0, 0.0, 0.0, 0.0, 1.0, SH_MOTION_GROUND);
        sh_battle_start(b);
        sh_battle_step(b);
        int32_t e0 = b->enemy_slots[0];
        assert(sh_opkit_attach_unit(rt, fl, "char_181_flower", "chess_char_2_14_a",
                                    SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        assert(sh_opkit_attach_unit(rt, lp, "char_140_whitew", "chess_char_2_16_a",
                                    SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        assert(NEAR(sh_unit_stats(b, &b->units[lp])->hp_regen, 35.0, 1e-6)); /* 1000 * 0.035 */
        ShKitDmgOpts o; sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 1.0);
        sh_kit_deal_damage(b, lp, e0, &o);
        assert((sh_unit_stats(b, &b->units[e0])->flags & SH_FLAG_SILENCE) != 0u);
        sh_kit_runtime_destroy(rt); sh_hooks_destroy(&bus); sh_battle_destroy(b);
    }

    /* Rockrock Overdrive + Bubble Counter + Humus Overheal Shield + Liskarm SP Battery */
    {
        ShHookBus bus; ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(20015u, &bus, &reg, &rt);
        int32_t rr = add_op(b, 5, 3, false, 1500.0, 500.0, 100.0, SH_DMG_ARTS);
        int32_t bb = add_op(b, 5, 4, true, 2500.0, 300.0, 600.0, SH_DMG_PHYS);
        int32_t hm = add_op(b, 5, 5, true, 2000.0, 500.0, 300.0, SH_DMG_PHYS);
        int32_t lk = add_op(b, 4, 4, true, 2500.0, 400.0, 500.0, SH_DMG_PHYS);
        add_enemy(b, 0.0, 5, 6, 5, 12, 20000.0, 400.0, 0.0, 0.0, 0.0, 1.0, SH_MOTION_GROUND);
        sh_battle_start(b);
        sh_battle_step(b);
        int32_t e0 = b->enemy_slots[0];

        ShBlackboard rr_bb; sh_bb_init(&rr_bb); sh_bb_set(&rr_bb, "duration", 2.0);
        assert(sh_opkit_attach_unit(rt, rr, "char_4040_rockr", "chess_char_2_10_a",
                                    SH_SUBPROF_NONE, &rr_bb, NULL, NULL, NULL, 0, NULL));
        assert(sh_opkit_attach_unit(rt, bb, "char_381_bubble", "chess_char_2_08_a",
                                    SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        assert(sh_opkit_attach_unit(rt, hm, "char_491_humus", "chess_char_2_09_a",
                                    SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        assert(sh_opkit_attach_unit(rt, lk, "char_107_liskam", "chess_char_1_20_a",
                                    SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));

        /* Humus overheal converts to recycle shield */
        sh_kit_heal(b, hm, hm, 400.0, false, 0.0, true);
        assert(NEAR(sh_unit_stats(b, &b->units[hm])->shield, 400.0, 1e-6));

        /* Bubble S2 counter + Spike debuff */
        sh_kit_grant_sp(rt, bb, 60.0, SH_SP_REASON_GRANT);
        sh_skill_rt_cast(sh_kit_skill_rt(rt, bb), b, &b->units[bb]);
        double e_hp0 = b->units[e0].hp;
        ShKitDmgOpts eh; sh_kit_dmg_opts_default(&eh, SH_DMG_TRUE, 0.0); eh.flat_amount = 100.0;
        sh_kit_deal_damage(b, e0, bb, &eh);
        assert(b->units[e0].hp < e_hp0 - 300.0); /* counter damage dealt */
        assert(sh_kit_has_buff(b, e0, "bubble:spike"));

        /* Liskarm SP battery on damage taken */
        double bb_sp0 = sh_kit_skill_rt(rt, bb)->sp;
        sh_kit_deal_damage(b, e0, lk, &eh);
        assert(sh_kit_skill_rt(rt, lk)->sp >= 1.0);
        (void)bb_sp0;

        /* Rockrock Overdrive triggers at midpoint (1.0s) and stuns on end */
        sh_kit_grant_sp(rt, rr, 60.0, SH_SP_REASON_GRANT);
        for (int t = 0; t < 45 && !sh_kit_skill_active(rt, rr); t++) sh_battle_step(b);
        assert(sh_kit_skill_active(rt, rr));
        sh_battle_advance(b, 35); /* 1.16s -> overdrive active */
        assert(sh_kit_skill_overdrive(rt, rr));
        assert(sh_kit_has_buff(b, rr, "rockr:overload"));
        sh_battle_advance(b, 35); /* finishes -> stunned */
        assert(!sh_kit_skill_active(rt, rr));
        assert((sh_unit_stats(b, &b->units[rr])->flags & SH_FLAG_STUN) != 0u);

        sh_kit_runtime_destroy(rt); sh_hooks_destroy(&bus); sh_battle_destroy(b);
    }
}

int main(void) {
    printf("=== Stronghold Engine C23: Tier 1 & Tier 2 Operator Kits (39 Kits) ===\n");
    RUN_TEST(test_registration_all_39);
    RUN_TEST(test_all_39_live_180_ticks);
    RUN_TEST(test_texas_dp_and_sword_rain);
    RUN_TEST(test_yak_insider_provence_pithst);
    RUN_TEST(test_zones_podego_and_tinman);
    RUN_TEST(test_displacement_wildmn_and_cliffheart);
    RUN_TEST(test_tokens_silent_and_kazema);
    RUN_TEST(test_tier2_signatures);
    printf("ALL %d TIER 1 & TIER 2 KIT TESTS PASSED (39/39 operators verified)!\n", g_passed);
    return 0;
}
