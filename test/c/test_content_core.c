/* test/c/test_content_core.c — Pure C23 unit & integration tests for
 * Stage Devices, Blackboard Generic Kit/Talents & Zero-JS Plugin DSL Sandbox VM */

#include "stronghold/sh_content.h"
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

static ShBattle *make_open_battle(uint32_t seed, ShRect rect, ShHookBus *bus) {
    ShBattleConfig cfg;
    sh_battle_config_default(&cfg);
    cfg.seed = seed;
    cfg.rect = rect;
    cfg.time_limit = 120.0;
    cfg.auto_finish = false;
    cfg.dp_init = 20.0;
    cfg.dp_per_sec = 0.0;

    ShBattle *b = sh_battle_create(&cfg);
    assert(b != NULL);
    assert(sh_battle_reserve(b, 64, 16, 32, 32));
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
    if (bus) {
        sh_hooks_init(bus);
        sh_battle_attach_hooks(b, bus);
    }
    return b;
}

static int32_t add_ally_unit(ShBattle *b, int32_t r, int32_t c, ShDir dir,
                             double max_hp, double atk, double def, int32_t block_cnt,
                             const int32_t *range_rc, int32_t range_cnt) {
    ShUnitBase base;
    memset(&base, 0, sizeof(base));
    base.max_hp = max_hp;
    base.atk = atk;
    base.def = def;
    base.res = 10.0;
    base.aspd = 100.0;
    base.bat = 1.0;
    base.block_cnt = (double)block_cnt;
    base.sp_recovery = 1.0;
    base.cost = 10.0;
    base.respawn_time = 15.0;

    ShAttackProfile prof;
    memset(&prof, 0, sizeof(prof));
    prof.dmg_type = SH_DMG_PHYS;
    prof.max_targets = 1;
    prof.multi_hit = 1;
    prof.dmg_mul = 1.0;
    prof.splash_mul = 1.0;
    prof.elem_id = -1;

    ShSkill sk;
    memset(&sk, 0, sizeof(sk));
    sk.dmg_type_override = -1;

    static const int32_t def_range[] = { 0, 0, 0, 1, 0, 2 };
    int32_t slot = sh_battle_add_ally(
        b, 0, SH_KIND_OP, r, c, dir, true,
        &base, &prof, &sk,
        range_rc ? range_rc : def_range,
        range_rc ? range_cnt : 3);
    assert(slot >= 0);
    return slot;
}

static int32_t add_enemy_spawn(ShBattle *b, double x, double y, double speed, double hp,
                               double atk, double mass, int32_t goal_r, int32_t goal_c) {
    ShSpawnEntry sp;
    memset(&sp, 0, sizeof(sp));
    sp.time = 0.0;
    sp.player_idx = 0;
    sp.x = x;
    sp.y = y;
    sp.motion = SH_MOTION_GROUND;
    sp.precounted = true;
    sp.block_weight = 1;
    sp.lpr = 1;
    sp.base.max_hp = hp;
    sp.base.atk = atk;
    sp.base.def = 50.0;
    sp.base.res = 10.0;
    sp.base.aspd = 100.0;
    sp.base.bat = 1.0;
    sp.base.move_speed = speed;
    sp.base.mass_level = mass;
    sp.base.melee_apply = true;
    sp.profile.dmg_type = SH_DMG_PHYS;
    sp.profile.max_targets = 1;
    sp.profile.multi_hit = 1;
    sp.profile.dmg_mul = 1.0;
    sp.profile.splash_mul = 1.0;
    sp.profile.elem_id = -1;
    sp.route.allow_diagonal = false;
    sp.route.leg_count = 1;
    sp.route.legs[0] = (ShRouteLeg){ .type = SH_LEG_MOVE, .r = (int16_t)goal_r, .c = (int16_t)goal_c };
    return sh_battle_add_spawn(b, &sp);
}

/* =========================================================================
 * 1. Stage Devices Tests (all 5 types inside live ShBattle ticks)
 * ========================================================================= */

static void test_device_airflow_buff_and_push(void) {
    ShHookBus bus;
    ShRect rect = { 0, 8, 0, 10 };
    ShBattle *b = make_open_battle(101u, rect, &bus);

    /* Three allies on wind lane blowing RIGHT along row 4, cols 2..7 */
    int32_t a_eq = add_ally_unit(b, 4, 2, SH_DIR_RIGHT, 2000.0, 500.0, 100.0, 0, NULL, 0);
    int32_t a_op = add_ally_unit(b, 4, 3, SH_DIR_LEFT,  2000.0, 500.0, 100.0, 0, NULL, 0);
    int32_t a_vt = add_ally_unit(b, 4, 4, SH_DIR_UP,    2000.0, 500.0, 100.0, 0, NULL, 0);
    /* Prevent allies from attacking the enemy */
    b->ally_ranges[b->units[a_eq].ally_idx].profile.no_attack = true;
    b->ally_ranges[b->units[a_op].ally_idx].profile.no_attack = true;
    b->ally_ranges[b->units[a_vt].ally_idx].profile.no_attack = true;

    /* Enemy walking LEFT (against wind) from col 6 toward col 0 along row 4 */
    add_enemy_spawn(b, 6.0, 4.0, 1.0, 5000.0, 0.0, 0.0, 4, 0);

    ShDeviceManager mgr;
    sh_devices_init(&mgr);

    ShStageDeviceSpec air;
    sh_device_spec_init(&air, SH_DEV_AIRFLOW, 4, 2, SH_DIR_RIGHT);
    air.lane_length = 6; /* cols 2..7 */
    air.char_equal_atk = 0.25;
    air.char_opp_atk = -0.15;
    air.char_vert_atk = 0.05;
    air.enemy_equal_move = 1.5;
    air.enemy_opp_move = 0.5;
    air.push_interval = 1.0;
    air.push_force = 2; /* strong push RIGHT */
    int32_t didx = sh_devices_add(&mgr, &air);
    assert(didx == 0);
    assert(sh_devices_install(&mgr, b, &bus));

    sh_battle_start(b);
    /* Advance 1.2s (36 ticks): terrains auto-enabled, wind buffs applied, 1 gust fires */
    sh_battle_advance(b, 36);

    assert(b->terrains_enabled == true);
    assert(sh_airflow_relation(SH_DIR_RIGHT, SH_DIR_RIGHT) == SH_AIRFLOW_EQUAL);
    assert(sh_airflow_relation(SH_DIR_LEFT, SH_DIR_RIGHT) == SH_AIRFLOW_OPPOSITE);
    assert(sh_airflow_relation(SH_DIR_UP, SH_DIR_RIGHT) == SH_AIRFLOW_VERTICAL);

    assert(NEAR(sh_unit_stats_fast(b, &b->units[a_eq])->atk, 625.0, 1e-6));
    assert(NEAR(sh_unit_stats_fast(b, &b->units[a_op])->atk, 425.0, 1e-6));
    assert(NEAR(sh_unit_stats_fast(b, &b->units[a_vt])->atk, 525.0, 1e-6));

    assert(mgr.devices[didx].gusts_fired >= 1u);
    assert(mgr.devices[didx].total_pushed >= 1u);
    assert(b->enemy_count == 1);
    ShUnit *e = &b->units[b->enemy_slots[0]];
    /* Enemy started at x=6 walking left, was pushed right by strong wind gust */
    assert(e->x > 6.5);

    sh_devices_uninstall(&mgr);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

static void test_device_crate_spawn_and_destruction(void) {
    ShHookBus bus;
    ShRect rect = { 0, 6, 0, 10 };
    ShBattle *b = make_open_battle(102u, rect, &bus);

    /* Restrict passable road to a 1-tile corridor along row 3 so enemy must break the crate */
    ShGrid *g = sh_battle_grid_mut(b);
    ShTile wall = { SH_HEIGHT_HIGH, SH_BUILD_NONE, SH_PASS_NONE, SH_TERRAIN_NONE, SH_SPECIAL_NONE, 'X' };
    for (int32_t r = rect.r0; r <= rect.r1; r++) {
        if (r == 3) continue;
        for (int32_t c = rect.c0; c <= rect.c1; c++) {
            sh_grid_set_tile(g, r, c, wall);
        }
    }
    sh_grid_finalize_tiles(g);

    /* Enemy walking RIGHT along row 3 from col 1 to col 9 */
    add_enemy_spawn(b, 1.0, 3.0, 2.0, 1000.0, 10.0, 0.0, 3, 9);

    ShDeviceManager mgr;
    sh_devices_init(&mgr);

    ShStageDeviceSpec crate;
    sh_device_spec_init(&crate, SH_DEV_CRATE, 3, 4, SH_DIR_RIGHT);
    crate.crate_hp = 100.0;
    int32_t didx = sh_devices_add(&mgr, &crate);
    assert(didx == 0);
    assert(sh_devices_install(&mgr, b, &bus));

    sh_battle_start(b);
    /* Step 1 tick so crate spawns on battleStart/first tick */
    sh_battle_step(b);
    assert(mgr.devices[didx].spawned);
    assert(mgr.devices[didx].unit_slot >= 0);
    assert((sh_battle_grid_ro(b)->obstacle[3 * SH_COLS + 4] & SH_OB_CRATE) != 0u);

    /* Advance 8 seconds (240 ticks): enemy reaches crate, gets blocked, destroys crate */
    sh_battle_advance(b, 240);
    assert(mgr.devices[didx].destroyed);
    assert(!b->units[mgr.devices[didx].unit_slot].alive);
    assert((sh_battle_grid_ro(b)->obstacle[3 * SH_COLS + 4] & SH_OB_CRATE) == 0u);

    sh_devices_uninstall(&mgr);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

static void test_device_turret_periodic_fire_and_fragile(void) {
    ShHookBus bus;
    ShRect rect = { 0, 8, 0, 10 };
    ShBattle *b = make_open_battle(103u, rect, &bus);

    /* Stationary-slow high-HP enemy in turret lane at (4, 5) */
    add_enemy_spawn(b, 5.0, 4.0, 0.05, 5000.0, 0.0, 1.0, 4, 8);

    ShDeviceManager mgr;
    sh_devices_init(&mgr);

    ShStageDeviceSpec tur;
    sh_device_spec_init(&tur, SH_DEV_TURRET, 4, 2, SH_DIR_RIGHT);
    tur.lane_length = 6; /* cols 2..7 */
    tur.turret_atk = 300.0;
    tur.turret_bat = 1.0;
    tur.turret_aspd = 100.0;
    tur.turret_dmg_type = SH_DMG_ARTS;
    tur.turret_fragile_dur = 5.0;
    tur.turret_fragile_val = 0.25;
    tur.turret_aspd_per_layer = 20.0;
    tur.turret_aspd_max = 100.0;
    tur.turret_bond_layers = 5; /* +100 ASPD => total 200 ASPD => 0.5s interval */
    int32_t didx = sh_devices_add(&mgr, &tur);
    assert(didx == 0);
    assert(sh_devices_install(&mgr, b, &bus));

    sh_battle_start(b);
    /* Advance 2.2 seconds (66 ticks): at 0.5s interval, turret should fire >= 4 shots */
    sh_battle_advance(b, 66);

    assert(mgr.devices[didx].shots_fired >= 4u);
    assert(mgr.devices[didx].total_damage > 1000.0);
    ShUnit *e = &b->units[b->enemy_slots[0]];
    assert(e->hp < 4000.0);
    /* Fragile debuff raises dmg_taken_mul above 1.0 */
    assert(sh_unit_stats_fast(b, e)->dmg_taken_mul > 1.2);

    sh_devices_uninstall(&mgr);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

static void test_device_salt_cannon_charged_blast(void) {
    ShHookBus bus;
    ShRect rect = { 0, 8, 0, 10 };
    ShBattle *b = make_open_battle(104u, rect, &bus);

    /* Ally standing at blast target (5, 5) */
    int32_t ally = add_ally_unit(b, 5, 5, SH_DIR_RIGHT, 2000.0, 100.0, 0.0, 1, NULL, 0);
    b->ally_ranges[b->units[ally].ally_idx].profile.no_attack = true;
    /* Light enemy near cannon at (8, 5) to test boarding & landing */
    add_enemy_spawn(b, 5.0, 8.0, 0.01, 2000.0, 0.0, 1.0, 8, 9);

    ShDeviceManager mgr;
    sh_devices_init(&mgr);

    ShStageDeviceSpec cannon;
    sh_device_spec_init(&cannon, SH_DEV_SALT_CANNON, 8, 5, SH_DIR_DOWN);
    cannon.cannon_atk = 400.0;
    cannon.cannon_dmg_type = SH_DMG_PHYS;
    cannon.cannon_sp_cost = 2.0;
    cannon.cannon_init_sp = 0.0;
    cannon.cannon_sp_recovery = 1.0;
    cannon.cannon_distance = 3.0; /* SH_DIR_DOWN has dr=-1 -> impact at row=8-3=5, col=5 */
    cannon.cannon_shot_speed = 5.0; /* flight time = 3/5 = 0.6s */
    cannon.cannon_hit_allies = true;
    cannon.cannon_enable_boarding = true;
    int32_t didx = sh_devices_add(&mgr, &cannon);
    assert(didx == 0);
    assert(sh_devices_install(&mgr, b, &bus));

    sh_battle_start(b);
    /* Advance 3.0 seconds (90 ticks): cannon charges at t=2.0s, impacts at t=2.6s */
    sh_battle_advance(b, 90);

    assert(mgr.devices[didx].shots_fired >= 1u);
    assert(mgr.devices[didx].impacts >= 1u);
    assert(mgr.devices[didx].total_damage >= 399.0);
    assert(b->units[ally].hp <= 1601.0);
    /* Boarded enemy was launched to around (5, 5) and unhidden */
    ShUnit *e = &b->units[b->enemy_slots[0]];
    assert(!e->hidden);
    assert(NEAR(e->y, 5.0, 0.5));

    sh_devices_uninstall(&mgr);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

static void test_device_mound_elevation(void) {
    ShHookBus bus;
    ShRect rect = { 0, 8, 0, 10 };
    ShBattle *b = make_open_battle(105u, rect, &bus);

    assert(sh_battle_grid_ro(b)->tiles[4 * SH_COLS + 4].height == SH_HEIGHT_LOW);
    int32_t ally = add_ally_unit(b, 4, 4, SH_DIR_RIGHT, 1500.0, 300.0, 100.0, 1, NULL, 0);
    assert(b->units[ally].ground == true);

    ShDeviceManager mgr;
    sh_devices_init(&mgr);

    ShStageDeviceSpec mound;
    sh_device_spec_init(&mound, SH_DEV_MOUND, 4, 4, SH_DIR_UP);
    mound.mound_blocks_ground = true;
    sh_devices_add(&mgr, &mound);
    assert(sh_devices_install(&mgr, b, &bus));

    sh_battle_start(b);
    sh_battle_step(b);

    const ShGrid *g = sh_battle_grid_ro(b);
    assert(g->tiles[4 * SH_COLS + 4].height == SH_HEIGHT_HIGH);
    assert((g->obstacle[4 * SH_COLS + 4] & SH_OB_BLOCK) != 0u);
    assert(b->units[ally].ground == false);

    sh_devices_uninstall(&mgr);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * 2. genericKit & genericTalents Tests
 * ========================================================================= */

static void test_generic_kit_duration_and_buffs(void) {
    ShHookBus bus;
    ShRect rect = { 0, 8, 0, 10 };
    ShBattle *b = make_open_battle(201u, rect, &bus);

    int32_t range[] = { 0, 0, 0, 1, 0, 2 };
    int32_t ally = add_ally_unit(b, 4, 2, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 2, range, 3);
    add_enemy_spawn(b, 3.0, 4.0, 0.01, 20000.0, 0.0, 1.0, 4, 8);

    ShBlackboard bb;
    sh_bb_init(&bb);
    sh_bb_set(&bb, "sp_cost", 10.0);
    sh_bb_set(&bb, "init_sp", 10.0);
    sh_bb_set(&bb, "duration", 3.0);
    sh_bb_set(&bb, "atk", 0.50);            /* +50% ATK */
    sh_bb_set(&bb, "def", 0.40);            /* +40% DEF */
    sh_bb_set(&bb, "attack_speed", 30.0);   /* +30 ASPD */
    sh_bb_set(&bb, "atk_scale", 1.5);
    sh_bb_set(&bb, "max_target", 2.0);
    sh_bb_set(&bb, "range_extend", 2.0);
    sh_bb_set(&bb, "def_ignore", 100.0);
    sh_bb_set(&bb, "res_ignore", 0.2);
    sh_bb_set(&bb, "shield", 0.25);         /* 25% max HP = 500 shield */

    ShGenericSkillMeta meta;
    sh_generic_meta_init(&meta);
    meta.trigger = SH_TRIG_SP_FULL;

    ShGenericKit kit;
    assert(sh_generic_kit_build(&kit, SH_SUBPROF_NONE, &bb, &meta));
    assert(kit.generic_kind == SH_GSK_DURATION);
    assert(kit.skill_rt.kind == SH_SK_DURATION);
    assert(sh_generic_kit_install(&kit, b, &bus, ally));

    sh_battle_start(b);
    /* Step 2 ticks: skill casts immediately (init_sp == sp_cost) */
    sh_battle_advance(b, 2);

    assert(kit.skill_rt.active == true);
    const ShUnitStats *s = sh_unit_stats_fast(b, &b->units[ally]);
    assert(NEAR(s->atk, 750.0, 1e-6));
    assert(NEAR(s->def, 280.0, 1e-6));
    assert(NEAR(s->aspd, 130.0, 1e-6));
    assert(s->range_extend == 2);
    assert(NEAR(s->def_ignore_flat, 100.0, 1e-6));
    assert(NEAR(s->res_ignore_pct, 0.2, 1e-6));
    assert(NEAR(s->shield, 500.0, 1e-6));

    /* Advance 3.5s (105 ticks): skill expires and stats return to base */
    sh_battle_advance(b, 105);
    assert(kit.skill_rt.active == false);
    s = sh_unit_stats_fast(b, &b->units[ally]);
    assert(NEAR(s->atk, 500.0, 1e-6));
    assert(s->range_extend == 0);

    sh_generic_kit_uninstall(&kit);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

static void test_generic_kit_ammo_charges_instant_toggle_passive(void) {
    ShHookBus bus;
    ShRect rect = { 0, 8, 0, 10 };
    ShBattle *b = make_open_battle(202u, rect, &bus);

    /* 1. AMMO skill running live in battle */
    int32_t ally = add_ally_unit(b, 4, 2, SH_DIR_RIGHT, 2000.0, 400.0, 100.0, 1, NULL, 0);
    add_enemy_spawn(b, 3.0, 4.0, 0.001, 50000.0, 0.0, 1.0, 4, 9);

    ShBlackboard bb_ammo;
    sh_bb_init(&bb_ammo);
    sh_bb_set(&bb_ammo, "sp_cost", 10.0);
    sh_bb_set(&bb_ammo, "init_sp", 10.0);
    sh_bb_set(&bb_ammo, "ammo", 3.0);
    sh_bb_set(&bb_ammo, "atk_scale", 1.8);

    ShGenericSkillMeta meta;
    sh_generic_meta_init(&meta);
    ShGenericKit kit_ammo;
    assert(sh_generic_kit_build(&kit_ammo, SH_SUBPROF_NONE, &bb_ammo, &meta));
    assert(kit_ammo.generic_kind == SH_GSK_AMMO);
    assert(kit_ammo.skill_rt.ammo_max == 3);
    assert(sh_generic_kit_install(&kit_ammo, b, &bus, ally));

    sh_battle_start(b);
    /* Advance 2 ticks -> activates with 3 ammo */
    sh_battle_advance(b, 2);
    assert(kit_ammo.skill_rt.active);
    assert(kit_ammo.skill_rt.ammo_left <= 3);

    /* Advance 4 seconds -> ally attacks >= 3 times, depletes ammo and ends skill */
    sh_battle_advance(b, 120);
    assert(!kit_ammo.skill_rt.active);
    assert(kit_ammo.skill_rt.ammo_left == 0);
    sh_generic_kit_uninstall(&kit_ammo);

    /* 2. CHARGES skill */
    ShBlackboard bb_chg;
    sh_bb_init(&bb_chg);
    sh_bb_set(&bb_chg, "sp_cost", 5.0);
    sh_bb_set(&bb_chg, "init_sp", 15.0);
    sh_bb_set(&bb_chg, "charges", 3.0);
    sh_bb_set(&bb_chg, "atk_scale", 2.0);
    ShGenericKit kit_chg;
    assert(sh_generic_kit_build(&kit_chg, SH_SUBPROF_NONE, &bb_chg, &meta));
    assert(kit_chg.generic_kind == SH_GSK_CHARGES);
    assert(kit_chg.skill_rt.max_charges == 3);
    assert(kit_chg.skill_rt.charges == 3);

    /* 3. INSTANT skill */
    ShBlackboard bb_inst;
    sh_bb_init(&bb_inst);
    sh_bb_set(&bb_inst, "sp_cost", 6.0);
    sh_bb_set(&bb_inst, "atk_scale", 2.5);
    ShGenericKit kit_inst;
    assert(sh_generic_kit_build(&kit_inst, SH_SUBPROF_NONE, &bb_inst, &meta));
    assert(kit_inst.generic_kind == SH_GSK_INSTANT);
    assert(kit_inst.skill_rt.kind == SH_SK_INSTANT);
    assert(kit_inst.skill_rt.has_attack_override);

    /* 4. TOGGLE skill */
    ShBlackboard bb_tog;
    sh_bb_init(&bb_tog);
    sh_bb_set(&bb_tog, "sp_cost", 5.0);
    sh_bb_set(&bb_tog, "duration", -1.0);
    sh_bb_set(&bb_tog, "atk", 0.6);
    ShGenericKit kit_tog;
    assert(sh_generic_kit_build(&kit_tog, SH_SUBPROF_NONE, &bb_tog, &meta));
    assert(kit_tog.generic_kind == SH_GSK_TOGGLE);
    assert(kit_tog.skill_rt.kind == SH_SK_TOGGLE);

    /* 5. PASSIVE skill */
    ShBlackboard bb_pas;
    sh_bb_init(&bb_pas);
    sh_bb_set(&bb_pas, "atk", 0.30);
    sh_bb_set(&bb_pas, "attack_speed", 25.0);
    ShGenericKit kit_pas;
    assert(sh_generic_kit_build(&kit_pas, SH_SUBPROF_NONE, &bb_pas, &meta));
    assert(kit_pas.generic_kind == SH_GSK_PASSIVE);
    assert(kit_pas.skill_rt.kind == SH_SK_PASSIVE);
    assert(sh_generic_kit_install(&kit_pas, b, &bus, ally));
    sh_battle_step(b);
    assert(NEAR(sh_unit_stats_fast(b, &b->units[ally])->atk, 520.0, 1e-6));
    assert(NEAR(sh_unit_stats_fast(b, &b->units[ally])->aspd, 125.0, 1e-6));
    sh_generic_kit_uninstall(&kit_pas);

    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

static void test_generic_kit_heal_splash_push_elem_and_talents(void) {
    ShHookBus bus;
    ShRect rect = { 0, 8, 0, 10 };
    ShBattle *b = make_open_battle(203u, rect, &bus);

    int32_t range[] = { 0, 0, 0, 1, 0, 2, 0, 3 };
    int32_t ally = add_ally_unit(b, 4, 2, SH_DIR_RIGHT, 2000.0, 400.0, 100.0, 2, range, 4);
    int32_t injured = add_ally_unit(b, 4, 3, SH_DIR_RIGHT, 2000.0, 100.0, 100.0, 1, NULL, 0);
    b->ally_ranges[b->units[injured].ally_idx].profile.no_attack = true;

    add_enemy_spawn(b, 3.0, 4.0, 0.001, 5000.0, 0.0, 0.0, 4, 9);
    add_enemy_spawn(b, 3.5, 4.0, 0.001, 5000.0, 0.0, 0.0, 4, 9);

    ShBlackboard bb;
    sh_bb_init(&bb);
    sh_bb_set(&bb, "sp_cost", 4.0);
    sh_bb_set(&bb, "init_sp", 4.0);
    sh_bb_set(&bb, "duration", 5.0);
    sh_bb_set(&bb, "dmg_type", (double)SH_DMG_ARTS);
    sh_bb_set(&bb, "splash_radius", 1.5);
    sh_bb_set(&bb, "heal_scale", 0.5);
    sh_bb_set(&bb, "elem_ratio", 0.5);
    sh_bb_set(&bb, "force_level", 2.0);

    ShGenericSkillMeta meta;
    sh_generic_meta_init(&meta);
    meta.ally_heal = true;
    meta.elem_id = SH_ELEM_BURN;
    meta.is_directional_push = true;

    ShGenericKit kit;
    assert(sh_generic_kit_build(&kit, SH_SUBPROF_PUSHER, &bb, &meta));
    assert(kit.has_dmg_type && kit.dmg_type == SH_DMG_ARTS);
    assert(NEAR(kit.splash_radius, 1.5, 1e-9));
    assert(kit.has_force && kit.force_level == 2 && kit.is_directional_push);
    assert(sh_generic_kit_install(&kit, b, &bus, ally));

    /* genericTalents: valid unconditional stat talent + invalid extra-key talent */
    ShBlackboard talents[2];
    sh_bb_init(&talents[0]);
    sh_bb_set(&talents[0], "atk", 0.10);          /* +10% ATK */
    sh_bb_set(&talents[0], "attack_speed", 10.0); /* +10 ASPD */
    sh_bb_init(&talents[1]);
    sh_bb_set(&talents[1], "atk", 0.20);
    sh_bb_set(&talents[1], "proc_prob", 0.5);     /* unknown key -> rejected */

    sh_battle_start(b);
    int32_t installed = sh_generic_talents_install(b, ally, talents, 2);
    assert(installed == 1);
    assert(NEAR(sh_unit_stats_fast(b, &b->units[ally])->atk, 440.0, 1e-6));

    /* Injure ally2 before advancing */
    b->units[injured].hp = 1000.0;
    sh_battle_advance(b, 45);

    /* Both enemies took splash damage, enemy 0 was pushed right and got burn buildup, ally2 healed */
    assert(b->units[injured].hp > 1000.0);
    ShUnit *e0 = &b->units[b->enemy_slots[0]];
    ShUnit *e1 = &b->units[b->enemy_slots[1]];
    assert(e0->hp < 5000.0 && e1->hp < 5000.0);
    assert(e0->x > 3.5);
    assert(e0->elem[SH_ELEM_BURN] > 0.0);

    sh_generic_kit_uninstall(&kit);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

static void test_generic_kit_all_11_professions(void) {
    /* Verify subprof lookup & live hook bindings for all 11 professions */
    static const char *const profs[11] = {
        "boomerang", "chain", "medic", "drone", "mystic",
        "dollkeeper", "musha", "reaper", "merchant", "bard", "fortress"
    };
    for (int i = 0; i < 11; i++) {
        ShSubProf sp = sh_subprof_from_name(profs[i]);
        assert(sp != SH_SUBPROF_NONE);
        assert(strcmp(sh_subprof_name(sp), profs[i]) == 0);
    }

    ShHookBus bus;
    ShRect rect = { 0, 8, 0, 10 };
    ShBattle *b = make_open_battle(204u, rect, &bus);

    int32_t range[] = { 0, 0, 0, 1, 0, 2, 1, 0, -1, 0 };
    int32_t u_doll = add_ally_unit(b, 2, 2, SH_DIR_RIGHT, 1000.0, 300.0, 100.0, 1, range, 5);
    int32_t u_bard = add_ally_unit(b, 2, 3, SH_DIR_RIGHT, 1000.0, 400.0, 100.0, 0, range, 5);
    int32_t u_merc = add_ally_unit(b, 2, 4, SH_DIR_RIGHT, 1000.0, 300.0, 100.0, 1, range, 5);
    int32_t u_mush = add_ally_unit(b, 4, 2, SH_DIR_RIGHT, 2000.0, 400.0, 100.0, 1, range, 5);
    int32_t u_drne = add_ally_unit(b, 4, 3, SH_DIR_RIGHT, 1000.0, 500.0, 100.0, 1, range, 5);
    int32_t u_fort = add_ally_unit(b, 4, 4, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 3, range, 5);
    int32_t u_myst = add_ally_unit(b, 6, 2, SH_DIR_RIGHT, 1000.0, 500.0, 100.0, 1, range, 5);
    int32_t u_boom = add_ally_unit(b, 6, 3, SH_DIR_RIGHT, 1000.0, 500.0, 100.0, 1, range, 5);
    int32_t u_chn  = add_ally_unit(b, 6, 4, SH_DIR_RIGHT, 1000.0, 500.0, 100.0, 1, range, 5);
    int32_t u_med  = add_ally_unit(b, 6, 5, SH_DIR_RIGHT, 1000.0, 400.0, 100.0, 1, range, 5);
    int32_t u_reap = add_ally_unit(b, 6, 6, SH_DIR_RIGHT, 2000.0, 400.0, 100.0, 2, range, 5);
    /* Disable auto attacks so hook tests are completely deterministic */
    int32_t all_u[] = { u_doll, u_bard, u_merc, u_mush, u_drne, u_fort, u_myst, u_boom, u_chn, u_med, u_reap };
    for (int i = 0; i < 11; i++) {
        b->ally_ranges[b->units[all_u[i]].ally_idx].profile.no_attack = true;
    }

    add_enemy_spawn(b, 5.0, 6.0, 0.0, 10000.0, 0.0, 1.0, 6, 9);
    add_enemy_spawn(b, 5.5, 6.0, 0.0, 10000.0, 0.0, 1.0, 6, 9);

    ShBlackboard empty_bb;
    sh_bb_init(&empty_bb);
    ShGenericSkillMeta meta;
    sh_generic_meta_init(&meta);

    ShGenericKit kits[11];
    ShSubProf sps[11] = {
        SH_SUBPROF_DOLLKEEPER, SH_SUBPROF_BARD, SH_SUBPROF_MERCHANT, SH_SUBPROF_MUSHA,
        SH_SUBPROF_DRONE, SH_SUBPROF_FORTRESS, SH_SUBPROF_MYSTIC, SH_SUBPROF_BOOMERANG,
        SH_SUBPROF_CHAIN, SH_SUBPROF_MEDIC, SH_SUBPROF_REAPER
    };
    for (int i = 0; i < 11; i++) {
        assert(sh_generic_kit_build(&kits[i], sps[i], &empty_bb, &meta));
        assert(sh_generic_kit_install(&kits[i], b, &bus, all_u[i]));
    }

    sh_battle_start(b);
    sh_battle_step(b);
    int32_t e0 = b->enemy_slots[0];
    int32_t e1 = b->enemy_slots[1];

    /* Dollkeeper prevents fatal */
    ShHookCtx fctx;
    sh_hook_ctx_init(&fctx);
    fctx.unit_slot = u_doll;
    sh_hooks_emit(&bus, b, SH_HOOK_FATAL, &fctx);
    assert(fctx.prevented == true);
    assert(kits[0].prof_state.doll.in_doll == true);

    /* Bard ticks regen aura (u_merc at (2,4) is in u_bard's range), Merchant pays 3 DP after 3s */
    double dp_before = b->players[0].dp;
    sh_battle_advance(b, 95); /* ~3.17s */
    assert(b->players[0].dp < dp_before - 2.5);
    assert(kits[2].prof_state.merchant.payments >= 1);
    assert(sh_unit_stats_fast(b, &b->units[u_merc])->hp_regen > 0.0);

    /* Musha heals self on hit */
    b->units[u_mush].hp = 1000.0;
    ShHookCtx hctx;
    sh_hook_ctx_init(&hctx);
    hctx.source_slot = u_mush;
    hctx.target_slot = e0;
    sh_hooks_emit(&bus, b, SH_HOOK_HIT, &hctx);
    assert(b->units[u_mush].hp > 1000.0);

    /* Reaper queues self-heal on hit and delivers on tick */
    b->units[u_reap].hp = 1000.0;
    hctx.source_slot = u_reap;
    sh_hooks_emit(&bus, b, SH_HOOK_HIT, &hctx);
    sh_battle_advance(b, 5);
    assert(b->units[u_reap].hp > 1000.0);

    /* Drone funnel scales up on consecutive attacks */
    double e0_hp0 = b->units[e0].hp;
    ShHookCtx actx;
    sh_hook_ctx_init(&actx);
    actx.source_slot = u_drne;
    actx.target_slot = e0;
    sh_hooks_emit(&bus, b, SH_HOOK_ATTACK, &actx);
    double dmg1 = e0_hp0 - b->units[e0].hp;
    sh_hooks_emit(&bus, b, SH_HOOK_ATTACK, &actx);
    double dmg2 = (e0_hp0 - dmg1) - b->units[e0].hp;
    assert(dmg2 > dmg1);

    /* Mystic stores charge when no target, releases multi-hit on target */
    actx.source_slot = u_myst;
    actx.target_slot = -1;
    sh_hooks_emit(&bus, b, SH_HOOK_ATTACK, &actx);
    assert(kits[6].prof_state.mystic.stored == 1);
    actx.target_slot = e0;
    double pre_myst = b->units[e0].hp;
    sh_hooks_emit(&bus, b, SH_HOOK_ATTACK, &actx);
    assert(kits[6].prof_state.mystic.stored == 0);
    assert(b->units[e0].hp < pre_myst - 500.0);

    /* Chain hits both e0 and nearby e1 */
    double pre_c0 = b->units[e0].hp, pre_c1 = b->units[e1].hp;
    actx.source_slot = u_chn;
    actx.target_slot = e0;
    sh_hooks_emit(&bus, b, SH_HOOK_ATTACK, &actx);
    assert(b->units[e0].hp < pre_c0 && b->units[e1].hp < pre_c1);

    /* Medic heals injured ally */
    b->units[u_reap].hp = 1000.0;
    actx.source_slot = u_med;
    actx.target_slot = u_reap;
    sh_hooks_emit(&bus, b, SH_HOOK_ATTACK, &actx);
    assert(b->units[u_reap].hp > 1000.0);

    /* Boomerang throws & returns on ticks */
    actx.source_slot = u_boom;
    actx.target_slot = e0;
    sh_hooks_emit(&bus, b, SH_HOOK_ATTACK, &actx);
    assert(!sh_boomerang_can_attack(&kits[7].prof_state.boomerang, u_boom));
    sh_battle_advance(b, 60);
    assert(sh_boomerang_can_attack(&kits[7].prof_state.boomerang, u_boom));

    /* Fortress mode check */
    assert(kits[5].fortress_mode == SH_FORTRESS_RANGED_ARTILLERY);

    for (int i = 0; i < 11; i++) sh_generic_kit_uninstall(&kits[i]);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * 3. Zero-JS Plugin DSL Sandbox VM Tests
 * ========================================================================= */

static void test_dsl_vocab_tables(void) {
    /* 12 triggers */
    static const char *const trigs[12] = {
        "battleStart", "deploy", "tick", "attack", "hit", "damaged",
        "heal", "kill", "death", "skillStart", "skillEnd", "statusApplied"
    };
    for (int i = 0; i < 12; i++) {
        assert(sh_dsl_trigger_from_name(trigs[i]) == i);
        assert(strcmp(sh_dsl_trigger_name((ShDslTrigger)i), trigs[i]) == 0);
    }
    assert(sh_dsl_trigger_from_name("unknown") == -1);

    /* 6 conditions */
    static const char *const conds[6] = {
        "hpBelow", "hpAbove", "inSkill", "isBlocked", "chance", "targetKind"
    };
    for (int i = 0; i < 6; i++) {
        assert(sh_dsl_cond_from_name(conds[i]) == i);
        assert(strcmp(sh_dsl_cond_name((ShDslCondOp)i), conds[i]) == 0);
    }

    /* 12 actions */
    static const char *const acts[12] = {
        "dealDamage", "heal", "addBuff", "applyStatus", "gainSp", "applyElement",
        "push", "pull", "addShield", "modifyDmg", "setFlag", "addLayer"
    };
    for (int i = 0; i < 12; i++) {
        assert(sh_dsl_action_from_name(acts[i]) == i);
        assert(strcmp(sh_dsl_action_name((ShDslActionOp)i), acts[i]) == 0);
    }

    /* 8 targets */
    static const char *const tgts[8] = {
        "self", "target", "source", "allEnemiesInRange", "nearestEnemy",
        "lowestHpAlly", "allAlliesInRange", "blockedEnemies"
    };
    for (int i = 0; i < 8; i++) {
        assert(sh_dsl_target_from_name(tgts[i]) == i);
        assert(strcmp(sh_dsl_target_name((ShDslTargetSel)i), tgts[i]) == 0);
    }

    /* 11 value ops */
    static const char *const vops[11] = {
        "const", "bb", "stat", "mul", "add", "sub", "div", "min", "max", "clamp", "stacks"
    };
    for (int i = 0; i < 11; i++) {
        assert(sh_dsl_val_op_from_name(vops[i]) == i);
        assert(strcmp(sh_dsl_val_op_name((ShDslValOp)i), vops[i]) == 0);
    }
}

static void test_dsl_validator_rejections(void) {
    ShDslValidationResult vr;
    ShDslProgram p;

    /* Bad version */
    sh_dsl_program_init(&p, "plug_1");
    p.dsl_version = 2;
    assert(!sh_dsl_validate(&p, true, &vr) && vr.code == SH_DSL_ERR_VERSION);

    /* Bad plugin id (empty / illegal char) */
    sh_dsl_program_init(&p, "");
    assert(!sh_dsl_validate(&p, true, &vr) && vr.code == SH_DSL_ERR_PLUGIN_ID);
    sh_dsl_program_init(&p, "bad/plugin!");
    assert(!sh_dsl_validate(&p, true, &vr) && vr.code == SH_DSL_ERR_PLUGIN_ID);

    /* Invalid budget */
    sh_dsl_program_init(&p, "plug_1");
    p.budget = -5;
    assert(!sh_dsl_validate(&p, true, &vr) && vr.code == SH_DSL_ERR_BUDGET);
    p.budget = SH_DSL_BUDGET_MAX + 1;
    assert(!sh_dsl_validate(&p, true, &vr) && vr.code == SH_DSL_ERR_BUDGET);

    /* Literal division by 0 */
    sh_dsl_program_init(&p, "plug_1");
    int16_t v1 = sh_dsl_val_const(&p, 100.0);
    int16_t v0 = sh_dsl_val_const(&p, 0.0);
    int16_t vd = sh_dsl_val_binop(&p, SH_DSL_VAL_DIV, v1, v0);
    ShDslAction a = {0};
    a.op = SH_DSL_ACT_DEAL_DAMAGE;
    a.target = SH_DSL_TGT_TARGET;
    a.amount_val = vd;
    a.then_start = -1;
    int16_t ai = sh_dsl_add_action(&p, &a);
    ShDslRule r = {0};
    r.trigger = SH_DSL_TRIG_HIT;
    r.action_start = ai;
    r.action_count = 1;
    sh_dsl_add_rule(&p, &r);
    assert(!sh_dsl_validate(&p, true, &vr) && vr.code == SH_DSL_ERR_DIV0);

    /* Out-of-bounds literal on addBuff atkPct (cap = 64.0) */
    sh_dsl_program_init(&p, "plug_1");
    int16_t huge = sh_dsl_val_const(&p, 9999.0);
    memset(&a, 0, sizeof(a));
    a.op = SH_DSL_ACT_ADD_BUFF;
    a.target = SH_DSL_TGT_SELF;
    a.duration_val = -1;
    a.then_start = -1;
    a.mod_count = 1;
    a.mods[0] = (ShDslBuffModSpec){ .is_mul = false, .mod_id = SH_ADD_ATK_PCT, .val_idx = huge };
    ai = sh_dsl_add_action(&p, &a);
    memset(&r, 0, sizeof(r));
    r.trigger = SH_DSL_TRIG_BATTLE_START;
    r.action_start = ai;
    r.action_count = 1;
    sh_dsl_add_rule(&p, &r);
    assert(!sh_dsl_validate(&p, true, &vr) && vr.code == SH_DSL_ERR_BOUND);

    /* Tick interval below SH_TICK */
    sh_dsl_program_init(&p, "plug_1");
    memset(&r, 0, sizeof(r));
    r.trigger = SH_DSL_TRIG_TICK;
    r.interval = 0.001;
    sh_dsl_add_rule(&p, &r);
    assert(!sh_dsl_validate(&p, true, &vr) && vr.code == SH_DSL_ERR_EVERY);

    /* Cycle in value graph */
    sh_dsl_program_init(&p, "plug_1");
    int16_t c0 = sh_dsl_val_binop(&p, SH_DSL_VAL_ADD, 0, 0);
    memset(&a, 0, sizeof(a));
    a.op = SH_DSL_ACT_HEAL;
    a.target = SH_DSL_TGT_SELF;
    a.amount_val = c0;
    a.then_start = -1;
    ai = sh_dsl_add_action(&p, &a);
    memset(&r, 0, sizeof(r));
    r.trigger = SH_DSL_TRIG_TICK;
    r.action_start = ai;
    r.action_count = 1;
    sh_dsl_add_rule(&p, &r);
    assert(!sh_dsl_validate(&p, true, &vr) && vr.code == SH_DSL_ERR_LOOP);

    /* Then nesting > 4 */
    sh_dsl_program_init(&p, "plug_1");
    int16_t vc = sh_dsl_val_const(&p, 1.0);
    for (int d = 0; d < 6; d++) {
        memset(&a, 0, sizeof(a));
        a.op = SH_DSL_ACT_ADD_LAYER;
        a.target = SH_DSL_TGT_SELF;
        a.amount_val = vc;
        a.then_start = (d < 5) ? (int16_t)(d + 1) : -1;
        a.then_count = (d < 5) ? 1 : 0;
        sh_dsl_add_action(&p, &a);
    }
    memset(&r, 0, sizeof(r));
    r.trigger = SH_DSL_TRIG_DEPLOY;
    r.action_start = 0;
    r.action_count = 1;
    sh_dsl_add_rule(&p, &r);
    assert(!sh_dsl_validate(&p, true, &vr) && vr.code == SH_DSL_ERR_LOOP);

    /* Invalid damage times > 8 */
    sh_dsl_program_init(&p, "plug_1");
    vc = sh_dsl_val_const(&p, 10.0);
    memset(&a, 0, sizeof(a));
    a.op = SH_DSL_ACT_DEAL_DAMAGE;
    a.target = SH_DSL_TGT_TARGET;
    a.amount_val = vc;
    a.times = 9;
    a.then_start = -1;
    ai = sh_dsl_add_action(&p, &a);
    memset(&r, 0, sizeof(r));
    r.trigger = SH_DSL_TRIG_HIT;
    r.action_start = ai;
    r.action_count = 1;
    sh_dsl_add_rule(&p, &r);
    assert(!sh_dsl_validate(&p, true, &vr) && vr.code == SH_DSL_ERR_NUMBER);
}

static void test_dsl_value_ops_and_bounds_clamping(void) {
    ShHookBus bus;
    ShRect rect = { 0, 6, 0, 8 };
    ShBattle *b = make_open_battle(301u, rect, &bus);

    int32_t ally = add_ally_unit(b, 3, 2, SH_DIR_RIGHT, 2000.0, 500.0, 100.0, 1, NULL, 0);
    sh_battle_start(b);

    /* Add a 3-stack buff to ally for SH_DSL_VAL_STACKS */
    uint32_t stk_key = sh_key_hash("test:stacks");
    ShBuff sb;
    memset(&sb, 0, sizeof(sb));
    sb.key_hash = stk_key;
    sb.duration = INFINITY;
    sb.stacks = 3;
    sb.max_stacks = 5;
    sb.refresh = SH_REFRESH_STACK;
    sh_unit_add_buff(b, &b->units[ally], &sb);

    ShBlackboard bb;
    sh_bb_init(&bb);
    sh_bb_set(&bb, "scale", 1.5);
    sh_bb_set(&bb, "zero", 0.0);

    ShDslProgram p;
    sh_dsl_program_init(&p, "val_test");
    int16_t v_const  = sh_dsl_val_const(&p, 10.0);
    int16_t v_bb     = sh_dsl_val_bb(&p, "scale", 1.0);
    int16_t v_zero   = sh_dsl_val_bb(&p, "zero", 1.0);
    int16_t v_atk    = sh_dsl_val_stat(&p, SH_DSL_STAT_ATK, SH_DSL_REF_SELF);
    int16_t v_mul    = sh_dsl_val_binop(&p, SH_DSL_VAL_MUL, v_atk, v_bb);     /* 500 * 1.5 = 750 */
    int16_t v_add    = sh_dsl_val_binop(&p, SH_DSL_VAL_ADD, v_mul, v_const);  /* 760 */
    int16_t v_sub    = sh_dsl_val_binop(&p, SH_DSL_VAL_SUB, v_add, v_const);  /* 750 */
    int16_t v_div    = sh_dsl_val_binop(&p, SH_DSL_VAL_DIV, v_sub, v_const);  /* 75 */
    int16_t v_div0   = sh_dsl_val_binop(&p, SH_DSL_VAL_DIV, v_sub, v_zero);   /* runtime div0 -> 0 */
    int16_t v_min    = sh_dsl_val_binop(&p, SH_DSL_VAL_MIN, v_div, v_const);  /* 10 */
    int16_t v_max    = sh_dsl_val_binop(&p, SH_DSL_VAL_MAX, v_div, v_const);  /* 75 */
    int16_t v_hi     = sh_dsl_val_const(&p, 50.0);
    int16_t v_clamp  = sh_dsl_val_clamp(&p, v_div, v_const, v_hi);            /* clamp(75, 10, 50) = 50 */
    int16_t v_stacks = sh_dsl_val_stacks(&p, stk_key, SH_DSL_REF_SELF);       /* 3 */

    /* Runtime bounds clamping: mul(500, 1.5) = 750 used as ATK_PCT buff -> clamped to 64.0 */
    ShDslAction ab = {0};
    ab.op = SH_DSL_ACT_ADD_BUFF;
    ab.target = SH_DSL_TGT_SELF;
    ab.key_hash = sh_key_hash("dsl:clamped");
    ab.duration_val = -1;
    ab.then_start = -1;
    ab.mod_count = 1;
    ab.mods[0] = (ShDslBuffModSpec){ .is_mul = false, .mod_id = SH_ADD_ATK_PCT, .val_idx = v_mul };
    int16_t ai = sh_dsl_add_action(&p, &ab);
    ShDslRule r = {0};
    r.trigger = SH_DSL_TRIG_BATTLE_START;
    r.action_start = ai;
    r.action_count = 1;
    sh_dsl_add_rule(&p, &r);

    ShDslRuntime rt;
    ShDslValidationResult err;
    assert(sh_dsl_install_program(&rt, &p, &bb, b, &bus, ally, NULL, &err));

    assert(NEAR(sh_dsl_eval_value(&rt, v_const, -1, ally), 10.0, 1e-9));
    assert(NEAR(sh_dsl_eval_value(&rt, v_bb, -1, ally), 1.5, 1e-9));
    assert(NEAR(sh_dsl_eval_value(&rt, v_atk, -1, ally), 500.0, 1e-9));
    assert(NEAR(sh_dsl_eval_value(&rt, v_mul, -1, ally), 750.0, 1e-9));
    assert(NEAR(sh_dsl_eval_value(&rt, v_add, -1, ally), 760.0, 1e-9));
    assert(NEAR(sh_dsl_eval_value(&rt, v_sub, -1, ally), 750.0, 1e-9));
    assert(NEAR(sh_dsl_eval_value(&rt, v_div, -1, ally), 75.0, 1e-9));
    assert(NEAR(sh_dsl_eval_value(&rt, v_div0, -1, ally), 0.0, 1e-9));
    assert(NEAR(sh_dsl_eval_value(&rt, v_min, -1, ally), 10.0, 1e-9));
    assert(NEAR(sh_dsl_eval_value(&rt, v_max, -1, ally), 75.0, 1e-9));
    assert(NEAR(sh_dsl_eval_value(&rt, v_clamp, -1, ally), 50.0, 1e-9));
    assert(NEAR(sh_dsl_eval_value(&rt, v_stacks, -1, ally), 3.0, 1e-9));

    /* Fire battleStart -> buff ATK_PCT clamped to 64.0 => atk = 500 * (1 + 64) = 32500 */
    ShHookCtx ctx;
    sh_hook_ctx_init(&ctx);
    sh_hooks_emit(&bus, b, SH_HOOK_BATTLE_START, &ctx);
    assert(NEAR(sh_unit_stats_fast(b, &b->units[ally])->atk, 500.0 * 65.0, 1e-6));

    sh_dsl_uninstall(&rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

static void test_dsl_all_triggers_conditions_actions_targets(void) {
    ShHookBus bus;
    ShRect rect = { 0, 8, 0, 10 };
    ShBattle *b = make_open_battle(302u, rect, &bus);

    int32_t range[] = { 0, 0, 0, 1, 0, 2, 0, 3 };
    int32_t ally = add_ally_unit(b, 4, 2, SH_DIR_RIGHT, 2000.0, 400.0, 100.0, 2, range, 4);
    int32_t ally2 = add_ally_unit(b, 4, 3, SH_DIR_RIGHT, 2000.0, 100.0, 100.0, 0, NULL, 0);
    b->ally_ranges[b->units[ally].ally_idx].profile.no_attack = true;
    b->ally_ranges[b->units[ally2].ally_idx].profile.no_attack = true;

    add_enemy_spawn(b, 2.2, 4.0, 1.0, 5000.0, 0.0, 0.0, 4, 0); /* blocked by ally at (4,2) */
    add_enemy_spawn(b, 4.0, 4.0, 0.0, 5000.0, 0.0, 0.0, 4, 9); /* in range at (4,4) */

    ShSkillRuntime sk;
    sh_skill_rt_init(&sk, SH_SK_DURATION, SH_TRIG_SP_FULL, SH_SP_TIME, 20.0, 0.0, 10.0, 0, 1);

    ShDslProgram p;
    sh_dsl_program_init(&p, "full_vocab");

    int16_t v_one   = sh_dsl_val_const(&p, 1.0);
    int16_t v_50    = sh_dsl_val_const(&p, 50.0);
    int16_t v_200   = sh_dsl_val_const(&p, 200.0);
    int16_t v_300   = sh_dsl_val_const(&p, 300.0);
    int16_t v_3s    = sh_dsl_val_const(&p, 3.0);
    int16_t v_5sp   = sh_dsl_val_const(&p, 5.0);
    int16_t v_f2    = sh_dsl_val_const(&p, 2.0);
    int16_t v_1p5   = sh_dsl_val_const(&p, 1.5);
    int16_t v_half  = sh_dsl_val_const(&p, 0.5);
    int16_t v_prob1 = sh_dsl_val_const(&p, 1.0);
    int16_t v_prob0 = sh_dsl_val_const(&p, 0.0);
    uint32_t lay_key = sh_key_hash("bond:test");

    /* Action 0: addLayer(+1) on self */
    ShDslAction a = {0};
    a.op = SH_DSL_ACT_ADD_LAYER; a.target = SH_DSL_TGT_SELF; a.amount_val = v_one; a.key_hash = lay_key; a.then_start = -1;
    int16_t a_layer = sh_dsl_add_action(&p, &a);

    /* Action 1: dealDamage(200 true) on allEnemiesInRange */
    memset(&a, 0, sizeof(a));
    a.op = SH_DSL_ACT_DEAL_DAMAGE; a.target = SH_DSL_TGT_ALL_ENEMIES_IN_RANGE; a.amount_val = v_200; a.dmg_type = SH_DMG_TRUE; a.then_start = -1;
    int16_t a_dmg_all = sh_dsl_add_action(&p, &a);

    /* Action 2: heal(300) on lowestHpAlly */
    memset(&a, 0, sizeof(a));
    a.op = SH_DSL_ACT_HEAL; a.target = SH_DSL_TGT_LOWEST_HP_ALLY; a.amount_val = v_300; a.then_start = -1;
    int16_t a_heal_low = sh_dsl_add_action(&p, &a);

    /* Action 3: applyStatus(STUN 3s) on blockedEnemies */
    memset(&a, 0, sizeof(a));
    a.op = SH_DSL_ACT_APPLY_STATUS; a.target = SH_DSL_TGT_BLOCKED_ENEMIES; a.status_id = SH_STATUS_STUN; a.duration_val = v_3s; a.extra_val = -1; a.then_start = -1;
    int16_t a_stun_blk = sh_dsl_add_action(&p, &a);

    /* Action 4: gainSp(5) on self */
    memset(&a, 0, sizeof(a));
    a.op = SH_DSL_ACT_GAIN_SP; a.target = SH_DSL_TGT_SELF; a.amount_val = v_5sp; a.then_start = -1;
    int16_t a_sp = sh_dsl_add_action(&p, &a);

    /* Action 5: applyElement(BURN 200) on nearestEnemy */
    memset(&a, 0, sizeof(a));
    a.op = SH_DSL_ACT_APPLY_ELEMENT; a.target = SH_DSL_TGT_NEAREST_ENEMY; a.elem_id = SH_ELEM_BURN; a.amount_val = v_200; a.then_start = -1;
    int16_t a_elem = sh_dsl_add_action(&p, &a);

    /* Action 6: push(2) on target */
    memset(&a, 0, sizeof(a));
    a.op = SH_DSL_ACT_PUSH; a.target = SH_DSL_TGT_TARGET; a.amount_val = v_f2; a.push_directional = true; a.then_start = -1;
    int16_t a_push = sh_dsl_add_action(&p, &a);

    /* Action 7: pull(2) on target */
    memset(&a, 0, sizeof(a));
    a.op = SH_DSL_ACT_PULL; a.target = SH_DSL_TGT_TARGET; a.amount_val = v_f2; a.then_start = -1;
    int16_t a_pull = sh_dsl_add_action(&p, &a);

    /* Action 8: addShield(300) on allAlliesInRange */
    memset(&a, 0, sizeof(a));
    a.op = SH_DSL_ACT_ADD_SHIELD; a.target = SH_DSL_TGT_ALL_ALLIES_IN_RANGE; a.amount_val = v_300; a.duration_val = -1; a.then_start = -1;
    int16_t a_shield = sh_dsl_add_action(&p, &a);

    /* Action 9: modifyDmg(*1.5) */
    memset(&a, 0, sizeof(a));
    a.op = SH_DSL_ACT_MODIFY_DMG; a.target = SH_DSL_TGT_SELF; a.amount_val = v_1p5; a.modify_is_mul = true; a.then_start = -1;
    int16_t a_mod = sh_dsl_add_action(&p, &a);

    /* Action 10: setFlag(SH_FLAG_STEALTH) on self */
    memset(&a, 0, sizeof(a));
    a.op = SH_DSL_ACT_SET_FLAG; a.target = SH_DSL_TGT_SELF; a.flag_bits = SH_FLAG_STEALTH; a.duration_val = -1; a.then_start = -1;
    int16_t a_flag = sh_dsl_add_action(&p, &a);

    /* Action 11: addBuff(+50 ASPD) on source with then->addLayer */
    memset(&a, 0, sizeof(a));
    a.op = SH_DSL_ACT_ADD_BUFF; a.target = SH_DSL_TGT_SOURCE; a.duration_val = -1;
    a.mod_count = 1; a.mods[0] = (ShDslBuffModSpec){ .is_mul = false, .mod_id = SH_ADD_ASPD, .val_idx = v_50 };
    a.then_start = a_layer; a.then_count = 1;
    int16_t a_buff_then = sh_dsl_add_action(&p, &a);

    /* Wire up rules covering all 12 triggers & all 6 conditions */
    ShDslRule r;
    /* 1. battleStart -> addShield(allAlliesInRange) */
    memset(&r, 0, sizeof(r)); r.trigger = SH_DSL_TRIG_BATTLE_START; r.action_start = a_shield; r.action_count = 1;
    sh_dsl_add_rule(&p, &r);
    /* 2. deploy -> addBuff(source) then addLayer */
    memset(&r, 0, sizeof(r)); r.trigger = SH_DSL_TRIG_DEPLOY; r.action_start = a_buff_then; r.action_count = 1;
    sh_dsl_add_rule(&p, &r);
    /* 3. tick (interval 0.5, cond: isBlocked & chance=1.0) -> stun blockedEnemies */
    memset(&r, 0, sizeof(r)); r.trigger = SH_DSL_TRIG_TICK; r.interval = 0.5; r.action_start = a_stun_blk; r.action_count = 1;
    r.cond_count = 2;
    r.conds[0] = (ShDslCond){ .op = SH_DSL_COND_IS_BLOCKED, .subject = SH_DSL_REF_SELF };
    r.conds[1] = (ShDslCond){ .op = SH_DSL_COND_CHANCE, .val_idx = v_prob1 };
    sh_dsl_add_rule(&p, &r);
    /* 4. attack (cond: targetKind == ENEMY) -> modifyDmg(*1.5) */
    memset(&r, 0, sizeof(r)); r.trigger = SH_DSL_TRIG_ATTACK; r.action_start = a_mod; r.action_count = 1;
    r.cond_count = 1; r.conds[0] = (ShDslCond){ .op = SH_DSL_COND_TARGET_KIND, .expected_kind = SH_KIND_ENEMY };
    sh_dsl_add_rule(&p, &r);
    /* 5. hit (cond: inSkill) -> push(target) */
    memset(&r, 0, sizeof(r)); r.trigger = SH_DSL_TRIG_HIT; r.action_start = a_push; r.action_count = 1;
    r.cond_count = 1; r.conds[0] = (ShDslCond){ .op = SH_DSL_COND_IN_SKILL, .subject = SH_DSL_REF_SELF };
    sh_dsl_add_rule(&p, &r);
    /* 6. damaged (cond: hpBelow 0.5) -> setFlag(STEALTH) */
    memset(&r, 0, sizeof(r)); r.trigger = SH_DSL_TRIG_DAMAGED; r.action_start = a_flag; r.action_count = 1;
    r.cond_count = 1; r.conds[0] = (ShDslCond){ .op = SH_DSL_COND_HP_BELOW, .subject = SH_DSL_REF_SELF, .val_idx = v_half };
    sh_dsl_add_rule(&p, &r);
    /* 7. heal (cond: hpAbove 0.5) -> gainSp(5) */
    memset(&r, 0, sizeof(r)); r.trigger = SH_DSL_TRIG_HEAL; r.action_start = a_sp; r.action_count = 1;
    r.cond_count = 1; r.conds[0] = (ShDslCond){ .op = SH_DSL_COND_HP_ABOVE, .subject = SH_DSL_REF_SELF, .val_idx = v_half };
    sh_dsl_add_rule(&p, &r);
    /* 8. kill -> heal(lowestHpAlly) */
    memset(&r, 0, sizeof(r)); r.trigger = SH_DSL_TRIG_KILL; r.action_start = a_heal_low; r.action_count = 1;
    sh_dsl_add_rule(&p, &r);
    /* 9. death -> dealDamage(allEnemiesInRange) */
    memset(&r, 0, sizeof(r)); r.trigger = SH_DSL_TRIG_DEATH; r.action_start = a_dmg_all; r.action_count = 1;
    sh_dsl_add_rule(&p, &r);
    /* 10. skillStart -> applyElement(nearestEnemy) */
    memset(&r, 0, sizeof(r)); r.trigger = SH_DSL_TRIG_SKILL_START; r.action_start = a_elem; r.action_count = 1;
    sh_dsl_add_rule(&p, &r);
    /* 11. skillEnd -> pull(target) */
    memset(&r, 0, sizeof(r)); r.trigger = SH_DSL_TRIG_SKILL_END; r.action_start = a_pull; r.action_count = 1;
    sh_dsl_add_rule(&p, &r);
    /* 12. statusApplied (chance=0.0 -> never fires) */
    memset(&r, 0, sizeof(r)); r.trigger = SH_DSL_TRIG_STATUS_APPLIED; r.action_start = a_layer; r.action_count = 1;
    r.cond_count = 1; r.conds[0] = (ShDslCond){ .op = SH_DSL_COND_CHANCE, .val_idx = v_prob0 };
    sh_dsl_add_rule(&p, &r);

    ShDslRuntime rt;
    ShDslValidationResult err;
    assert(sh_dsl_install_program(&rt, &p, NULL, b, &bus, ally, &sk, &err));

    sh_battle_start(b);
    /* Advance 20 ticks so enemy0 walks into ally at (4,2) and gets blocked, and tick interval fires */
    sh_battle_advance(b, 20);
    int32_t e0 = b->enemy_slots[0];
    int32_t e1 = b->enemy_slots[1];
    assert(b->units[ally].blocking_count >= 1);
    assert((sh_unit_stats_fast(b, &b->units[e0])->flags & SH_FLAG_STUN) != 0u);

    /* battleStart -> shield on both ally & ally2 */
    ShHookCtx ctx;
    sh_hook_ctx_init(&ctx);
    sh_hooks_emit(&bus, b, SH_HOOK_BATTLE_START, &ctx);
    assert(NEAR(sh_unit_stats_fast(b, &b->units[ally])->shield, 300.0, 1e-6));
    assert(NEAR(sh_unit_stats_fast(b, &b->units[ally2])->shield, 300.0, 1e-6));

    /* deploy -> +50 ASPD + 1 layer */
    sh_hook_ctx_init(&ctx);
    ctx.unit_slot = ally; ctx.source_slot = ally;
    sh_hooks_emit(&bus, b, SH_HOOK_DEPLOY, &ctx);
    assert(NEAR(sh_unit_stats_fast(b, &b->units[ally])->aspd, 150.0, 1e-6));
    assert(sh_dsl_get_layers(&rt, lay_key) == 1);

    /* attack -> modifyDmg * 1.5 when target is enemy */
    sh_hook_ctx_init(&ctx);
    ctx.source_slot = ally; ctx.target_slot = e1; ctx.mul = 1.0;
    sh_hooks_emit(&bus, b, SH_HOOK_ATTACK, &ctx);
    assert(NEAR(ctx.mul, 1.5, 1e-9));

    /* skillStart -> burn element on nearestEnemy; hit while inSkill -> push e1 right */
    sk.active = true;
    sh_hook_ctx_init(&ctx);
    ctx.unit_slot = ally;
    sh_hooks_emit(&bus, b, SH_HOOK_SKILL_START, &ctx);
    assert(b->units[e0].elem[SH_ELEM_BURN] >= 200.0 || b->units[e1].elem[SH_ELEM_BURN] >= 200.0);

    double e1_x0 = b->units[e1].x;
    sh_hook_ctx_init(&ctx);
    ctx.source_slot = ally; ctx.target_slot = e1;
    sh_hooks_emit(&bus, b, SH_HOOK_HIT, &ctx);
    assert(b->units[e1].x > e1_x0);

    /* skillEnd -> pull e1 back left */
    sk.active = false;
    double e1_x1 = b->units[e1].x;
    sh_hook_ctx_init(&ctx);
    ctx.unit_slot = ally; ctx.target_slot = e1;
    sh_hooks_emit(&bus, b, SH_HOOK_SKILL_END, &ctx);
    assert(b->units[e1].x < e1_x1);

    /* damaged with hpBelow 0.5 -> setFlag(STEALTH) */
    b->units[ally].hp = 800.0;
    sh_hook_ctx_init(&ctx);
    ctx.target_slot = ally; ctx.source_slot = e0;
    sh_hooks_emit(&bus, b, SH_HOOK_DAMAGED, &ctx);
    assert((sh_unit_stats_fast(b, &b->units[ally])->flags & SH_FLAG_STEALTH) != 0u);

    /* heal with hpAbove 0.5 -> gainSp(5) */
    b->units[ally].hp = 1500.0;
    sh_hook_ctx_init(&ctx);
    ctx.target_slot = ally; ctx.source_slot = ally2;
    sh_hooks_emit(&bus, b, SH_HOOK_HEAL, &ctx);
    assert(NEAR(sk.sp, 5.0, 1e-9));

    /* kill -> heal lowestHpAlly (ally2 at 500 HP) */
    b->units[ally2].hp = 500.0;
    sh_hook_ctx_init(&ctx);
    ctx.source_slot = ally; ctx.target_slot = e0;
    sh_hooks_emit(&bus, b, SH_HOOK_KILL, &ctx);
    assert(NEAR(b->units[ally2].hp, 800.0, 1e-6));

    /* statusApplied with chance=0 -> does NOT add layer */
    sh_hook_ctx_init(&ctx);
    ctx.target_slot = ally; ctx.status = SH_STATUS_COLD;
    sh_hooks_emit(&bus, b, SH_HOOK_STATUS_APPLIED, &ctx);
    assert(sh_dsl_get_layers(&rt, lay_key) == 1);

    /* death -> AoE true damage on enemies in range */
    double e0_pre = b->units[e0].hp;
    sh_hook_ctx_init(&ctx);
    ctx.unit_slot = ally;
    sh_hooks_emit(&bus, b, SH_HOOK_DEATH, &ctx);
    assert(b->units[e0].hp <= e0_pre - 199.0);

    sh_dsl_uninstall(&rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

static void external_damaged_counter(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    (void)b; (void)ctx;
    int32_t *cnt = (int32_t *)user_ctx;
    (*cnt)++;
}

static void test_dsl_antireentrancy_guard(void) {
    ShHookBus bus;
    ShRect rect = { 0, 6, 0, 8 };
    ShBattle *b = make_open_battle(303u, rect, &bus);

    /* Two units A and B: each has a DSL rule `damaged -> dealDamage(source, 50 true)`.
     * Without the `dsl` re-entrancy guard, A damaged by B -> A deals damage to B -> B damaged by A -> infinite loop! */
    int32_t uA = add_ally_unit(b, 3, 2, SH_DIR_RIGHT, 5000.0, 200.0, 0.0, 1, NULL, 0);
    int32_t uB = add_ally_unit(b, 3, 3, SH_DIR_LEFT,  5000.0, 200.0, 0.0, 1, NULL, 0);
    sh_battle_start(b);

    ShDslProgram pA, pB;
    sh_dsl_program_init(&pA, "reflect_a");
    int16_t vA = sh_dsl_val_const(&pA, 50.0);
    ShDslAction aA = {0};
    aA.op = SH_DSL_ACT_DEAL_DAMAGE;
    aA.target = SH_DSL_TGT_SOURCE;
    aA.amount_val = vA;
    aA.dmg_type = SH_DMG_TRUE;
    aA.then_start = -1;
    int16_t aiA = sh_dsl_add_action(&pA, &aA);
    ShDslRule rA = {0};
    rA.trigger = SH_DSL_TRIG_DAMAGED;
    rA.action_start = aiA;
    rA.action_count = 1;
    sh_dsl_add_rule(&pA, &rA);

    sh_dsl_program_init(&pB, "reflect_b");
    int16_t vB = sh_dsl_val_const(&pB, 50.0);
    ShDslAction aB = {0};
    aB.op = SH_DSL_ACT_DEAL_DAMAGE;
    aB.target = SH_DSL_TGT_SOURCE;
    aB.amount_val = vB;
    aB.dmg_type = SH_DMG_TRUE;
    aB.then_start = -1;
    int16_t aiB = sh_dsl_add_action(&pB, &aB);
    ShDslRule rB = {0};
    rB.trigger = SH_DSL_TRIG_DAMAGED;
    rB.action_start = aiB;
    rB.action_count = 1;
    sh_dsl_add_rule(&pB, &rB);

    int32_t external_seen = 0;
    sh_hooks_on(&bus, SH_HOOK_DAMAGED, external_damaged_counter, &external_seen, -10, -1, false);

    ShDslRuntime rtA, rtB;
    assert(sh_dsl_install_program(&rtA, &pA, NULL, b, &bus, uA, NULL, NULL));
    assert(sh_dsl_install_program(&rtB, &pB, NULL, b, &bus, uB, NULL, NULL));

    /* Trigger initial non-DSL damage: B hits A */
    ShHookCtx ctx;
    sh_hook_ctx_init(&ctx);
    ctx.source_slot = uB;
    ctx.target_slot = uA;
    ctx.unit_slot = uA;
    ctx.amount = 100.0;
    sh_hooks_emit(&bus, b, SH_HOOK_DAMAGED, &ctx);

    /* A reflected 50 damage to B once; B's DSL handler blocked re-entry on SH_HOOK_TAG_DSL! */
    assert(rtA.actions_executed == 1u);
    assert(rtB.actions_executed == 0u);
    assert(rtB.reentrancy_blocked == 1u);
    assert(NEAR(b->units[uB].hp, 4950.0, 1e-6));
    assert(NEAR(b->units[uA].hp, 5000.0, 1e-6));
    /* External non-DSL observer saw BOTH the initial damaged event AND the reflected one */
    assert(external_seen == 2);

    sh_dsl_uninstall(&rtA);
    sh_dsl_uninstall(&rtB);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

static void test_dsl_budget_exhaustion_8000(void) {
    ShHookBus bus;
    ShRect rect = { 0, 6, 0, 8 };
    ShBattle *b = make_open_battle(304u, rect, &bus);

    int32_t ally = add_ally_unit(b, 3, 2, SH_DIR_RIGHT, 2000.0, 300.0, 100.0, 1, NULL, 0);
    sh_battle_start(b);

    /* Build a plugin with default budget (8000):
     * - battleStart applies a +50% ATK plugin buff
     * - every tick runs 1 action (addLayer +1) */
    ShDslProgram p;
    sh_dsl_program_init(&p, "dos_plugin");
    p.budget = 0; /* defaults to SH_DSL_DEFAULT_BUDGET = 8000 */

    int16_t v_one = sh_dsl_val_const(&p, 1.0);
    int16_t v_atk = sh_dsl_val_const(&p, 0.5);
    uint32_t lay_key = sh_key_hash("dos:ticks");
    uint32_t buff_key = sh_key_hash("dos:buff");

    ShDslAction a0 = {0};
    a0.op = SH_DSL_ACT_ADD_BUFF;
    a0.target = SH_DSL_TGT_SELF;
    a0.key_hash = buff_key;
    a0.duration_val = -1;
    a0.then_start = -1;
    a0.mod_count = 1;
    a0.mods[0] = (ShDslBuffModSpec){ .is_mul = false, .mod_id = SH_ADD_ATK_PCT, .val_idx = v_atk };
    int16_t ai0 = sh_dsl_add_action(&p, &a0);

    ShDslAction a1 = {0};
    a1.op = SH_DSL_ACT_ADD_LAYER;
    a1.target = SH_DSL_TGT_SELF;
    a1.amount_val = v_one;
    a1.key_hash = lay_key;
    a1.then_start = -1;
    int16_t ai1 = sh_dsl_add_action(&p, &a1);

    ShDslRule r0 = {0};
    r0.trigger = SH_DSL_TRIG_BATTLE_START;
    r0.action_start = ai0;
    r0.action_count = 1;
    sh_dsl_add_rule(&p, &r0);

    ShDslRule r1 = {0};
    r1.trigger = SH_DSL_TRIG_TICK;
    r1.action_start = ai1;
    r1.action_count = 1;
    sh_dsl_add_rule(&p, &r1);

    ShDslRuntime rt;
    assert(sh_dsl_install_program(&rt, &p, NULL, b, &bus, ally, NULL, NULL));
    assert(rt.budget_limit == SH_DSL_DEFAULT_BUDGET);
    assert(sh_dsl_budget_remaining(&rt) == 8000);

    /* Action #1: battleStart buff */
    ShHookCtx ctx;
    sh_hook_ctx_init(&ctx);
    sh_hooks_emit(&bus, b, SH_HOOK_BATTLE_START, &ctx);
    assert(sh_dsl_budget_used(&rt) == 1);
    assert(NEAR(sh_unit_stats_fast(b, &b->units[ally])->atk, 450.0, 1e-6));

    /* Emit 8050 ticks directly on bus -> hits exact 8000 cutoff and strips plugin buff */
    sh_hook_ctx_init(&ctx);
    ctx.dt = SH_TICK;
    for (int i = 0; i < 8050; i++) {
        sh_hooks_emit(&bus, b, SH_HOOK_TICK, &ctx);
    }

    assert(sh_dsl_budget_disabled(&rt) == true);
    assert(sh_dsl_budget_used(&rt) == SH_DSL_DEFAULT_BUDGET);
    assert(sh_dsl_budget_remaining(&rt) == 0);
    assert(rt.actions_executed == (uint32_t)SH_DSL_DEFAULT_BUDGET);
    assert(sh_dsl_get_layers(&rt, lay_key) == SH_DSL_DEFAULT_BUDGET - 1);
    /* Plugin buff was stripped on budget cutoff! */
    assert(sh_unit_find_buff(b, &b->units[ally], buff_key) < 0);
    assert(NEAR(sh_unit_stats_fast(b, &b->units[ally])->atk, 300.0, 1e-6));

    sh_dsl_uninstall(&rt);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

int main(void) {
    printf("=== Pure-C23 Content Core, Stage Devices, Generic Kit & Plugin DSL Tests ===\n");

    /* Stage Devices */
    RUN_TEST(test_device_airflow_buff_and_push);
    RUN_TEST(test_device_crate_spawn_and_destruction);
    RUN_TEST(test_device_turret_periodic_fire_and_fragile);
    RUN_TEST(test_device_salt_cannon_charged_blast);
    RUN_TEST(test_device_mound_elevation);

    /* Generic Kit & Talents */
    RUN_TEST(test_generic_kit_duration_and_buffs);
    RUN_TEST(test_generic_kit_ammo_charges_instant_toggle_passive);
    RUN_TEST(test_generic_kit_heal_splash_push_elem_and_talents);
    RUN_TEST(test_generic_kit_all_11_professions);

    /* Plugin DSL Sandbox VM */
    RUN_TEST(test_dsl_vocab_tables);
    RUN_TEST(test_dsl_validator_rejections);
    RUN_TEST(test_dsl_value_ops_and_bounds_clamping);
    RUN_TEST(test_dsl_all_triggers_conditions_actions_targets);
    RUN_TEST(test_dsl_antireentrancy_guard);
    RUN_TEST(test_dsl_budget_exhaustion_8000);

    printf("=== ALL %d CONTENT CORE & DSL TESTS PASSED ===\n", g_tests_passed);
    return 0;
}
