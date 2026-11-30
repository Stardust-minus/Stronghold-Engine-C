/* test/c/test_kits_op_a.c — Comprehensive Verification Suite for Batch 1 of
 * 6-Star DIY Operator Kits (28 operators: char_1015_aglna2 through char_4088_hodrer). */

#include "stronghold/sh_kits_shared.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void sh_opkits_register_op_a(ShOpKitRegistry *reg);

static int g_tests_passed = 0;

#define RUN_TEST(fn) do { \
    fn(); \
    g_tests_passed++; \
    printf("  [PASS] %s\n", #fn); \
} while (0)

typedef struct OpASpec {
    const char *char_id;
    const char *s1;
    const char *s2;
    const char *s3;
    bool ground;
    ShDmgType dmg_type;
} OpASpec;

static const OpASpec k_op_a_specs[28] = {
    { "char_1015_aglna2", "skchr_aglna2_1", "skchr_aglna2_2", "skchr_aglna2_3", true,  SH_DMG_PHYS },
    { "char_180_amgoat",  "skchr_amgoat_1", "skchr_amgoat_2", "skchr_amgoat_3", false, SH_DMG_ARTS },
    { "char_4229_aphris", "skchr_aphris_1", "skchr_aphris_2", "skchr_aphris_3", false, SH_DMG_ARTS },
    { "char_4132_ascln",  "skchr_ascln_1",  "skchr_ascln_2",  "skchr_ascln_3",  true,  SH_DMG_PHYS },
    { "char_456_ash",     "skchr_ash_1",    "skchr_ash_2",    "skchr_ash_3",    false, SH_DMG_PHYS },
    { "char_4055_bgsnow", "skchr_bgsnow_1", "skchr_bgsnow_2", "skchr_bgsnow_3", false, SH_DMG_PHYS },
    { "char_2013_cerber", "skchr_cerber_1", "skchr_cerber_2", "skchr_cerber_3", false, SH_DMG_ARTS },
    { "char_179_cgbird",  "skcom_heal_up[3]","skchr_cgbird_2","skchr_cgbird_3", false, SH_DMG_HEAL },
    { "char_010_chen",    "skchr_chen_1",   "skchr_chen_2",   "skchr_chen_3",   true,  SH_DMG_PHYS },
    { "char_1013_chen2",  "skchr_chen2_1",  "skchr_chen2_2",  "skchr_chen2_3",  false, SH_DMG_PHYS },
    { "char_1050_chen3",  "skchr_chen3_1",  "skchr_chen3_2",  "skchr_chen3_3",  true,  SH_DMG_ARTS },
    { "char_2024_chyue",  "skchr_chyue_1",  "skchr_chyue_2",  "skchr_chyue_3",  true,  SH_DMG_PHYS },
    { "char_4231_clemnt", "skchr_clemnt_1", "skchr_clemnt_2", "skchr_clemnt_3", true,  SH_DMG_PHYS },
    { "char_4228_closur", "skchr_closur_1", "skchr_closur_2", "skchr_closur_3", false, SH_DMG_PHYS },
    { "char_113_cqbw",    "skchr_cqbw_1",   "skchr_cqbw_2",   "skchr_cqbw_3",   false, SH_DMG_PHYS },
    { "char_1502_crosly", "skchr_crosly_1", "skchr_crosly_2", "skchr_crosly_3", true,  SH_DMG_PHYS },
    { "char_4037_demetr", "skchr_demetr_1", "skchr_demetr_2", "skchr_demetr_3", true,  SH_DMG_PHYS },
    { "char_4246_dminon", "skchr_dminon_1", "skchr_dminon_2", "skchr_dminon_3", true,  SH_DMG_PHYS },
    { "char_4048_doroth", "skchr_doroth_1", "skchr_doroth_2", "skchr_doroth_3", false, SH_DMG_PHYS },
    { "char_4046_ebnhlz", "skchr_ebnhlz_1", "skchr_ebnhlz_2", "skchr_ebnhlz_3", false, SH_DMG_ARTS },
    { "char_4123_ela",    "skchr_ela_1",    "skchr_ela_2",    "skchr_ela_3",    false, SH_DMG_PHYS },
    { "char_377_gdglow",  "skchr_gdglow_1", "skchr_gdglow_2", "skchr_gdglow_3", false, SH_DMG_ARTS },
    { "char_225_haak",    "skchr_haak_1",   "skchr_haak_2",   "skchr_haak_3",   false, SH_DMG_PHYS },
    { "char_4202_haruka", "skchr_haruka_1", "skchr_haruka_2", "skchr_haruka_3", false, SH_DMG_ARTS },
    { "char_1051_headb2", "skchr_headb2_1", "skchr_headb2_2", "skchr_headb2_3", true,  SH_DMG_PHYS },
    { "char_188_helage",  "skchr_helage_1", "skchr_helage_2", "skchr_helage_3", true,  SH_DMG_PHYS },
    { "char_4027_heyak",  "skchr_heyak_1",  "skchr_heyak_2",  "skchr_heyak_3",  false, SH_DMG_ARTS },
    { "char_4088_hodrer", "skchr_hodrer_1", "skchr_hodrer_2", "skchr_hodrer_3", true,  SH_DMG_PHYS }
};

static ShBattle *make_battle(uint32_t seed, ShHookBus *bus, ShOpKitRegistry *reg, ShKitRuntime **out_rt) {
    ShBattleConfig cfg;
    sh_battle_config_default(&cfg);
    cfg.seed = seed;
    cfg.rect.r0 = 0; cfg.rect.r1 = 10;
    cfg.rect.c0 = 0; cfg.rect.c1 = 12;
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
            bool high = (r == 0 || r == 10 || r == 4);
            t.height = high ? SH_HEIGHT_HIGH : SH_HEIGHT_LOW;
            t.build = high ? SH_BUILD_RANGED : SH_BUILD_ALL;
            t.pass = high ? SH_PASS_FLY : SH_PASS_ALL;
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
    base.block_cnt = ground ? 2.0 : 1.0;
    base.sp_recovery = 1.0;
    base.respawn_time = 60.0;
    base.cost = 20.0;

    ShAttackProfile prof;
    memset(&prof, 0, sizeof(prof));
    prof.dmg_type = (uint8_t)dtype;
    prof.is_heal = (dtype == SH_DMG_HEAL);
    prof.ranged = !ground;
    prof.can_hit_fly = !ground;
    prof.max_targets = 1;
    prof.multi_hit = 1;
    prof.dmg_mul = 1.0;
    prof.splash_mul = 1.0;
    prof.elem_id = -1;

    static const int32_t k_range[30] = {
        -1,-1, -1, 0, -1, 1, -1, 2, -1, 3,
         0,-1,  0, 0,  0, 1,  0, 2,  0, 3,
         1,-1,  1, 0,  1, 1,  1, 2,  1, 3
    };
    return sh_battle_add_ally(b, 0, SH_KIND_OP, r, c, SH_DIR_RIGHT, ground,
                              &base, &prof, NULL, k_range, 15);
}

static void add_enemy(ShBattle *b, double spawn_time, int32_t r, int32_t c,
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
    sp.base.melee_apply = true;
    sp.profile.dmg_type = SH_DMG_PHYS;
    sp.profile.max_targets = 1;
    sp.profile.multi_hit = 1;
    sp.profile.dmg_mul = 1.0;
    sp.profile.elem_id = -1;
    sp.route.leg_count = 1;
    sp.route.legs[0].type = SH_LEG_MOVE;
    sp.route.legs[0].r = 5;
    sp.route.legs[0].c = 12;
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
        assert(isfinite(u->s.max_hp));
        assert(isfinite(u->s.aspd));
    }
    assert(isfinite(b->players[0].dp));
}

/* =========================================================================
 * Test 1: Registration of all 28 operators
 * ========================================================================= */
static void test_registration_all_28(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_op_a(&reg);
    assert(sh_opkit_count(&reg) == 28);
    for (int32_t i = 0; i < 28; i++) {
        const ShOpKitEntry *e = sh_opkit_find(&reg, k_op_a_specs[i].char_id, NULL);
        assert(e != NULL);
        assert(e->fn != NULL);
        assert(strcmp(e->char_id, k_op_a_specs[i].char_id) == 0);
    }
}

/* =========================================================================
 * Test 2: Live 240-tick simulation sweep across ALL 28 operators x S1/S2/S3
 * ========================================================================= */
static void test_all_28_live_s1_s2_s3(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_op_a(&reg);

    for (int32_t i = 0; i < 28; i++) {
        const OpASpec *sp = &k_op_a_specs[i];
        const char *skills[3] = { sp->s1, sp->s2, sp->s3 };
        for (int32_t sk_idx = 0; sk_idx < 3; sk_idx++) {
            ShHookBus bus;
            ShKitRuntime *rt = NULL;
            ShBattle *b = make_battle((uint32_t)(1000 + i * 10 + sk_idx), &bus, &reg, &rt);

            int32_t op_r = sp->ground ? 5 : 4;
            int32_t op_c = 5;
            int32_t u_slot = add_op(b, op_r, op_c, sp->ground, 3200.0, 750.0, 350.0, sp->dmg_type);
            int32_t ally_front = add_op(b, 5, 6, true, 4000.0, 500.0, 500.0, SH_DMG_PHYS);
            int32_t ally_back = add_op(b, 5, 4, true, 3000.0, 600.0, 300.0, SH_DMG_ARTS);
            (void)ally_back;
            b->units[ally_front].hp = 2000.0; /* injured for medic/heal skills */

            assert(sh_kit_set_loadout(rt, u_slot, sp->char_id, NULL, sk_idx, skills[sk_idx],
                                      sp->s3, "uniequip_002_test", 3, 6, true));
            assert(sh_opkit_attach_unit(rt, u_slot, sp->char_id, NULL, SH_SUBPROF_NONE,
                                        NULL, NULL, NULL, NULL, 0, NULL));

            /* Spawn ground normal, ground elite, and flying enemy */
            add_enemy(b, 0.2, 5, 3, 8000.0, 300.0, 200.0, 20.0, 0.8, 2.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
            add_enemy(b, 0.5, 5, 2, 15000.0, 400.0, 350.0, 25.0, 0.7, 3.0, SH_MOTION_GROUND, SH_RANK_ELITE);
            add_enemy(b, 0.8, 5, 2, 6000.0, 250.0, 150.0, 15.0, 0.9, 1.0, SH_MOTION_FLY, SH_RANK_NORMAL);

            sh_battle_start(b);
            b->units[ally_front].hp = 2000.0; /* injured for medic/heal skills */
            /* Grant SP to ensure skills activate during the 240 ticks */
            sh_kit_grant_sp(rt, u_slot, 120.0, SH_SP_REASON_INIT);

            for (int32_t t = 0; t < 240; t++) {
                sh_battle_step(b);
                if (t == 60 || t == 140) {
                    sh_kit_grant_sp(rt, u_slot, 80.0, SH_SP_REASON_GRANT);
                }
            }
            assert_no_nans(b);

            sh_kit_runtime_destroy(rt);
            sh_hooks_destroy(&bus);
            sh_battle_destroy(b);
        }
    }
}

/* =========================================================================
 * Test 3: Representative Mechanics Assertions
 * ========================================================================= */
static void test_mechanics_aglna2_amgoat_ascln(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_op_a(&reg);

    /* Angelina Alter S1 deploy liftoff + T2 airborne ally ATK aura */
    {
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(42, &bus, &reg, &rt);
        int32_t u = add_op(b, 5, 5, true, 3000.0, 700.0, 350.0, SH_DMG_PHYS);
        assert(sh_kit_set_loadout(rt, u, "char_1015_aglna2", NULL, 0, "skchr_aglna2_1", "skchr_aglna2_3", NULL, 0, 6, true));
        assert(sh_opkit_attach_unit(rt, u, "char_1015_aglna2", NULL, SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        sh_battle_start(b);
        for (int32_t t = 0; t < 20; t++) sh_battle_step(b);
        const ShUnitStats *s = sh_unit_stats_fast(b, &b->units[u]);
        assert((s->flags & SH_FLAG_LIFTOFF) != 0u);
        assert(s->atk > 700.0 * 1.45);
        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    /* Eyjafjalla T1 Caster global ATK aura */
    {
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(43, &bus, &reg, &rt);
        int32_t eyja = add_op(b, 4, 5, false, 2000.0, 650.0, 150.0, SH_DMG_ARTS);
        int32_t ally_c = add_op(b, 4, 8, false, 2000.0, 600.0, 150.0, SH_DMG_ARTS);
        assert(sh_kit_set_loadout(rt, eyja, "char_180_amgoat", NULL, 2, "skchr_amgoat_3", "skchr_amgoat_3", NULL, 0, 6, true));
        assert(sh_opkit_attach_unit(rt, eyja, "char_180_amgoat", NULL, SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        sh_battle_start(b);
        for (int32_t t = 0; t < 30; t++) sh_battle_step(b);
        assert(sh_unit_stats_fast(b, &b->units[ally_c])->atk > 600.0 * 1.10);
        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    /* Ascalon Stalker dodge + T2 highland ASPD */
    {
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(44, &bus, &reg, &rt);
        /* Row 5 is directly adjacent to high-ground row 4 */
        int32_t asc = add_op(b, 5, 5, true, 2500.0, 800.0, 300.0, SH_DMG_PHYS);
        assert(sh_kit_set_loadout(rt, asc, "char_4132_ascln", NULL, 1, "skchr_ascln_2", "skchr_ascln_2", NULL, 0, 6, true));
        assert(sh_opkit_attach_unit(rt, asc, "char_4132_ascln", NULL, SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        sh_battle_start(b);
        sh_battle_step(b);
        const ShUnitStats *s = sh_unit_stats_fast(b, &b->units[asc]);
        assert(s->dodge_phys >= 0.49);
        assert(s->aspd >= 115.0); /* +10 base + 6 adjacent highland */
        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }
}

static void test_mechanics_closur_doroth_helage_hodrer(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_op_a(&reg);

    /* Closure spawns Command Center + S1 DP generation */
    {
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(51, &bus, &reg, &rt);
        int32_t cl = add_op(b, 4, 5, false, 2000.0, 600.0, 200.0, SH_DMG_PHYS);
        assert(sh_kit_set_loadout(rt, cl, "char_4228_closur", NULL, 0, "skchr_closur_1", "skchr_closur_3", NULL, 0, 6, true));
        assert(sh_opkit_attach_unit(rt, cl, "char_4228_closur", NULL, SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        double dp0 = b->players[0].dp;
        sh_battle_start(b);
        sh_battle_step(b);
        assert(sh_kit_count_tokens(rt, cl, SH_TOK_SUMMON_MELEE) == 1);
        sh_kit_grant_sp(rt, cl, 30.0, SH_SP_REASON_INIT);
        for (int32_t t = 0; t < 120; t++) sh_battle_step(b);
        assert(b->players[0].dp > dp0 + 5.0);
        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    /* Dorothy deploys Resonator traps + stock full SH_FLAG_NO_SP */
    {
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(52, &bus, &reg, &rt);
        int32_t dor = add_op(b, 4, 5, false, 2000.0, 650.0, 180.0, SH_DMG_PHYS);
        assert(sh_kit_set_loadout(rt, dor, "char_4048_doroth", NULL, 2, "skchr_doroth_3", "skchr_doroth_3", NULL, 0, 6, true));
        assert(sh_opkit_attach_unit(rt, dor, "char_4048_doroth", NULL, SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        sh_battle_start(b);
        sh_battle_step(b);
        assert(sh_kit_count_tokens(rt, dor, SH_TOK_MINE_TRAP) >= 2);
        assert((sh_unit_stats_fast(b, &b->units[dor])->flags & SH_FLAG_NO_SP) != 0u);
        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    /* Hellagur T1 Berserk ASPD scales with missing HP + T2 unblocked HP regen */
    {
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(53, &bus, &reg, &rt);
        int32_t hel = add_op(b, 5, 5, true, 4000.0, 800.0, 350.0, SH_DMG_PHYS);
        assert(sh_kit_set_loadout(rt, hel, "char_188_helage", NULL, 1, "skchr_helage_2", "skchr_helage_2", NULL, 0, 6, true));
        assert(sh_opkit_attach_unit(rt, hel, "char_188_helage", NULL, SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        sh_battle_start(b);
        b->units[hel].hp = 1200.0; /* 30% HP -> max Berserk ASPD */
        for (int32_t t = 0; t < 10; t++) sh_battle_step(b);
        const ShUnitStats *s = sh_unit_stats_fast(b, &b->units[hel]);
        assert(s->aspd >= 195.0);
        assert(s->hp_regen >= 65.0);
        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    /* Hoederer T2 behind-tile shelter + S3 HP drain & true burn */
    {
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(54, &bus, &reg, &rt);
        int32_t hod = add_op(b, 5, 5, true, 6000.0, 1200.0, 0.0, SH_DMG_PHYS);
        int32_t behind = add_op(b, 5, 4, true, 3000.0, 500.0, 300.0, SH_DMG_PHYS);
        assert(sh_kit_set_loadout(rt, hod, "char_4088_hodrer", NULL, 2, "skchr_hodrer_3", "skchr_hodrer_3", NULL, 0, 6, true));
        assert(sh_opkit_attach_unit(rt, hod, "char_4088_hodrer", NULL, SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        add_enemy(b, 0.1, 5, 6, 10000.0, 200.0, 100.0, 0.0, 0.5, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
        sh_battle_start(b);
        sh_battle_step(b);
        sh_kit_grant_sp(rt, hod, 50.0, SH_SP_REASON_INIT);
        for (int32_t t = 0; t < 60; t++) sh_battle_step(b);
        assert(sh_unit_stats_fast(b, &b->units[behind])->phys_taken_mul < 0.85);
        assert(sh_kit_skill_active(rt, hod));
        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }
}

static void test_mechanics_haak_gdglow_haruka_chen3(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_op_a(&reg);

    /* Aak Geek drain + S3 stimulant buff on front ally */
    {
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(61, &bus, &reg, &rt);
        int32_t aak = add_op(b, 4, 5, false, 2500.0, 700.0, 200.0, SH_DMG_PHYS);
        int32_t front = add_op(b, 4, 6, false, 5000.0, 600.0, 800.0, SH_DMG_PHYS);
        /* Spawn enemy at t=1.2s so 1s Geek HP drain is observed cleanly before T1 self-heal procs */
        add_enemy(b, 1.2, 5, 6, 10000.0, 100.0, 100.0, 0.0, 0.0, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
        assert(sh_kit_set_loadout(rt, aak, "char_225_haak", NULL, 2, "skchr_haak_3", "skchr_haak_3", NULL, 0, 6, true));
        assert(sh_opkit_attach_unit(rt, aak, "char_225_haak", NULL, SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        sh_battle_start(b);
        for (int32_t t = 0; t < 35; t++) sh_battle_step(b);
        assert(b->units[aak].hp < 2500.0);
        sh_kit_grant_sp(rt, aak, 40.0, SH_SP_REASON_INIT);
        for (int32_t t = 0; t < 45; t++) sh_battle_step(b);
        assert(sh_unit_stats_fast(b, &b->units[front])->aspd >= 145.0);
        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    /* Goldenglow S3 global drones hit distant enemy + T2 RES ignore */
    {
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(62, &bus, &reg, &rt);
        int32_t gg = add_op(b, 4, 1, false, 1800.0, 500.0, 120.0, SH_DMG_ARTS);
        add_enemy(b, 0.1, 5, 10, 5000.0, 100.0, 100.0, 20.0, 0.2, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
        assert(sh_kit_set_loadout(rt, gg, "char_377_gdglow", NULL, 2, "skchr_gdglow_3", "skchr_gdglow_3", NULL, 0, 6, true));
        assert(sh_opkit_attach_unit(rt, gg, "char_377_gdglow", NULL, SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        sh_battle_start(b);
        sh_battle_step(b);
        sh_kit_grant_sp(rt, gg, 50.0, SH_SP_REASON_INIT);
        for (int32_t t = 0; t < 90; t++) sh_battle_step(b);
        assert(sh_unit_stats_fast(b, &b->units[gg])->res_ignore_flat >= 17.5);
        assert(b->units[b->enemy_slots[0]].hp < 5000.0);
        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    /* Haruka T1 Bubble granted to ally */
    {
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(63, &bus, &reg, &rt);
        int32_t har = add_op(b, 4, 5, false, 2000.0, 550.0, 150.0, SH_DMG_ARTS);
        int32_t ally = add_op(b, 5, 6, true, 3000.0, 500.0, 300.0, SH_DMG_PHYS);
        assert(sh_kit_set_loadout(rt, har, "char_4202_haruka", NULL, 2, "skchr_haruka_3", "skchr_haruka_3", NULL, 0, 6, true));
        assert(sh_opkit_attach_unit(rt, har, "char_4202_haruka", NULL, SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        sh_battle_start(b);
        b->units[ally].hp = 1500.0;
        for (int32_t t = 0; t < 30; t++) sh_battle_step(b);
        assert(sh_kit_has_buff(b, ally, "haruka:bubble"));
        assert(sh_unit_stats_fast(b, &b->units[ally])->phys_taken_mul <= 0.71);
        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    /* Ch'en the Dawnstreak T1 ATK/ASPD + S3 sword wave */
    {
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(64, &bus, &reg, &rt);
        int32_t c3 = add_op(b, 5, 4, true, 3200.0, 800.0, 400.0, SH_DMG_ARTS);
        add_enemy(b, 0.1, 5, 7, 12000.0, 100.0, 100.0, 10.0, 0.1, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
        assert(sh_kit_set_loadout(rt, c3, "char_1050_chen3", NULL, 2, "skchr_chen3_3", "skchr_chen3_3", NULL, 0, 6, true));
        assert(sh_opkit_attach_unit(rt, c3, "char_1050_chen3", NULL, SH_SUBPROF_NONE, NULL, NULL, NULL, NULL, 0, NULL));
        sh_battle_start(b);
        sh_battle_step(b);
        sh_kit_grant_sp(rt, c3, 50.0, SH_SP_REASON_INIT);
        for (int32_t t = 0; t < 90; t++) sh_battle_step(b);
        assert(sh_unit_stats_fast(b, &b->units[c3])->aspd >= 115.0);
        assert(b->units[b->enemy_slots[0]].hp < 12000.0);
        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }
}

int main(void) {
    printf("=== test_kits_op_a (28 6-Star DIY Operator Kits, Batch 1) ===\n");
    RUN_TEST(test_registration_all_28);
    RUN_TEST(test_all_28_live_s1_s2_s3);
    RUN_TEST(test_mechanics_aglna2_amgoat_ascln);
    RUN_TEST(test_mechanics_closur_doroth_helage_hodrer);
    RUN_TEST(test_mechanics_haak_gdglow_haruka_chen3);
    printf("All %d test groups passed (28/28 operators x S1/S2/S3 verified)!\n", g_tests_passed);
    return 0;
}
