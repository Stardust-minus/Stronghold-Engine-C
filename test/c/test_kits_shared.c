/* test/c/test_kits_shared.c — Comprehensive Unit & Live ShBattle Integration Tests
 * for the Pure-C23 Shared Operator Kit Runtime (sh_kits_shared.h / kits_shared.c) */

#include "stronghold/sh_kits_shared.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_tests_passed = 0;

#define RUN_TEST(fn) do { \
    fn(); \
    g_tests_passed++; \
    printf("  [PASS] %s\n", #fn); \
} while (0)

#define NEAR(a, b, eps) (fabs((a) - (b)) <= (eps))

/* =========================================================================
 * Test Fixtures
 * ========================================================================= */

static ShBattle *make_battle(uint32_t seed, ShHookBus *bus, ShKitRuntime **out_rt) {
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

    if (bus) {
        sh_hooks_init(bus);
        sh_battle_attach_hooks(b, bus);
    }
    if (out_rt && bus) {
        ShKitRuntime *rt = sh_kit_runtime_create();
        assert(rt != NULL);
        assert(sh_kit_runtime_install(rt, b, bus, NULL));
        *out_rt = rt;
    }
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
    sp.base.bat = 1.0;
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

/* =========================================================================
 * Test 1: Per-Unit State, Loadout, Blackboard Lookups & Utility Primitives
 * ========================================================================= */

static void test_runtime_state_and_blackboard(void) {
    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(1001u, &bus, &rt);

    int32_t u0 = add_op(b, 5, 4, true, 2000.0, 500.0, 300.0, SH_DMG_PHYS);
    int32_t u1 = add_op(b, 5, 5, true, 2000.0, 500.0, 300.0, SH_DMG_PHYS);
    sh_battle_start(b);

    ShOpKitState *st = sh_kit_state(rt, u0);
    assert(st != NULL);
    st->f[0] = 3.5;
    st->i[2] = 7;
    st->flags |= SH_KIT_ST_FLAG_TRIGGERED | SH_KIT_ST_FLAG_LEADER_TAG0;
    assert(sh_kit_state_unit(&b->units[u0]) == st);
    assert(NEAR(st->f[0], 3.5, 1e-12));
    assert(st->i[2] == 7);

    assert(sh_kit_set_loadout(rt, u0, "char_1035_wisdel", "chess_char_6_99_a",
                              2, "skchr_wisdel_3", "skchr_wisdel_3",
                              "uniequip_002_wisdel", 3, 6, true));
    assert(st->skill_idx == 2);
    assert(st->module_id != NULL && strcmp(st->module_id, "uniequip_002_wisdel") == 0);
    assert(st->module_stage == 3);
    assert(st->potential == 6);
    assert(st->golden == true);
    assert(sh_kit_on_default_skill(&b->units[u0]) == true);
    assert(sh_kit_is_selected_skill(&b->units[u0], "skchr_wisdel_3") == true);
    assert(sh_kit_is_selected_skill(&b->units[u0], "skchr_wisdel_2") == false);

    ShBlackboard sbb, tbb, mbb, tal[2];
    sh_bb_init(&sbb);
    sh_bb_set(&sbb, "atk", 1.8);
    sh_bb_set(&sbb, "attack@atk_scale_3", 2.2);
    sh_bb_set(&sbb, "mlyss_s_1[cost].interval", 1.364);
    sh_bb_set(&sbb, "amiya3_s_2[debuff]duration", 4.0);
    sh_bb_init(&tbb);
    sh_bb_set(&tbb, "append_atk_scale", 0.5);
    sh_bb_init(&mbb);
    sh_bb_set(&mbb, "ep_damage_ratio", 0.12);
    sh_bb_init(&tal[0]);
    sh_bb_set(&tal[0], "prob", 0.25);
    sh_bb_init(&tal[1]);
    sh_bb_set(&tal[1], "max_stack_cnt", 3.0);

    assert(sh_kit_set_blackboards(rt, u0, &sbb, &tbb, &mbb, tal, 2));
    assert(NEAR(sh_kit_bb(&b->units[u0], "atk", 0.0), 1.8, 1e-12));
    assert(NEAR(sh_kit_bb(&b->units[u0], "atk_scale_3", 0.0), 2.2, 1e-12));
    assert(NEAR(sh_kit_bb(&b->units[u0], "interval", 0.0), 1.364, 1e-12));
    assert(NEAR(sh_kit_bb(&b->units[u0], "duration", 0.0), 4.0, 1e-12));
    assert(NEAR(sh_kit_bb(&b->units[u0], "missing_key", 9.9), 9.9, 1e-12));
    assert(NEAR(sh_kit_trait_bb(&b->units[u0], "append_atk_scale", 0.0), 0.5, 1e-12));
    assert(NEAR(sh_kit_module_bb(&b->units[u0], "ep_damage_ratio", 0.0), 0.12, 1e-12));
    assert(NEAR(sh_kit_talent_bb(&b->units[u0], 0, "prob", 0.0), 0.25, 1e-12));
    assert(NEAR(sh_kit_talent_bb(&b->units[u0], 1, "max_stack_cnt", 0.0), 3.0, 1e-12));

    /* Utility checks */
    assert(sh_kit_front_ally(b, &b->units[u0]) == u1);
    assert(sh_kit_unit_lonely(b, &b->units[u0], false) == false);
    assert(sh_kit_is_leader(b, rt, &b->units[u0], SH_KIT_ST_FLAG_LEADER_TAG0) == true);
    assert(sh_kit_once(rt, "global:init") == true);
    assert(sh_kit_once(rt, "global:init") == false);
    sh_kit_bstate_set(rt, "shared:counter", 42.0);
    assert(NEAR(sh_kit_bstate_get(rt, "shared:counter", 0.0), 42.0, 1e-12));
    assert(NEAR(sh_kit_bat_mod(-0.5, 2.0, false), -0.25, 1e-12));
    assert(NEAR(sh_kit_bat_mod(0.7, 2.0, true), -0.3, 1e-12));
    assert(NEAR(sh_kit_resist_value(-0.5), 0.5, 1e-12));

    /* Funnel ramp per-target */
    double f0 = sh_kit_funnel_step(rt, b, u0, 101, 0.2, 0.15, 1.1);
    double f0_same_tick = sh_kit_funnel_step(rt, b, u0, 101, 0.2, 0.15, 1.1);
    assert(NEAR(f0, 0.2, 1e-12) && NEAR(f0_same_tick, 0.2, 1e-12));
    b->time += 1.0;
    double f1 = sh_kit_funnel_step(rt, b, u0, 101, 0.2, 0.15, 1.1);
    assert(NEAR(f1, 0.35, 1e-12));
    int32_t keep[1] = {999};
    sh_kit_funnel_prune(rt, u0, keep, 1);
    double f_reset = sh_kit_funnel_step(rt, b, u0, 101, 0.2, 0.15, 1.1);
    assert(NEAR(f_reset, 0.2, 1e-12));

    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * Test 2: Damage Primitives (PHYS/ARTS/TRUE/CRIT/IGNORE/BYPASS DODGE)
 * ========================================================================= */

static void test_damage_phys_arts_true_crit_ignore_dodge(void) {
    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(2002u, &bus, &rt);

    int32_t op = add_op(b, 5, 4, true, 2000.0, 1000.0, 200.0, SH_DMG_PHYS);
    add_enemy(b, 0.0, 5, 6, 5, 12, 20000.0, 100.0, 400.0, 50.0, 0.0, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
    sh_battle_start(b);
    sh_battle_step(b);
    assert(b->enemy_count == 1);
    int32_t e0 = b->enemy_slots[0];

    /* Physical with DEF ignore flat=100, pct=0.5 -> eff DEF = (400-100)*0.5 = 150 -> dmg = 1000-150 = 850 */
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 1.0);
    o.def_ignore_flat = 100.0;
    o.def_ignore_pct = 0.5;
    double d1 = sh_kit_deal_damage(b, op, e0, &o);
    assert(NEAR(d1, 850.0, 1e-6));

    /* Arts with RES ignore flat=10, pct=0.5 -> eff RES = (50-10)*0.5 = 20 -> dmg = 1000 * 0.8 = 800 */
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 1.0);
    o.res_ignore_flat = 10.0;
    o.res_ignore_pct = 0.5;
    double d2 = sh_kit_deal_damage(b, op, e0, &o);
    assert(NEAR(d2, 800.0, 1e-6));

    /* True damage + guaranteed crit 2.0x -> 1000 * 1.5 * 2.0 = 3000 */
    sh_kit_dmg_opts_default(&o, SH_DMG_TRUE, 1.5);
    o.crit_chance = 1.0;
    o.crit_mul = 2.0;
    double d3 = sh_kit_deal_damage(b, op, e0, &o);
    assert(NEAR(d3, 3000.0, 1e-6));

    /* Dodge 100% blocked normally, bypassed with bypass_dodge = true */
    sh_kit_add_dodge(b, e0, e0, "test:dodge100", 1.0, 1.0, 10.0);
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 1.0);
    double d_dodged = sh_kit_deal_damage(b, op, e0, &o);
    assert(NEAR(d_dodged, 0.0, 1e-9));

    o.bypass_dodge = true;
    double d_bypass = sh_kit_deal_damage(b, op, e0, &o);
    assert(NEAR(d_bypass, 600.0, 1e-6)); /* 1000 - 400 DEF */

    /* Shield absorbed by normal damage, bypassed by lose_hp */
    sh_kit_add_shield(b, e0, e0, "test:sh", 5000.0, 10.0, 0);
    double hp_before = b->units[e0].hp;
    sh_kit_dmg_opts_default(&o, SH_DMG_TRUE, 0.0);
    o.flat_amount = 500.0;
    o.lose_hp = true;
    double d_lose = sh_kit_deal_damage(b, op, e0, &o);
    assert(NEAR(d_lose, 500.0, 1e-6));
    assert(NEAR(b->units[e0].hp, hp_before - 500.0, 1e-6));

    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * Test 3: Splash, In-Range (Operator & Custom Offsets) & Chain Bounce
 * ========================================================================= */

static void test_splash_in_range_and_chain(void) {
    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(3003u, &bus, &rt);

    int32_t op = add_op(b, 5, 3, false, 1500.0, 500.0, 100.0, SH_DMG_ARTS);
    /* 3 ground enemies forming a chain + 1 flying enemy */
    add_enemy(b, 0.0, 5, 5, 5, 12, 5000.0, 50.0, 0.0, 0.0, 0.0, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
    add_enemy(b, 0.0, 5, 6, 5, 12, 5000.0, 50.0, 0.0, 0.0, 0.0, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
    add_enemy(b, 0.0, 5, 7, 5, 12, 5000.0, 50.0, 0.0, 0.0, 0.0, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
    add_enemy(b, 0.0, 5, 5, 5, 12, 5000.0, 50.0, 0.0, 0.0, 0.0, 1.0, SH_MOTION_FLY, SH_RANK_NORMAL);
    sh_battle_start(b);
    sh_battle_step(b);
    assert(b->enemy_count == 4);

    /* Splash around (5,5) radius 1.1 ground_only -> hits (5,5) ground & (5,6) ground, skips flyer and (5,7) */
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 1.0);
    int32_t hits = 0;
    double d_sp = sh_kit_deal_splash(b, op, 5.0, 5.0, 1.1, &o, false, true, 0, &hits);
    assert(hits == 2);
    assert(NEAR(d_sp, 1000.0, 1e-6));

    /* In-range custom offset [0, 2] facing RIGHT from (5,3) -> tile (5,5): hits both ground & fly */
    static const int32_t k_custom[2] = {0, 2};
    int32_t rhits = 0;
    double d_rng = sh_kit_deal_in_range(b, op, k_custom, 1, &o, true, false, 0, &rhits);
    assert(rhits == 2);
    assert(NEAR(d_rng, 1000.0, 1e-6));

    /* Chain attack from (5,5) ground: 3 targets, 0.8 bounce decay, 1.5 radius, 0.5s sluggish */
    int32_t primary = b->enemy_slots[0];
    int32_t chain_slots[8];
    int32_t chain_n = 0;
    double d_ch = sh_kit_deal_chain(b, op, primary, &o, 3, 0.8, 1.5, 0.5, false, chain_slots, &chain_n);
    assert(chain_n == 3);
    /* 500 + 400 + 320 = 1220 */
    assert(NEAR(d_ch, 1220.0, 1e-6));
    /* Every bounced target received sluggish (move_mul = 0.2) */
    for (int32_t i = 0; i < chain_n; i++) {
        assert(sh_unit_find_buff(b, &b->units[chain_slots[i]], 0x57A70000u + SH_STATUS_SLUGGISH) >= 0);
    }

    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * Test 4: Elemental Injury, Hook Amp & Burst Bonus
 * ========================================================================= */

static int g_elem_burst_hooks = 0;

static void on_elem_hit_amp(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    (void)b; (void)user_ctx;
    ctx->mul *= 1.25;
}

static void on_elem_burst_count(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    (void)b; (void)ctx; (void)user_ctx;
    g_elem_burst_hooks++;
}

static void test_elemental_injury_and_burst_bonus(void) {
    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(4004u, &bus, &rt);

    int32_t op = add_op(b, 5, 3, false, 1500.0, 1000.0, 100.0, SH_DMG_ARTS);
    add_enemy(b, 0.0, 5, 5, 5, 12, 30000.0, 50.0, 0.0, 0.0, 0.0, 1.0, SH_MOTION_GROUND, SH_RANK_ELITE);
    sh_battle_start(b);
    sh_battle_step(b);
    int32_t e0 = b->enemy_slots[0];

    g_elem_burst_hooks = 0;
    sh_hooks_on(&bus, SH_HOOK_ELEMENT_HIT, on_elem_hit_amp, NULL, 0, op, false);
    sh_hooks_on(&bus, SH_HOOK_ELEMENT_BURST, on_elem_burst_count, NULL, 0, op, false);

    /* Apply 400 * 1.25 = 500 burn -> no burst yet */
    bool bursted = false;
    double bonus1 = sh_kit_deal_elem(b, op, e0, SH_ELEM_BURN, 400.0, 2.0, SH_DMG_ELEMENTAL, &bursted);
    assert(!bursted);
    assert(NEAR(bonus1, 0.0, 1e-9));
    assert(NEAR(sh_kit_elem_load(&b->units[e0]), 500.0, 1e-6));

    /* Recover 200 burn gauge -> 300 left */
    double rec = sh_kit_heal_elem(b, e0, SH_ELEM_BURN, 200.0);
    assert(NEAR(rec, 200.0, 1e-6));
    assert(NEAR(b->units[e0].elem[SH_ELEM_BURN], 300.0, 1e-6));

    /* Apply 600 * 1.25 = 750 -> reaches 1000 cap -> triggers BURN burst (7000) + 2.0x ATK (2000) bonus! */
    double hp_before = b->units[e0].hp;
    double bonus2 = sh_kit_deal_elem(b, op, e0, SH_ELEM_BURN, 600.0, 2.0, SH_DMG_ELEMENTAL, &bursted);
    assert(bursted == true);
    assert(g_elem_burst_hooks == 1);
    assert(NEAR(bonus2, 2000.0, 1e-6));
    assert(NEAR(hp_before - b->units[e0].hp, 9000.0, 1e-6)); /* 7000 burst + 2000 bonus */
    assert((sh_unit_stats_fast(b, &b->units[e0])->flags & SH_FLAG_BURST_LOCK) != 0u);

    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * Test 5: Healing (Single, In-Range, Lowest-HP & Overheal Shield)
 * ========================================================================= */

static void test_healing_range_lowest_overheal(void) {
    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(5005u, &bus, &rt);

    int32_t med = add_op(b, 5, 3, false, 1500.0, 400.0, 100.0, SH_DMG_HEAL);
    int32_t a1  = add_op(b, 5, 4, true, 2000.0, 300.0, 200.0, SH_DMG_PHYS);
    int32_t a2  = add_op(b, 5, 5, true, 2000.0, 300.0, 200.0, SH_DMG_PHYS);
    sh_battle_start(b);

    b->units[a1].hp = 1600.0; /* 80% */
    b->units[a2].hp = 600.0;  /* 30% */

    int32_t slots[4];
    int32_t cnt = 0;
    double h = sh_kit_heal_lowest(b, med, 0.0, true, 1, 500.0, false, 0.0, true, 1.0, slots, &cnt);
    assert(cnt == 1 && slots[0] == a2);
    assert(NEAR(h, 500.0, 1e-6));
    assert(NEAR(b->units[a2].hp, 1100.0, 1e-6));

    /* In-range heal with overheal converts excess into shield on a1 */
    int32_t hcnt = 0;
    sh_kit_heal_in_range(b, med, NULL, 0, 700.0, true, 10.0, true, 2, &hcnt);
    assert(hcnt == 2);
    assert(NEAR(b->units[a1].hp, 2000.0, 1e-6));
    assert(sh_unit_stats(b, &b->units[a1])->shield > 200.0);

    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * Test 6: Targeting & All Sort Modes
 * ========================================================================= */

static void test_targeting_and_all_sort_modes(void) {
    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(6006u, &bus, &rt);

    int32_t op = add_op(b, 5, 3, true, 2000.0, 500.0, 200.0, SH_DMG_PHYS);
    /* e0: (5,4) low HP, low ATK, low DEF, weight 1, normal */
    add_enemy(b, 0.0, 5, 4, 5, 12, 1000.0, 100.0, 50.0, 0.0, 0.0, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
    /* e1: (5,5) high HP, highest ATK, medium DEF, weight 4, elite */
    add_enemy(b, 0.0, 5, 5, 5, 12, 5000.0, 900.0, 300.0, 0.0, 0.0, 4.0, SH_MOTION_GROUND, SH_RANK_ELITE);
    /* e2: (5,6) nearest to goal (5,12), highest DEF, flying */
    add_enemy(b, 0.0, 5, 6, 5, 12, 3000.0, 400.0, 800.0, 0.0, 0.0, 2.0, SH_MOTION_FLY, SH_RANK_NORMAL);
    /* e3: stealthed enemy at (5,5) */
    add_enemy(b, 0.0, 5, 5, 5, 12, 2000.0, 200.0, 100.0, 0.0, 0.0, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);

    sh_battle_start(b);
    sh_battle_step(b);
    assert(b->enemy_count == 4);
    int32_t e0 = b->enemy_slots[0];
    int32_t e1 = b->enemy_slots[1];
    int32_t e2 = b->enemy_slots[2];
    int32_t e3 = b->enemy_slots[3];

    /* Stealth hides e3 from normal targeting */
    sh_kit_apply_status(b, e3, e3, SH_STATUS_STEALTH, 10.0, 0.0);

    int32_t out[8];
    int32_t n = sh_kit_enemies_in_range(b, op, NULL, 0, true, false, false, out, 8);
    assert(n == 3); /* e3 hidden by stealth */

    /* Nearest to goal -> e2 (c=6 closest to c=12) */
    sh_kit_sort_targets(b, op, out, n, SH_SORT_NEAREST_GOAL);
    assert(out[0] == e2);

    /* Highest ATK -> e1 */
    sh_kit_sort_targets(b, op, out, n, SH_SORT_HIGHEST_ATK);
    assert(out[0] == e1);

    /* Highest HP -> e1, Lowest HP -> e0 */
    sh_kit_sort_targets(b, op, out, n, SH_SORT_HIGHEST_HP);
    assert(out[0] == e1);
    sh_kit_sort_targets(b, op, out, n, SH_SORT_LOWEST_HP);
    assert(out[0] == e0);

    /* Highest weight -> e1 (mass=4) */
    sh_kit_sort_targets(b, op, out, n, SH_SORT_HIGHEST_WEIGHT);
    assert(out[0] == e1);

    /* Flying first -> e2 */
    sh_kit_sort_targets(b, op, out, n, SH_SORT_FLYING_FIRST);
    assert(out[0] == e2);

    /* Elite first -> e1 */
    sh_kit_sort_targets(b, op, out, n, SH_SORT_ELITE_FIRST);
    assert(out[0] == e1);

    /* Highest DEF -> e2, Lowest DEF -> e0 */
    sh_kit_sort_targets(b, op, out, n, SH_SORT_HIGHEST_DEF);
    assert(out[0] == e2);
    sh_kit_sort_targets(b, op, out, n, SH_SORT_LOWEST_DEF);
    assert(out[0] == e0);

    /* Nearest/Farthest src -> e0 / e2 */
    sh_kit_sort_targets(b, op, out, n, SH_SORT_NEAREST_SRC);
    assert(out[0] == e0);
    sh_kit_sort_targets(b, op, out, n, SH_SORT_FARTHEST_SRC);
    assert(out[0] == e2);

    /* Pick N targets */
    int32_t top2[2];
    int32_t p2 = sh_kit_pick_n_targets(b, op, NULL, 0, SH_SORT_HIGHEST_ATK, 2, true, false, top2);
    assert(p2 == 2 && top2[0] == e1 && top2[1] == e2);

    /* Deterministic random pick */
    int32_t rpick = sh_kit_pick_random_target(b, out, n);
    assert(rpick == e0 || rpick == e1 || rpick == e2);

    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * Test 7: Buffs, Statuses, Shields, Barriers, Arcane & Inspire
 * ========================================================================= */

static void test_buffs_statuses_shields_barriers_dodge_inspire(void) {
    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(7007u, &bus, &rt);

    int32_t op = add_op(b, 5, 3, true, 2000.0, 500.0, 200.0, SH_DMG_PHYS);
    int32_t ally = add_op(b, 5, 4, true, 2000.0, 500.0, 200.0, SH_DMG_PHYS);
    add_enemy(b, 0.0, 5, 6, 5, 12, 10000.0, 300.0, 100.0, 20.0, 0.0, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
    sh_battle_start(b);
    sh_battle_step(b);
    int32_t e0 = b->enemy_slots[0];

    /* Add / stack / remove buff */
    ShKitBuffSpec bs;
    memset(&bs, 0, sizeof(bs));
    bs.atk_pct = 0.5;
    bs.stacks = 1;
    bs.max_stacks = 3;
    bs.refresh = SH_REFRESH_STACK;
    assert(sh_kit_add_timed_buff(b, op, op, "test:stack", 5.0, &bs));
    assert(sh_kit_add_timed_buff(b, op, op, "test:stack", 5.0, &bs));
    assert(sh_kit_has_buff(b, op, "test:stack"));
    assert(sh_kit_buff_stacks(b, op, "test:stack") == 2);
    assert(NEAR(sh_unit_stats(b, &b->units[op])->atk, 1000.0, 1e-6)); /* 500 * (1 + 2*0.5) */

    /* Inspire flat compensation: op currently has +100% ATK (1000), inspire +300 -> exact 1300 */
    assert(sh_kit_inspire_stat(b, op, ally, SH_INSPIRE_ATK, 300.0, 5.0));
    assert(NEAR(sh_unit_stats(b, &b->units[op])->atk, 1300.0, 1e-6));
    /* Weaker inspire does not downgrade stronger one */
    assert(sh_kit_inspire_stat(b, op, ally, SH_INSPIRE_ATK, 100.0, 5.0));
    assert(NEAR(sh_unit_stats(b, &b->units[op])->atk, 1300.0, 1e-6));

    assert(sh_kit_remove_buff_tag(b, op, "test:stack"));
    assert(!sh_kit_has_buff(b, op, "test:stack"));

    /* Statuses: Cold + Cold -> Freeze, Levitate, Untargetable, Invulnerable, Stealth, Camo, Taunt */
    assert(sh_kit_apply_status(b, e0, op, SH_STATUS_COLD, 4.0, 0.0));
    assert((sh_unit_stats(b, &b->units[e0])->flags & SH_FLAG_COLD) != 0u);
    assert(sh_kit_apply_status(b, e0, op, SH_STATUS_COLD, 4.0, 0.0));
    assert((sh_unit_stats(b, &b->units[e0])->flags & SH_FLAG_FREEZE) != 0u);
    assert(sh_kit_has_abnormal(b, &b->units[e0]) == true);

    assert(sh_kit_apply_status(b, op, op, SH_STATUS_KIT_UNTARGETABLE, 3.0, 0.0));
    assert((sh_unit_stats(b, &b->units[op])->flags & SH_FLAG_UNTARGETABLE) != 0u);
    assert(sh_kit_apply_status(b, op, op, SH_STATUS_CAMOU, 3.0, 0.0));
    assert((sh_unit_stats(b, &b->units[op])->flags & SH_FLAG_CAMOU) != 0u);
    assert(sh_kit_apply_status(b, op, op, SH_STATUS_INVULNERABLE, 3.0, 0.0));
    assert((sh_unit_stats(b, &b->units[op])->flags & SH_FLAG_INVULNERABLE) != 0u);
    assert(sh_kit_apply_status(b, ally, ally, SH_STATUS_TAUNT, 3.0, 2.0));
    assert(NEAR(sh_unit_stats(b, &b->units[ally])->taunt, 2.0, 1e-6));

    /* Hit-count barrier blocks 2 hits completely */
    assert(sh_kit_add_barrier(b, ally, ally, "test:bar", 2, 10.0, 0));
    ShKitDmgOpts dm;
    sh_kit_dmg_opts_default(&dm, SH_DMG_TRUE, 0.0);
    dm.flat_amount = 400.0;
    assert(NEAR(sh_kit_deal_damage(b, e0, ally, &dm), 0.0, 1e-9));
    assert(NEAR(sh_kit_deal_damage(b, e0, ally, &dm), 0.0, 1e-9));
    assert(NEAR(sh_kit_deal_damage(b, e0, ally, &dm), 400.0, 1e-6));

    /* Magic Arcane strongest */
    assert(sh_kit_hold_arcane(b, ally, 0.25, 5.0, op));
    assert(NEAR(sh_unit_stats(b, &b->units[ally])->arts_dealt_mul, 1.25, 1e-6));

    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * Test 8: Auras (Range/Global/SP Strongest/Reveal) & Lingering Zones
 * ========================================================================= */

static int g_zone_pulses = 0;
static int g_zone_ends = 0;

static void test_zone_pulse(ShBattle *b, int32_t caster, double x, double y, double rad, int32_t idx, void *ctx) {
    (void)b; (void)caster; (void)x; (void)y; (void)rad; (void)idx; (void)ctx;
    g_zone_pulses++;
}

static void test_zone_end(ShBattle *b, int32_t caster, double x, double y, double rad, void *ctx) {
    (void)b; (void)caster; (void)x; (void)y; (void)rad; (void)ctx;
    g_zone_ends++;
}

static void test_auras_sp_aura_reveal_and_zones(void) {
    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(8008u, &bus, &rt);

    int32_t bard = add_op(b, 5, 3, false, 1500.0, 400.0, 100.0, SH_DMG_ARTS);
    int32_t ally = add_op(b, 5, 4, true, 2000.0, 500.0, 200.0, SH_DMG_PHYS);
    int32_t far_ally = add_op(b, 8, 10, true, 2000.0, 500.0, 200.0, SH_DMG_PHYS);
    add_enemy(b, 0.0, 5, 5, 5, 12, 10000.0, 10.0, 0.0, 0.0, 0.0, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
    sh_battle_start(b);
    sh_battle_step(b);
    int32_t e0 = b->enemy_slots[0];

    /* Range ally aura (+20% ATK) covers ally(5,4), NOT far_ally(8,10) */
    ShKitAuraCfg ac;
    memset(&ac, 0, sizeof(ac));
    ac.key = "test:rangeAura";
    ac.target_side = SH_SIDE_ALLY;
    ac.area = SH_AURA_AREA_RANGE;
    ac.include_self = false;
    ac.spec.atk_pct = 0.20;
    int32_t aidx = sh_kit_register_aura(rt, bard, &ac);
    assert(aidx >= 0);
    assert(sh_kit_has_buff(b, ally, "test:rangeAura"));
    assert(!sh_kit_has_buff(b, far_ally, "test:rangeAura"));

    /* SP auras: two sources (0.3 and 0.4) -> strongest wins (0.4) */
    sh_kit_register_sp_aura(rt, bard, 0.30, NULL, NULL);
    sh_kit_register_sp_aura(rt, far_ally, 0.40, NULL, NULL);
    assert(NEAR(sh_unit_stats(b, &b->units[ally])->sp_recovery, 1.40, 1e-6));

    /* Reveal aura reveals stealthed enemy in range */
    sh_kit_apply_status(b, e0, e0, SH_STATUS_STEALTH, 10.0, 0.0);
    sh_kit_register_reveal_aura(rt, bard, 0.2);
    assert((sh_unit_stats(b, &b->units[e0])->flags & SH_FLAG_REVEAL) != 0u);

    /* Lingering zone: 3 pulses over 1.5s at interval 0.5s, persists after caster retreat! */
    g_zone_pulses = 0;
    g_zone_ends = 0;
    ShKitZoneCfg zc;
    memset(&zc, 0, sizeof(zc));
    zc.x = 5.0; zc.y = 5.0; zc.radius = 2.0;
    zc.duration = 1.5; zc.interval = 0.5;
    zc.stop_on_caster_death = false;
    zc.on_pulse = test_zone_pulse;
    zc.on_end = test_zone_end;
    assert(sh_kit_register_zone(rt, bard, &zc) >= 0);
    assert(g_zone_pulses == 1); /* immediate pulse */

    /* Retreat bard: range aura clears immediately from ally, but lingering zone finishes! */
    assert(sh_kit_retreat_self(rt, b, bard, 1.0));
    assert(!sh_kit_has_buff(b, ally, "test:rangeAura"));

    sh_battle_advance(b, 60); /* 2.0s */
    assert(g_zone_pulses == 3);
    assert(g_zone_ends == 1);

    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * Test 9: All 7 Skill Lifecycles + Overdrive + DP Gen
 * ========================================================================= */

typedef struct SkillCounters {
    int starts;
    int ends;
    int ticks;
    int overdrives;
    int attacks;
    ShSkillEndReason last_end;
} SkillCounters;

static void sk_on_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)b; (void)u;
    ((SkillCounters *)ud)->starts++;
}

static void sk_on_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)b; (void)u;
    SkillCounters *c = (SkillCounters *)ud;
    c->ends++;
    c->last_end = reason;
}

static void sk_on_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk; (void)b; (void)u; (void)dt;
    ((SkillCounters *)ud)->ticks++;
}

static void sk_on_overdrive(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)b; (void)u;
    ((SkillCounters *)ud)->overdrives++;
}

static void sk_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)b; (void)u; (void)io_no_ammo;
    ((SkillCounters *)ud)->attacks++;
}

static void test_all_7_skill_lifecycles(void) {
    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(9009u, &bus, &rt);

    int32_t u_dur = add_op(b, 2, 2, true, 2000.0, 500.0, 200.0, SH_DMG_PHYS);
    int32_t u_amm = add_op(b, 3, 2, true, 2000.0, 500.0, 200.0, SH_DMG_PHYS);
    int32_t u_chg = add_op(b, 4, 2, true, 2000.0, 500.0, 200.0, SH_DMG_PHYS);
    int32_t u_ins = add_op(b, 5, 2, true, 2000.0, 500.0, 200.0, SH_DMG_PHYS);
    int32_t u_tog = add_op(b, 6, 2, true, 2000.0, 500.0, 200.0, SH_DMG_PHYS);
    int32_t u_pas = add_op(b, 7, 2, true, 2000.0, 500.0, 200.0, SH_DMG_PHYS);
    int32_t u_ovd = add_op(b, 8, 2, true, 2000.0, 500.0, 200.0, SH_DMG_PHYS);

    SkillCounters c_dur = {0}, c_amm = {0}, c_chg = {0}, c_ins = {0}, c_tog = {0}, c_pas = {0}, c_ovd = {0};

    ShKitBuffSpec atk_up;
    memset(&atk_up, 0, sizeof(atk_up));
    atk_up.atk_pct = 1.0;

    sh_battle_start(b);

    /* 1. Duration (sp_cost=2, init_sp=2, dur=1.0s) */
    sh_kit_setup_skill_duration(rt, u_dur, SH_TRIG_SP_FULL, SH_SP_TIME, 2.0, 2.0, 1.0,
                                &atk_up, sk_on_start, sk_on_end, sk_on_tick, &c_dur);
    /* 2. Ammo (sp_cost=2, init_sp=2, ammo=3) */
    sh_kit_setup_skill_ammo(rt, u_amm, SH_TRIG_SP_FULL, SH_SP_TIME, 2.0, 2.0, 3,
                            &atk_up, sk_on_start, sk_on_end, sk_on_attack, &c_amm);
    /* 3. Charges (sp_cost=1, init_sp=2, max_charges=2, no atk override) */
    sh_kit_setup_skill_charges(rt, u_chg, SH_TRIG_SP_FULL, SH_SP_TIME, 1.0, 2.0, 2,
                               false, sk_on_start, sk_on_end, NULL, &c_chg);
    /* 4. Instant (sp_cost=2, init_sp=2) */
    sh_kit_setup_skill_instant(rt, u_ins, SH_TRIG_SP_FULL, SH_SP_TIME, 2.0, 2.0,
                               false, sk_on_start, NULL, &c_ins);
    /* 5. Toggle (sp_cost=2, init_sp=2, drain=2.0/s) */
    sh_kit_setup_skill_toggle(rt, u_tog, SH_TRIG_SP_FULL, SH_SP_TIME, 2.0, 2.0, 2.0,
                              &atk_up, sk_on_start, sk_on_end, sk_on_tick, &c_tog);
    /* 6. Passive */
    sh_kit_setup_skill_passive(rt, u_pas, &atk_up, sk_on_start, sk_on_tick, &c_pas);
    /* 7. Overdrive (sp_cost=2, init_sp=2, dur=2.0s -> overdrive at 1.0s) */
    sh_kit_setup_skill_overdrive(rt, u_ovd, SH_TRIG_SP_FULL, SH_SP_TIME, 2.0, 2.0, 2.0,
                                 &atk_up, sk_on_start, sk_on_overdrive, sk_on_end, sk_on_tick, &c_ovd);

    /* Passive is immediately active with buff */
    assert(c_pas.starts == 1);
    assert(NEAR(sh_unit_stats(b, &b->units[u_pas])->atk, 1000.0, 1e-6));

    /* Step 1 tick: SP_FULL skills cast! */
    sh_battle_step(b);
    assert(c_dur.starts == 1 && sh_kit_skill_active(rt, u_dur));
    assert(NEAR(sh_unit_stats(b, &b->units[u_dur])->atk, 1000.0, 1e-6));
    assert(c_amm.starts == 1 && sh_kit_skill_active(rt, u_amm));
    assert(c_chg.starts == 1);
    assert(c_ins.starts == 1);
    assert(c_tog.starts == 1 && sh_kit_skill_active(rt, u_tog));
    assert(c_ovd.starts == 1 && sh_kit_skill_active(rt, u_ovd) && !sh_kit_skill_overdrive(rt, u_ovd));

    /* Grant SP during active duration skill is blocked normally, allowed with IGNORE_LOCK */
    assert(NEAR(sh_kit_grant_sp(rt, u_dur, 5.0, SH_SP_REASON_GRANT), 0.0, 1e-9));
    assert(sh_kit_grant_sp(rt, u_dur, 1.0, SH_SP_REASON_IGNORE_LOCK) > 0.0);

    /* Consume 3 ammo -> ammo skill ends with SH_SK_END_AMMO */
    assert(sh_kit_consume_ammo(rt, u_amm));
    assert(sh_kit_consume_ammo(rt, u_amm));
    assert(sh_kit_skill_active(rt, u_amm));
    assert(sh_kit_consume_ammo(rt, u_amm));
    assert(!sh_kit_skill_active(rt, u_amm));
    assert(c_amm.ends == 1 && c_amm.last_end == SH_SK_END_AMMO);

    /* Advance 35 ticks (~1.16s): duration ends, toggle drains out, overdrive triggers! */
    sh_battle_advance(b, 35);
    assert(c_dur.ends >= 1 && c_dur.last_end == SH_SK_END_DURATION);
    assert(c_tog.ends >= 1 && c_tog.last_end == SH_SK_END_TOGGLE_OFF);
    assert(c_ovd.overdrives == 1);
    assert(sh_kit_skill_overdrive(rt, u_ovd) == true);
    assert((sh_kit_state(rt, u_ovd)->flags & SH_KIT_ST_FLAG_OVERDRIVE) != 0u);
    assert(c_pas.ticks >= 35);
    assert(c_chg.starts >= 2);

    /* Force end overdrive skill early */
    assert(sh_kit_force_end_skill(rt, u_ovd, SH_SK_END_MANUAL));
    assert(!sh_kit_skill_active(rt, u_ovd));
    assert((sh_kit_state(rt, u_ovd)->flags & SH_KIT_ST_FLAG_OVERDRIVE) == 0u);

    /* Gradual DP generation */
    double dp0 = b->players[0].dp;
    sh_kit_begin_dp_gen(rt, u_dur, 0.5, 4, 2.0);
    sh_kit_tick_dp_gen(rt, b, u_dur, 1.1); /* 2 packets = +4 DP */
    assert(NEAR(b->players[0].dp, dp0 + 4.0, 1e-6));
    sh_kit_end_dp_gen(rt, b, u_dur, SH_SK_END_DURATION); /* remaining 2 packets = +4 DP */
    assert(NEAR(b->players[0].dp, dp0 + 8.0, 1e-6));

    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * Test 10: Tokens, Mines, Drones, Summoner Deck & Self Retreat
 * ========================================================================= */

static void test_tokens_mines_drones_retreat_and_deck(void) {
    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(1010u, &bus, &rt);

    int32_t owner = add_op(b, 5, 3, false, 1500.0, 600.0, 100.0, SH_DMG_PHYS);
    int32_t tank  = add_op(b, 5, 4, true, 3000.0, 400.0, 300.0, SH_DMG_PHYS);
    /* Enemy walking straight onto mine at (5,6) */
    add_enemy(b, 0.0, 5, 7, 5, 4, 5000.0, 100.0, 0.0, 0.0, 1.5, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
    sh_battle_start(b);

    /* Free tile around owner */
    int32_t fr = -1, fc = -1;
    assert(sh_kit_free_tile_around(b, &b->units[owner], false, true, &fr, &fc));

    /* Spawn mine at (5,6) with 2.0x ATK, stun 1.5s, fragile 0.25 */
    int32_t mine = sh_kit_spawn_mine(rt, owner, 5, 6, 2.0, SH_DMG_PHYS, 1.25,
                                     SH_STATUS_STUN, 1.5, 0.25, 3.0);
    assert(mine >= 0);

    /* Spawn heal drone at (4,4) */
    b->units[tank].hp = 2000.0;
    int32_t drone = sh_kit_spawn_drone(rt, owner, 4, 4, true, 5.0, 250.0, 1.5, 0.5);
    assert(drone >= 0);
    assert(sh_kit_count_tokens(rt, owner, SH_TOK_NONE) == 2);

    /* Step battle ~2.0s: enemy hits mine (takes 1200 dmg + stunned), drone heals tank */
    sh_battle_advance(b, 60);
    assert(b->units[tank].hp > 2400.0);
    assert(b->units[b->enemy_slots[0]].hp <= 3800.0 + 1e-6);

    /* Summoner deck init / gain / recall */
    int32_t dk = sh_kit_summon_deck_init(rt, owner, "token_10015_dusk_drgn", 2, 1, 5, 3);
    assert(dk >= 0);
    assert(sh_kit_summon_deck_gain(rt, dk, 2) == 4);
    int32_t tok = sh_kit_spawn_token(rt, owner, "token_10015_dusk_drgn", 6, 4, SH_DIR_RIGHT, NULL);
    assert(tok >= 0);
    assert(sh_kit_summon_deck_recall(rt, dk, tok));
    assert(rt->decks[dk].held == 5);

    /* Self retreat with instant redeploy (0.0 multiplier) cleans up non-persistent tokens */
    int32_t t2 = sh_kit_spawn_token(rt, owner, "token_10015_dusk_drgn", 6, 5, SH_DIR_RIGHT, NULL);
    assert(t2 >= 0);
    assert(sh_kit_retreat_self(rt, b, owner, 0.0));
    assert(!b->units[owner].alive);
    assert(NEAR(b->units[owner].respawn_at, b->time, 1e-9));
    assert(sh_kit_count_tokens(rt, owner, SH_TOK_NONE) == 0);

    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * Test 11: Displacement (Push/Pull), Fear & Attract Movement
 * ========================================================================= */

static void test_displacement_fear_and_attract(void) {
    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(1111u, &bus, &rt);

    int32_t op = add_op(b, 5, 4, true, 2000.0, 500.0, 200.0, SH_DMG_PHYS);
    add_enemy(b, 0.0, 5, 6, 5, 12, 10000.0, 50.0, 0.0, 0.0, 1.0, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
    add_enemy(b, 0.0, 5, 8, 5, 12, 10000.0, 50.0, 0.0, 0.0, 1.0, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
    sh_battle_start(b);
    sh_battle_step(b);
    int32_t e0 = b->enemy_slots[0];
    int32_t e1 = b->enemy_slots[1];

    /* Push e0 away from (4,5) -> x increases */
    double x0 = b->units[e0].x;
    double moved_push = sh_kit_push_from(b, op, e0, 4.0, 5.0, 3, true, false);
    assert(moved_push > 0.5);
    assert(b->units[e0].x > x0 + 0.5);

    /* Pull e0 back toward op */
    double x_after_push = b->units[e0].x;
    double moved_pull = sh_kit_pull_toward(b, op, e0, 3, 0.0);
    assert(moved_pull > 0.5);
    assert(b->units[e0].x < x_after_push - 0.5);

    /* Fear moves e0 away from op; Attract moves e1 toward (5, 2) */
    assert(sh_kit_apply_fear(rt, b, op, e0, 2.0, false));
    assert((sh_unit_stats(b, &b->units[e0])->flags & SH_FLAG_FEAR) != 0u);
    assert(sh_kit_apply_attract(rt, b, op, e1, 5, 2, 2.0));
    assert((sh_unit_stats(b, &b->units[e1])->flags & SH_FLAG_ATTRACT) != 0u);

    double e1_x_before = b->units[e1].x;
    sh_battle_advance(b, 30); /* 1.0s */
    assert(b->units[e1].x < e1_x_before - 0.1); /* attracted left toward c=2 */

    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * Test 12: Trait Modifiers (traitMods.js Parser + Full Trait Modifier Catalog)
 * ========================================================================= */

static void test_trait_mods_and_aspd_parser(void) {
    /* Part A: traitMods.js exact parser rules */
    ShBlackboard tb, mb;
    sh_bb_init(&tb);
    sh_bb_init(&mb);
    sh_bb_set(&tb, "attack_speed", 12.0);

    ShTraitAspdRule rule;
    /* REA-Y crowdInRange with inline markup */
    assert(sh_trait_parse_aspd_rule(
        "攻击范围内存在2名及以上敌人时<@ba.vup>攻击速度+12</>", &tb, NULL, &rule));
    assert(rule.reason == SH_TRAIT_REASON_OK);
    assert(rule.cond == SH_TRAIT_COND_CROWD_IN_RANGE);
    assert(rule.min_count == 2);
    assert(NEAR(rule.value, 12.0, 1e-9));

    /* Mode-specific ISW rejected */
    assert(!sh_trait_parse_aspd_rule(
        "在集成战略中攻击速度+50", &tb, NULL, &rule));
    assert(rule.reason == SH_TRAIT_REASON_MODE_SPECIFIC);

    /* Kit-owned AFT-X rejected */
    assert(!sh_trait_parse_aspd_rule(
        "未阻挡敌人时攻击速度+8", &tb, NULL, &rule));
    assert(rule.reason == SH_TRAIT_REASON_KIT_OWNED);

    /* Part B: Live ShBattle trait modifiers */
    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(1212u, &bus, &rt);

    int32_t op = add_op(b, 5, 3, true, 2000.0, 500.0, 200.0, SH_DMG_PHYS);
    int32_t ally = add_op(b, 5, 2, true, 2000.0, 400.0, 200.0, SH_DMG_PHYS);
    add_enemy(b, 0.0, 5, 5, 5, 12, 10000.0, 50.0, 100.0, 0.0, 0.0, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
    add_enemy(b, 0.0, 5, 6, 5, 12, 10000.0, 50.0, 100.0, 0.0, 0.0, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
    sh_battle_start(b);
    sh_battle_step(b);
    int32_t e0 = b->enemy_slots[0];
    int32_t e1 = b->enemy_slots[1];

    /* Install REA-Y crowd ASPD (+12 when >= 2 enemies in range) */
    assert(sh_trait_parse_aspd_rule("攻击范围内存在2名及以上敌人时攻击速度+12", &tb, NULL, &rule));
    assert(sh_trait_install_aspd_rule(rt, op, &rule) >= 0);
    assert(NEAR(sh_unit_stats(b, &b->units[op])->aspd, 112.0, 1e-6));

    /* Install Lord Arts Rider (+20% ATK arts on hit, recursion-safe!) */
    assert(sh_kit_install_lord_arts_addition(rt, op, 0.20));

    /* Install Multi-Shot (+1 extra hit at 0.5x ATK) & DP-on-Kill (+3 DP) & Heal-on-Hit (self 50) */
    ShTraitModSpec ms = { .kind = SH_TRAIT_MOD_MULTI_SHOT, .count = 1, .value = 0.5 };
    assert(sh_kit_install_trait_mod(rt, op, &ms) >= 0);
    ShTraitModSpec dk = { .kind = SH_TRAIT_MOD_DP_ON_KILL, .value = 3.0 };
    assert(sh_kit_install_trait_mod(rt, op, &dk) >= 0);
    ShTraitModSpec hh = { .kind = SH_TRAIT_MOD_HEAL_ON_HIT, .tertiary = 50.0, .flag_a = true };
    assert(sh_kit_install_trait_mod(rt, op, &hh) >= 0);
    ShTraitModSpec lhu = { .kind = SH_TRAIT_MOD_LOW_HP_HEAL_UP, .value = 1.5, .secondary = 0.5, .flag_a = true };
    assert(sh_kit_install_trait_mod(rt, op, &lhu) >= 0);

    /* Deal 1 hit from op to e0:
     * - Main hit: 500 - 100 DEF = 400
     * - Lord arts rider: 500 * 0.20 = 100 (no recursion!)
     * - Multi-shot extra hit: 500 * 0.5 - 100 DEF = 150
     * - Heal-on-hit: op recovers 50 HP */
    b->units[op].hp = 1500.0;
    double e0_hp0 = b->units[e0].hp;
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 1.0);
    sh_kit_deal_damage(b, op, e0, &o);
    assert(NEAR(e0_hp0 - b->units[e0].hp, 650.0, 1e-6));
    assert(NEAR(b->units[op].hp, 1550.0, 1e-6));

    /* Low-HP heal bonus: ally at 40% HP gets 1.5x heal (200 -> 300) */
    b->units[ally].hp = 800.0;
    double healed = sh_kit_heal(b, op, ally, 200.0, false, 0.0, false);
    assert(NEAR(healed, 300.0, 1e-6));

    /* Kill e1 -> DP increases by +3.0, and crowd ASPD drops off (only 1 enemy left!) */
    double dp_before = b->players[0].dp;
    sh_kit_dmg_opts_default(&o, SH_DMG_TRUE, 0.0);
    o.flat_amount = 20000.0;
    sh_kit_deal_damage(b, op, e1, &o);
    assert(!b->units[e1].alive);
    assert(NEAR(b->players[0].dp, dp_before + 3.0, 1e-6));

    sh_battle_step(b);
    assert(NEAR(sh_unit_stats(b, &b->units[op])->aspd, 100.0, 1e-6));

    /* Range expand trait mod */
    int32_t keys_before = b->ally_ranges[b->units[op].ally_idx].range_key_count;
    ShTraitModSpec re = { .kind = SH_TRAIT_MOD_RANGE_EXPAND, .count = 2 };
    assert(sh_kit_install_trait_mod(rt, op, &re) >= 0);
    assert(b->ally_ranges[b->units[op].ally_idx].range_key_count > keys_before);

    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * Test 13: Extensible Registry (Custom Kit + Automatic Generic Fallback)
 * ========================================================================= */

static int g_custom_kit_attached = 0;

static void sample_custom_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)ud;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (st) st->i[0]++;
    double scale = sh_kit_bb(u, "atk_scale", 2.0);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, scale);
    o.is_skill = true;
    sh_kit_deal_in_range(b, u->slot, NULL, 0, &o, true, false, 0, NULL);
}

static bool sample_custom_kit(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    g_custom_kit_attached++;
    double atk_pct = sh_kit_bb(u, "atk", 0.5);
    ShKitBuffSpec bs;
    memset(&bs, 0, sizeof(bs));
    bs.atk_pct = atk_pct;
    sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
                                5.0, 5.0, 4.0, &bs, sample_custom_s3_start, NULL, NULL, NULL);
    return true;
}

static void test_extensible_registry_custom_and_generic_fallback(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);

    ShOpKitEntry entries[2] = {
        { .char_id = "char_9999_demo", .chess_id = "chess_char_6_88_a", .tier = 6,
          .fn = sample_custom_kit, .default_skill_id = "skchr_demo_3" },
        { .char_id = "char_9998_other", .chess_id = "chess_char_5_77", .tier = 5,
          .fn = sample_custom_kit, .default_skill_id = "skchr_other_2" }
    };
    assert(sh_opkit_register_batch(&reg, entries, 2) == 2);
    assert(sh_opkit_count(&reg) == 2);

    /* Lookup by char_id, normalized chess_id (_b matches _a), and mismatch guard */
    assert(sh_opkit_find(&reg, "char_9999_demo", NULL) != NULL);
    assert(sh_opkit_find(&reg, NULL, "chess_char_6_88_b") != NULL);
    assert(sh_opkit_find(&reg, "char_different", "chess_char_6_88_a") == NULL); /* cross-version guard */

    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(1313u, &bus, NULL);
    rt = sh_kit_runtime_create();
    assert(sh_kit_runtime_install(rt, b, &bus, &reg));

    int32_t u_custom = add_op(b, 5, 3, false, 1500.0, 500.0, 100.0, SH_DMG_ARTS);
    int32_t u_generic = add_op(b, 6, 3, true, 2000.0, 400.0, 200.0, SH_DMG_PHYS);
    add_enemy(b, 0.0, 5, 5, 5, 12, 10000.0, 50.0, 0.0, 0.0, 0.0, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
    sh_battle_start(b);

    ShBlackboard sbb, tal;
    sh_bb_init(&sbb);
    sh_bb_set(&sbb, "atk", 0.8);
    sh_bb_set(&sbb, "atk_scale", 2.5);
    sh_bb_set(&sbb, "sp_cost", 10.0);
    sh_bb_set(&sbb, "duration", 8.0);
    sh_bb_init(&tal);
    sh_bb_set(&tal, "def", 0.25);

    g_custom_kit_attached = 0;
    assert(sh_opkit_attach_unit(rt, u_custom, "char_9999_demo", "chess_char_6_88_a",
                                SH_SUBPROF_NONE, &sbb, NULL, NULL, &tal, 1, NULL));
    assert(g_custom_kit_attached == 1);
    assert(sh_kit_state(rt, u_custom)->using_generic == false);

    /* Unregistered ID falls back cleanly to genericKit + genericTalents */
    assert(sh_opkit_attach_unit(rt, u_generic, "char_0000_unknown", "chess_char_1_99_a",
                                SH_SUBPROF_NONE, &sbb, NULL, NULL, &tal, 1, NULL));
    assert(sh_kit_state(rt, u_generic)->using_generic == true);
    /* Generic talent (+25% DEF) applied immediately: 200 * 1.25 = 250 */
    assert(NEAR(sh_unit_stats(b, &b->units[u_generic])->def, 250.0, 1e-6));

    /* Advance 2 ticks: custom kit casts skill and deals 2.5x ATK (with +80% ATK buff -> 900*2.5=2250) */
    sh_battle_advance(b, 2);
    assert(sh_kit_state(rt, u_custom)->i[0] == 1);
    assert(b->units[b->enemy_slots[0]].hp < 8000.0);

    sh_opkit_detach_unit(rt, u_custom);
    sh_opkit_detach_unit(rt, u_generic);
    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * Test 14: Bit-Exact Determinism Verification
 * ========================================================================= */

static uint32_t run_determinism_scenario(uint32_t seed, double *out_enemy_hp, double *out_dmg) {
    ShHookBus bus;
    ShKitRuntime *rt = NULL;
    ShBattle *b = make_battle(seed, &bus, &rt);

    int32_t op = add_op(b, 5, 3, false, 1500.0, 600.0, 120.0, SH_DMG_ARTS);
    add_enemy(b, 0.0, 5, 7, 5, 12, 20000.0, 50.0, 100.0, 10.0, 0.8, 1.0, SH_MOTION_GROUND, SH_RANK_ELITE);
    sh_battle_start(b);

    ShKitBuffSpec bs;
    memset(&bs, 0, sizeof(bs));
    bs.atk_pct = 0.6;
    sh_kit_setup_skill_overdrive(rt, op, SH_TRIG_SP_FULL, SH_SP_TIME, 2.0, 2.0, 2.0,
                                 &bs, NULL, NULL, NULL, NULL, NULL);
    sh_kit_install_lord_arts_addition(rt, op, 0.25);
    sh_kit_spawn_mine(rt, op, 5, 6, 1.8, SH_DMG_PHYS, 1.5, SH_STATUS_STUN, 1.0, 0.2, 3.0);

    sh_battle_step(b);
    int32_t e0 = b->enemy_slots[0];

    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 1.2);
    o.crit_chance = 0.5;
    o.crit_mul = 1.8;
    o.elem_id = SH_ELEM_BURN;
    o.elem_amount = 350.0;
    for (int i = 0; i < 4; i++) {
        sh_kit_deal_damage(b, op, e0, &o);
        sh_battle_advance(b, 15);
    }

    uint32_t h = sh_state_hash(b);
    *out_enemy_hp = b->units[e0].hp;
    *out_dmg = b->units[op].stat_dmg;

    sh_kit_runtime_destroy(rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
    return h;
}

static void test_determinism_bit_exact(void) {
    double hp1 = 0.0, dmg1 = 0.0;
    double hp2 = 0.0, dmg2 = 0.0;
    uint32_t h1 = run_determinism_scenario(0xC0FFEE42u, &hp1, &dmg1);
    uint32_t h2 = run_determinism_scenario(0xC0FFEE42u, &hp2, &dmg2);
    assert(h1 == h2);
    assert(hp1 == hp2);
    assert(dmg1 == dmg2);
}

int main(void) {
    printf("Running Shared Operator Kit Runtime C23 test suite...\n");
    RUN_TEST(test_runtime_state_and_blackboard);
    RUN_TEST(test_damage_phys_arts_true_crit_ignore_dodge);
    RUN_TEST(test_splash_in_range_and_chain);
    RUN_TEST(test_elemental_injury_and_burst_bonus);
    RUN_TEST(test_healing_range_lowest_overheal);
    RUN_TEST(test_targeting_and_all_sort_modes);
    RUN_TEST(test_buffs_statuses_shields_barriers_dodge_inspire);
    RUN_TEST(test_auras_sp_aura_reveal_and_zones);
    RUN_TEST(test_all_7_skill_lifecycles);
    RUN_TEST(test_tokens_mines_drones_retreat_and_deck);
    RUN_TEST(test_displacement_fear_and_attract);
    RUN_TEST(test_trait_mods_and_aspd_parser);
    RUN_TEST(test_extensible_registry_custom_and_generic_fallback);
    RUN_TEST(test_determinism_bit_exact);
    printf("All %d Shared Operator Kit Runtime tests PASSED!\n", g_tests_passed);
    return 0;
}
