/* test/c/test_kits_tier3_4.c — Comprehensive Verification Suite for All 47 Tier 3 & Tier 4 Operator Kits */

#include "stronghold/sh_kits_shared.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void sh_opkits_register_tier3_4(ShOpKitRegistry *reg);

static int g_passed = 0;

#define RUN_TEST(fn) do { \
    fn(); \
    g_passed++; \
    printf("  [PASS] %s\n", #fn); \
} while (0)

typedef struct KitTestMeta {
    const char *chess_id;
    const char *char_id;
    const char *default_skill_id;
    bool ground;
    ShDmgType dmg_type;
    bool is_heal;
    ShSubProf subprof;
} KitTestMeta;

static const KitTestMeta k_all_47[47] = {
    /* Tier 3 (21) */
    { "chess_char_3_01_a", "char_103_angel",   "skchr_angel_3",  false, SH_DMG_PHYS, false, SH_SUBPROF_NONE },
    { "chess_char_3_02_a", "char_294_ayer",    "skchr_ayer_2",   true,  SH_DMG_PHYS, false, SH_SUBPROF_NONE },
    { "chess_char_3_03_a", "char_308_swire",   "skchr_swire_2",  true,  SH_DMG_PHYS, false, SH_SUBPROF_NONE },
    { "chess_char_3_04_a", "char_1033_swire2", "skchr_swire2_2", true,  SH_DMG_PHYS, false, SH_SUBPROF_MERCHANT },
    { "chess_char_3_05_a", "char_263_skadi",   "skchr_skadi_3",  true,  SH_DMG_PHYS, false, SH_SUBPROF_NONE },
    { "chess_char_3_06_a", "char_4148_philae", "skchr_philae_2", true,  SH_DMG_PHYS, false, SH_SUBPROF_NONE },
    { "chess_char_3_07_a", "char_4036_forcer", "skchr_forcer_2", true,  SH_DMG_PHYS, false, SH_SUBPROF_PUSHER },
    { "chess_char_3_08_a", "char_388_mint",    "skchr_mint_2",   false, SH_DMG_ARTS, false, SH_SUBPROF_NONE },
    { "chess_char_3_09_a", "char_4079_haini",  "skchr_haini_2",  false, SH_DMG_ARTS, false, SH_SUBPROF_NONE },
    { "chess_char_3_10_a", "char_440_pinecn",  "skchr_pinecn_2", false, SH_DMG_PHYS, false, SH_SUBPROF_NONE },
    { "chess_char_3_11_a", "char_4211_snhunt", "skchr_snhunt_2", false, SH_DMG_PHYS, false, SH_SUBPROF_NONE },
    { "chess_char_3_12_a", "char_423_blemsh",  "skchr_blemsh_3", true,  SH_DMG_PHYS, false, SH_SUBPROF_NONE },
    { "chess_char_3_13_a", "char_4054_malist", "skchr_malist_2", false, SH_DMG_ARTS, false, SH_SUBPROF_DRONE },
    { "chess_char_3_14_a", "char_174_slbell",  "skchr_slbell_2", false, SH_DMG_ARTS, false, SH_SUBPROF_NONE },
    { "chess_char_3_15_a", "char_254_vodfox",  "skchr_vodfox_2", false, SH_DMG_ARTS, false, SH_SUBPROF_NONE },
    { "chess_char_3_16_a", "char_150_snakek",  "skchr_snakek_2", true,  SH_DMG_PHYS, false, SH_SUBPROF_NONE },
    { "chess_char_3_17_a", "char_126_shotst",  "skchr_shotst_2", false, SH_DMG_PHYS, false, SH_SUBPROF_NONE },
    { "chess_char_3_18_a", "char_4026_vulpis", "skchr_vulpis_3", true,  SH_DMG_PHYS, false, SH_SUBPROF_NONE },
    { "chess_char_3_19_a", "char_427_vigil",   "skchr_vigil_3",  false, SH_DMG_PHYS, false, SH_SUBPROF_NONE },
    { "chess_char_3_20_a", "char_4013_kjera",  "skchr_kjera_2",  false, SH_DMG_ARTS, false, SH_SUBPROF_DRONE },
    { "chess_char_3_21_a", "char_332_archet",  "skchr_archet_3", false, SH_DMG_PHYS, false, SH_SUBPROF_NONE },

    /* Tier 4 (26) */
    { "chess_char_4_01_a", "char_4194_rmixer", "skchr_rmixer_3", true,  SH_DMG_PHYS, false, SH_SUBPROF_NONE },
    { "chess_char_4_02_a", "char_213_mostma",  "skchr_mostma_3", false, SH_DMG_ARTS, false, SH_SUBPROF_NONE },
    { "chess_char_4_03_a", "char_4013_kjera",  "skchr_kjera_2",  false, SH_DMG_ARTS, false, SH_SUBPROF_DRONE },
    { "chess_char_4_04_a", "char_4087_ines",   "skchr_ines_2",   true,  SH_DMG_PHYS, false, SH_SUBPROF_NONE },
    { "chess_char_4_05_a", "char_344_beewax",  "skchr_beewax_2", false, SH_DMG_ARTS, false, SH_SUBPROF_NONE },
    { "chess_char_4_06_a", "char_1021_kroos2", "skchr_kroos2_2", false, SH_DMG_PHYS, false, SH_SUBPROF_NONE },
    { "chess_char_4_07_a", "char_222_bpipe",   "skchr_bpipe_2",  true,  SH_DMG_PHYS, false, SH_SUBPROF_NONE },
    { "chess_char_4_08_a", "char_4163_rosesa", "skchr_rosesa_2", false, SH_DMG_HEAL, true,  SH_SUBPROF_MEDIC },
    { "chess_char_4_09_a", "char_437_mizuki",  "skchr_mizuki_2", true,  SH_DMG_PHYS, false, SH_SUBPROF_NONE },
    { "chess_char_4_10_a", "char_446_aroma",   "skchr_aroma_2",  false, SH_DMG_ARTS, false, SH_SUBPROF_NONE },
    { "chess_char_4_11_a", "char_4162_cathy",  "skchr_cathy_2",  true,  SH_DMG_PHYS, false, SH_SUBPROF_NONE },
    { "chess_char_4_12_a", "char_474_glady",   "skchr_glady_3",  true,  SH_DMG_PHYS, false, SH_SUBPROF_HOOKMASTER },
    { "chess_char_4_13_a", "char_206_gnosis",  "skchr_gnosis_2", false, SH_DMG_ARTS, false, SH_SUBPROF_NONE },
    { "chess_char_4_14_a", "char_373_lionhd",  "skchr_lionhd_2", false, SH_DMG_ARTS, false, SH_SUBPROF_NONE },
    { "chess_char_4_15_a", "char_4196_reckpr", "skchr_reckpr_2", false, SH_DMG_HEAL, true,  SH_SUBPROF_MEDIC },
    { "chess_char_4_16_a", "char_1028_texas2", "skchr_texas2_3", true,  SH_DMG_PHYS, false, SH_SUBPROF_NONE },
    { "chess_char_4_17_a", "char_136_hsguma",  "skchr_hsguma_2", true,  SH_DMG_PHYS, false, SH_SUBPROF_NONE },
    { "chess_char_4_18_a", "char_311_mudrok",  "skchr_mudrok_2", true,  SH_DMG_PHYS, false, SH_SUBPROF_NONE },
    { "chess_char_4_19_a", "char_420_flamtl",  "skchr_flamtl_3", true,  SH_DMG_PHYS, false, SH_SUBPROF_NONE },
    { "chess_char_4_20_a", "char_430_fartth",  "skchr_fartth_3", false, SH_DMG_PHYS, false, SH_SUBPROF_NONE },
    { "chess_char_4_21_a", "char_128_plosis",  "skchr_plosis_2", false, SH_DMG_HEAL, true,  SH_SUBPROF_MEDIC },
    { "chess_char_4_22_a", "char_172_svrash",  "skchr_svrash_3", true,  SH_DMG_PHYS, false, SH_SUBPROF_NONE },
    { "chess_char_4_23_a", "char_1026_gvial2", "skchr_gvial2_3", true,  SH_DMG_PHYS, false, SH_SUBPROF_NONE },
    { "chess_char_4_24_a", "char_426_billro",  "skchr_billro_2", false, SH_DMG_ARTS, false, SH_SUBPROF_NONE },
    { "chess_char_4_25_a", "char_4134_cetsyr", "skchr_cetsyr_3", false, SH_DMG_HEAL, false, SH_SUBPROF_BARD },
    { "chess_char_4_26_a", "char_171_bldsk",   "skchr_bldsk_1",  false, SH_DMG_HEAL, true,  SH_SUBPROF_MEDIC },
};

static ShBattle *make_battle(uint32_t seed, ShHookBus *bus, ShOpKitRegistry *reg, ShKitRuntime **out_rt) {
    ShBattleConfig cfg;
    sh_battle_config_default(&cfg);
    cfg.seed = seed;
    cfg.rect.r0 = 0; cfg.rect.r1 = 10;
    cfg.rect.c0 = 0; cfg.rect.c1 = 12;
    cfg.time_limit = 120.0;
    cfg.auto_finish = false;
    cfg.dp_init = 40.0;
    cfg.dp_per_sec = 1.0;
    cfg.start_op_cooldown = 0.0;

    ShBattle *b = sh_battle_create(&cfg);
    assert(b != NULL);
    ShGrid *g = sh_battle_grid_mut(b);
    for (int32_t r = 0; r <= 10; r++) {
        for (int32_t c = 0; c <= 12; c++) {
            ShTile t;
            memset(&t, 0, sizeof(t));
            t.height = (r == 4 || r == 6) ? SH_HEIGHT_HIGH : SH_HEIGHT_LOW;
            t.build = (r == 4 || r == 6) ? SH_BUILD_RANGED : SH_BUILD_ALL;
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
                      double hp, double atk, double def, ShDmgType dtype, bool is_heal) {
    ShUnitBase base;
    memset(&base, 0, sizeof(base));
    base.max_hp = hp;
    base.atk = atk;
    base.def = def;
    base.res = 10.0;
    base.aspd = 100.0;
    base.bat = 1.0;
    base.block_cnt = ground ? 2.0 : 0.0;
    base.sp_recovery = 1.0;
    base.respawn_time = 40.0;
    base.cost = 14.0;

    ShAttackProfile prof;
    memset(&prof, 0, sizeof(prof));
    prof.dmg_type = (uint8_t)dtype;
    prof.ranged = !ground;
    prof.can_hit_fly = true;
    prof.is_heal = is_heal;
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
    sp.route.legs[0].r = 5;
    sp.route.legs[0].c = 12;
    sh_battle_add_spawn(b, &sp);
}

static void verify_battle_finite(const ShBattle *b) {
    assert(isfinite(b->time));
    assert(isfinite(b->players[0].dp));
    for (int32_t i = 0; i < b->unit_count; i++) {
        const ShUnit *u = &b->units[i];
        assert(isfinite(u->x) && isfinite(u->y));
        assert(isfinite(u->hp));
        assert(isfinite(u->s.atk) && isfinite(u->s.def) && isfinite(u->s.max_hp));
        assert(isfinite(u->s.interval));
    }
}

/* =========================================================================
 * Test 1: Registration of all 47 Tier 3 & Tier 4 kits (both chess_id & char_id)
 * ========================================================================= */
static void test_registration_all_47(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_tier3_4(&reg);
    assert(sh_opkit_count(&reg) == 47);

    for (int32_t i = 0; i < 47; i++) {
        /* Lookup by chess_id (_a and _b normalized) */
        const ShOpKitEntry *e_chess = sh_opkit_find(&reg, NULL, k_all_47[i].chess_id);
        assert(e_chess != NULL);
        assert(e_chess->fn != NULL);
        assert(strcmp(e_chess->char_id, k_all_47[i].char_id) == 0);

        /* Lookup by char_id */
        const ShOpKitEntry *e_char = sh_opkit_find(&reg, k_all_47[i].char_id, NULL);
        assert(e_char != NULL);
        assert(e_char->fn != NULL);
        assert(strcmp(e_char->char_id, k_all_47[i].char_id) == 0);

        /* Lookup with both */
        const ShOpKitEntry *e_both = sh_opkit_find(&reg, k_all_47[i].char_id, k_all_47[i].chess_id);
        assert(e_both != NULL && e_both->fn != NULL);
    }
}

/* =========================================================================
 * Test 2: Live 180-tick stress test of EVERY SINGLE ONE of the 47 kits
 * ========================================================================= */
static void test_live_180_ticks_all_47(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_tier3_4(&reg);

    for (int32_t i = 0; i < 47; i++) {
        const KitTestMeta *m = &k_all_47[i];
        ShHookBus bus;
        ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(2000u + (uint32_t)i, &bus, &reg, &rt);

        int32_t op_r = m->ground ? 5 : 4;
        int32_t op_c = 5;
        int32_t u_slot = add_op(b, op_r, op_c, m->ground, 2600.0, 620.0, 350.0, m->dmg_type, m->is_heal);
        int32_t ally_slot = add_op(b, 5, 6, true, 3000.0, 450.0, 400.0, SH_DMG_PHYS, false);
        assert(u_slot >= 0 && ally_slot >= 0);

        add_enemy(b, 0.0, 5, 7, 5000.0, 220.0, 150.0, 15.0, 0.8, 2.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
        add_enemy(b, 0.5, 5, 8, 6000.0, 250.0, 200.0, 20.0, 0.7, 3.0, SH_MOTION_GROUND, SH_RANK_ELITE);
        add_enemy(b, 1.0, 5, 6, 3500.0, 180.0, 100.0, 10.0, 0.9, 1.0, SH_MOTION_FLY, SH_RANK_NORMAL);

        sh_battle_start(b);

        /* Injure partner ally so healers/low-HP triggers exercise */
        b->units[ally_slot].hp = 1200.0;

        /* Attach the kit using chess_id + char_id (low SP cost so skill triggers within 180 ticks) */
        ShBlackboard sbb;
        sh_bb_init(&sbb);
        sh_bb_set(&sbb, "sp_cost", 6.0);
        sh_bb_set(&sbb, "init_sp", 5.0);
        sh_bb_set(&sbb, "duration", 4.0);

        assert(sh_opkit_attach_unit(rt, u_slot, m->char_id, m->chess_id, m->subprof,
                                    &sbb, NULL, NULL, NULL, 0, NULL));
        assert(!sh_kit_state(rt, u_slot)->using_generic);

        for (int32_t t = 0; t < 180; t++) {
            sh_battle_step(b);
            verify_battle_finite(b);
        }

        sh_opkit_detach_unit(rt, u_slot);
        sh_kit_runtime_destroy(rt);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }
}

/* =========================================================================
 * Test 3: Representative Tier 3 Mechanics
 * ========================================================================= */
static void test_tier3_mechanics(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_tier3_4(&reg);

    /* 3_01 Exusiai: T0 ASPD + T1 Angel's Blessing on self & partner ally */
    {
        ShHookBus bus; ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(3001u, &bus, &reg, &rt);
        int32_t exu = add_op(b, 4, 5, false, 1600.0, 600.0, 150.0, SH_DMG_PHYS, false);
        int32_t ally = add_op(b, 5, 5, true, 2000.0, 500.0, 300.0, SH_DMG_PHYS, false);
        sh_battle_start(b);
        assert(sh_opkit_attach_unit(rt, exu, "char_103_angel", "chess_char_3_01_a", SH_SUBPROF_NONE,
                                    NULL, NULL, NULL, NULL, 0, NULL));
        assert(sh_kit_has_buff(b, exu, "talent:angel_mag"));
        assert(sh_kit_has_buff(b, exu, "talent:angel_bless"));
        assert(sh_kit_has_buff(b, ally, "talent:angel_bless_ally"));
        const ShUnitStats *es = sh_unit_stats(b, &b->units[exu]);
        assert(es->aspd >= 111.9);
        sh_kit_runtime_destroy(rt); sh_hooks_destroy(&bus); sh_battle_destroy(b);
    }

    /* 3_04 Swire2: fatal DP-paid revive + champagne bomb spawn */
    {
        ShHookBus bus; ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(3004u, &bus, &reg, &rt);
        int32_t sw = add_op(b, 5, 5, true, 2200.0, 650.0, 300.0, SH_DMG_PHYS, false);
        add_enemy(b, 0.0, 5, 6, 4000.0, 100.0, 100.0, 0.0, 0.5, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
        sh_battle_start(b);
        assert(sh_opkit_attach_unit(rt, sw, "char_1033_swire2", "chess_char_3_04_a", SH_SUBPROF_MERCHANT,
                                    NULL, NULL, NULL, NULL, 0, NULL));
        double dp_before = b->players[0].dp;
        ShHookCtx fc;
        sh_hook_ctx_init(&fc);
        fc.unit_slot = sw;
        sh_hooks_emit(&bus, b, SH_HOOK_FATAL, &fc);
        assert(fc.prevented);
        assert(b->players[0].dp < dp_before);
        for (int32_t t = 0; t < 100; t++) sh_battle_step(b);
        verify_battle_finite(b);
        sh_kit_runtime_destroy(rt); sh_hooks_destroy(&bus); sh_battle_destroy(b);
    }

    /* 3_05 Skadi: Abyssal Hunter buff + DRE-Y fatal revive */
    {
        ShHookBus bus; ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(3005u, &bus, &reg, &rt);
        int32_t sk = add_op(b, 5, 5, true, 3500.0, 900.0, 300.0, SH_DMG_PHYS, false);
        sh_battle_start(b);
        ShBlackboard trbb;
        sh_bb_init(&trbb);
        sh_bb_set(&trbb, "value", 0.6);
        sh_bb_set(&trbb, "hp_ratio", 1.0);
        sh_bb_set(&trbb, "attack_speed", 30.0);
        assert(sh_opkit_attach_unit(rt, sk, "char_263_skadi", "chess_char_3_05_a", SH_SUBPROF_NONE,
                                    NULL, &trbb, NULL, NULL, 0, NULL));
        assert(sh_kit_has_buff(b, sk, "talent:skadi_predator"));
        ShHookCtx fc;
        sh_hook_ctx_init(&fc);
        fc.unit_slot = sk;
        sh_hooks_emit(&bus, b, SH_HOOK_FATAL, &fc);
        assert(fc.prevented);
        assert(sh_kit_has_buff(b, sk, "trait:skadi_tide"));
        sh_kit_runtime_destroy(rt); sh_hooks_destroy(&bus); sh_battle_destroy(b);
    }

    /* 3_19 Vigil: Wolf pack spawn + S3 gradual DP generation */
    {
        ShHookBus bus; ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(3019u, &bus, &reg, &rt);
        int32_t vg = add_op(b, 4, 5, false, 1800.0, 550.0, 150.0, SH_DMG_PHYS, false);
        add_enemy(b, 0.0, 5, 6, 8000.0, 100.0, 100.0, 0.0, 0.4, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
        sh_battle_start(b);
        ShBlackboard sbb;
        sh_bb_init(&sbb);
        sh_bb_set(&sbb, "sp_cost", 5.0);
        sh_bb_set(&sbb, "init_sp", 5.0);
        sh_bb_set(&sbb, "duration", 6.0);
        sh_bb_set(&sbb, "value", 10.0);
        assert(sh_opkit_attach_unit(rt, vg, "char_427_vigil", "chess_char_3_19_a", SH_SUBPROF_NONE,
                                    &sbb, NULL, NULL, NULL, 0, NULL));
        assert(sh_kit_count_tokens(rt, vg, SH_TOK_VIGIL_WOLF) >= 1);
        for (int32_t t = 0; t < 120; t++) sh_battle_step(b);
        assert(b->players[0].dp > 45.0);
        sh_kit_runtime_destroy(rt); sh_hooks_destroy(&bus); sh_battle_destroy(b);
    }
}

/* =========================================================================
 * Test 4: Representative Tier 4 Mechanics
 * ========================================================================= */
static void test_tier4_mechanics(void) {
    ShOpKitRegistry reg;
    sh_opkit_registry_init(&reg);
    sh_opkits_register_tier3_4(&reg);

    /* 4_02 Mostima: Caster SP aura + slow aura */
    {
        ShHookBus bus; ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(4002u, &bus, &reg, &rt);
        int32_t ms = add_op(b, 4, 5, false, 1800.0, 800.0, 150.0, SH_DMG_ARTS, false);
        int32_t caster2 = add_op(b, 4, 6, false, 1800.0, 700.0, 150.0, SH_DMG_ARTS, false);
        add_enemy(b, 0.0, 5, 6, 8000.0, 100.0, 100.0, 0.0, 0.5, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
        sh_battle_start(b);
        assert(sh_opkit_attach_unit(rt, ms, "char_213_mostma", "chess_char_4_02_a", SH_SUBPROF_NONE,
                                    NULL, NULL, NULL, NULL, 0, NULL));
        for (int32_t t = 0; t < 30; t++) sh_battle_step(b);
        const ShUnitStats *cs = sh_unit_stats(b, &b->units[caster2]);
        assert(cs->sp_recovery > 1.3);
        sh_kit_runtime_destroy(rt); sh_hooks_destroy(&bus); sh_battle_destroy(b);
    }

    /* 4_13 Gnosis: S2 charged double-cold freeze + T0 fragile */
    {
        ShHookBus bus; ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(4013u, &bus, &reg, &rt);
        int32_t gn = add_op(b, 4, 5, false, 1800.0, 550.0, 150.0, SH_DMG_ARTS, false);
        add_enemy(b, 0.0, 5, 6, 8000.0, 100.0, 100.0, 0.0, 0.4, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
        sh_battle_start(b);
        ShBlackboard sbb;
        sh_bb_init(&sbb);
        sh_bb_set(&sbb, "sp_cost", 4.0);
        sh_bb_set(&sbb, "init_sp", 0.0);
        assert(sh_opkit_attach_unit(rt, gn, "char_206_gnosis", "chess_char_4_13_a", SH_SUBPROF_NONE,
                                    &sbb, NULL, NULL, NULL, 0, NULL));
        /* Step a bit so enemy spawns and Gnosis attacks/casts */
        for (int32_t t = 0; t < 160; t++) sh_battle_step(b);
        assert(b->units[gn].stat_dmg > 0.0);
        sh_kit_runtime_destroy(rt); sh_hooks_destroy(&bus); sh_battle_destroy(b);
    }

    /* 4_16 Texas2: deploy passive burst + swordplay + sword rain */
    {
        ShHookBus bus; ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(4016u, &bus, &reg, &rt);
        int32_t tx = add_op(b, 5, 5, true, 1800.0, 700.0, 300.0, SH_DMG_PHYS, false);
        add_enemy(b, 0.0, 5, 6, 4000.0, 100.0, 100.0, 0.0, 0.2, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
        sh_battle_start(b);
        sh_battle_step(b); /* spawn enemy */
        assert(sh_opkit_attach_unit(rt, tx, "char_1028_texas2", "chess_char_4_16_a", SH_SUBPROF_NONE,
                                    NULL, NULL, NULL, NULL, 0, NULL));
        assert(sh_kit_skill_active(rt, tx));
        assert(sh_kit_has_buff(b, tx, "texas2:swordplay"));
        for (int32_t t = 0; t < 120; t++) sh_battle_step(b);
        assert(b->units[tx].stat_dmg > 0.0);
        sh_kit_runtime_destroy(rt); sh_hooks_destroy(&bus); sh_battle_destroy(b);
    }

    /* 4_18 Mudrock: barrier layers & self-heal on break */
    {
        ShHookBus bus; ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(4018u, &bus, &reg, &rt);
        int32_t md = add_op(b, 5, 5, true, 4000.0, 850.0, 600.0, SH_DMG_PHYS, false);
        sh_battle_start(b);
        assert(sh_opkit_attach_unit(rt, md, "char_311_mudrok", "chess_char_4_18_a", SH_SUBPROF_NONE,
                                    NULL, NULL, NULL, NULL, 0, NULL));
        assert(sh_kit_has_buff(b, md, "mudrok:layers"));
        b->units[md].hp = 2000.0;
        sh_kit_remove_buff_tag(b, md, "mudrok:layers");
        sh_battle_step(b);
        assert(b->units[md].hp > 2500.0);
        sh_kit_runtime_destroy(rt); sh_hooks_destroy(&bus); sh_battle_destroy(b);
    }

    /* 4_22 SilverAsh: team redeploy buff + S3 Truesilver Slash */
    {
        ShHookBus bus; ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(4022u, &bus, &reg, &rt);
        int32_t sa = add_op(b, 5, 5, true, 2500.0, 750.0, 400.0, SH_DMG_PHYS, false);
        int32_t ally = add_op(b, 5, 6, true, 2000.0, 500.0, 300.0, SH_DMG_PHYS, false);
        add_enemy(b, 0.0, 5, 7, 8000.0, 100.0, 100.0, 0.0, 0.4, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
        sh_battle_start(b);
        ShBlackboard sbb;
        sh_bb_init(&sbb);
        sh_bb_set(&sbb, "sp_cost", 5.0);
        sh_bb_set(&sbb, "init_sp", 5.0);
        sh_bb_set(&sbb, "duration", 10.0);
        assert(sh_opkit_attach_unit(rt, sa, "char_172_svrash", "chess_char_4_22_a", SH_SUBPROF_NONE,
                                    &sbb, NULL, NULL, NULL, 0, NULL));
        assert(sh_kit_has_buff(b, ally, "svrash:leader"));
        for (int32_t t = 0; t < 30; t++) sh_battle_step(b);
        assert(sh_kit_skill_active(rt, sa));
        const ShUnitStats *sas = sh_unit_stats(b, &b->units[sa]);
        assert(sas->atk > 1400.0);
        assert(sas->def < 200.0);
        sh_kit_runtime_destroy(rt); sh_hooks_destroy(&bus); sh_battle_destroy(b);
    }

    /* 4_25 Civilight Eterna: bard regen + motes + S3 HP redistribution */
    {
        ShHookBus bus; ShKitRuntime *rt = NULL;
        ShBattle *b = make_battle(4025u, &bus, &reg, &rt);
        int32_t ce = add_op(b, 4, 5, false, 2000.0, 400.0, 200.0, SH_DMG_HEAL, false);
        int32_t a1 = add_op(b, 5, 5, true, 2000.0, 500.0, 300.0, SH_DMG_PHYS, false);
        add_enemy(b, 0.0, 5, 6, 8000.0, 10.0, 100.0, 0.0, 0.2, 1.0, SH_MOTION_GROUND, SH_RANK_NORMAL);
        sh_battle_start(b);
        b->units[a1].hp = 400.0;
        ShBlackboard sbb;
        sh_bb_init(&sbb);
        sh_bb_set(&sbb, "sp_cost", 4.0);
        sh_bb_set(&sbb, "init_sp", 4.0);
        sh_bb_set(&sbb, "duration", 8.0);
        assert(sh_opkit_attach_unit(rt, ce, "char_4134_cetsyr", "chess_char_4_25_a", SH_SUBPROF_BARD,
                                    &sbb, NULL, NULL, NULL, 0, NULL));
        for (int32_t t = 0; t < 90; t++) sh_battle_step(b);
        assert(sh_kit_has_buff(b, a1, "cetsyr:mote"));
        assert(b->units[a1].hp > 900.0);
        sh_kit_runtime_destroy(rt); sh_hooks_destroy(&bus); sh_battle_destroy(b);
    }
}

int main(void) {
    printf("=== Tier 3 & Tier 4 Operator Kits Test Suite (47 Operators) ===\n");
    RUN_TEST(test_registration_all_47);
    RUN_TEST(test_live_180_ticks_all_47);
    RUN_TEST(test_tier3_mechanics);
    RUN_TEST(test_tier4_mechanics);
    printf("All %d test suites passed (47/47 Tier 3 & Tier 4 kits verified).\n", g_passed);
    return 0;
}
