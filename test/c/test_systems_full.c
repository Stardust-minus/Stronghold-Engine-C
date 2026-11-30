/* test/c/test_systems_full.c — Comprehensive Unit & Live ShBattle Test Suite for
 * Complete 1:1 Pure-C23 Combat Bonds, Items, Garrisons & Bands Systems. */

#include "stronghold/sh_combat_systems_full.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_tests_passed = 0;
static int g_assertions = 0;

#define CHECK(cond) do { \
    g_assertions++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        abort(); \
    } \
} while (0)

#define APPROX(a, b, eps) (fabs((a) - (b)) <= (eps))
#define RUN_TEST(fn) do { fn(); g_tests_passed++; } while (0)

static const char *TEST_ROWS[SH_ROWS] = {
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXErrrrrrrSXXXXXXXXXX",
    "XXrrrrrrrrSXXXXXXXXXX",
    "XXrrrrrrrrSXXXXXXXXXX",
    "XXrrrrrrrrSXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
};

static ShBattle *make_battle(ShHookBus *bus, uint32_t seed) {
    ShBattleConfig cfg;
    sh_battle_config_default(&cfg);
    cfg.seed = seed;
    cfg.time_limit = 180.0;
    cfg.auto_finish = false;
    ShBattle *b = sh_battle_create(&cfg);
    CHECK(b != NULL);
    sh_grid_load_default_rows(sh_battle_grid_mut(b), TEST_ROWS, SH_ROWS);
    sh_grid_finalize_tiles(sh_battle_grid_mut(b));
    CHECK(sh_battle_add_player(b, 0, 0, false, false) == 0);
    if (bus) {
        sh_hooks_init(bus);
        sh_battle_attach_hooks(b, bus);
    }
    return b;
}

static int32_t add_ally(ShBattle *b, int32_t r, int32_t c, ShDir dir,
                        double hp, double atk, double def, double res,
                        bool ground, bool with_skill, double init_sp) {
    ShUnitBase ub = {
        .max_hp = hp, .atk = atk, .def = def, .res = res,
        .aspd = 100.0, .bat = 1.0, .block_cnt = ground ? 2.0 : 1.0,
        .sp_recovery = 1.0, .cost = 10.0, .respawn_time = 20.0
    };
    ShAttackProfile prof = {
        .dmg_type = SH_DMG_PHYS, .max_targets = 1, .multi_hit = 1,
        .dmg_mul = 1.0, .splash_mul = 1.0, .elem_id = -1
    };
    ShSkill sk;
    memset(&sk, 0, sizeof(sk));
    sk.dmg_type_override = -1;
    if (with_skill) {
        sk.enabled = true;
        sk.auto_cast = false;
        sk.sp_type = 0;
        sk.sp_cost = 40.0;
        sk.init_sp = init_sp;
        sk.duration = 10.0;
    }
    int32_t range_rc[] = { 0, 0, 0, 1, 0, 2, 0, 3, -1, 1, 1, 1 };
    int32_t slot = sh_battle_add_ally(b, 0, SH_KIND_OP, r, c, dir, ground, &ub, &prof,
                                      with_skill ? &sk : NULL, range_rc, 6);
    CHECK(slot >= 0);
    return slot;
}

static int32_t spawn_enemy_at(ShBattle *b, double x, double y,
                              double hp, double atk, double def, double res,
                              ShMotion motion) {
    ShSpawnEntry sp;
    memset(&sp, 0, sizeof(sp));
    sp.time = b->time;
    sp.player_idx = 0;
    sp.def_id = 1;
    sp.x = x;
    sp.y = y;
    sp.motion = (uint8_t)motion;
    sp.precounted = true;
    sp.block_weight = 1;
    sp.lpr = 1;
    sp.base = (ShUnitBase){
        .max_hp = hp, .atk = atk, .def = def, .res = res,
        .aspd = 100.0, .bat = 1.5, .move_speed = 0.0, .mass_level = 1.0
    };
    sp.profile = (ShAttackProfile){
        .dmg_type = SH_DMG_PHYS, .max_targets = 1, .multi_hit = 1,
        .dmg_mul = 1.0, .splash_mul = 1.0, .elem_id = -1
    };
    sp.route.allow_diagonal = true;
    sp.route.leg_count = 1;
    sp.route.legs[0] = (ShRouteLeg){ .type = SH_LEG_WAIT, .r = (int16_t)y, .c = (int16_t)x, .wait_time = 999.0 };
    sh_battle_add_spawn(b, &sp);
    if (!b->started) sh_battle_start(b);
    int32_t before = b->enemy_count;
    sh_battle_step(b);
    CHECK(b->enemy_count > before);
    int32_t slot = b->enemy_slots[b->enemy_count - 1];
    b->units[slot].x = x;
    b->units[slot].y = y;
    b->units[slot].tile_r = (int16_t)y;
    b->units[slot].tile_c = (int16_t)x;
    return slot;
}

static void emit_simple(ShHookBus *bus, ShBattle *b, ShHookEvent ev,
                        int32_t src, int32_t dst, double amount, ShDmgType dt, void *ud) {
    ShHookCtx c;
    sh_hook_ctx_init(&c);
    c.source_slot = src;
    c.target_slot = dst;
    c.unit_slot = src >= 0 ? src : dst;
    c.credit_slot = src;
    c.amount = amount;
    c.dmg_type = dt;
    c.user_data = ud;
    sh_hooks_emit(bus, b, ev, &c);
}

static ShCombatSystemsSpec *alloc_spec(void) {
    ShCombatSystemsSpec *s = (ShCombatSystemsSpec *)calloc(1, sizeof(*s));
    CHECK(s != NULL);
    sh_combat_systems_spec_init(s);
    return s;
}

/* =========================================================================
 * TEST 1: Registry Counts & SP_DATA_DIR Full Data Audit
 * ========================================================================= */

static void test_registries_and_data_audit(void) {
    CHECK(sh_bonds_full_registered_count() == 27);
    CHECK(sh_items_full_registered_count() >= 110);
    CHECK(sh_items_full_effect_handler_count() >= 55);
    CHECK(sh_garrisons_full_registered_count() == 34);
    CHECK(sh_bands_full_registered_count() == 40);

    /* Spot-check key names */
    CHECK(sh_bonds_full_id_from_name("yanShip") == SH_FBOND_YAN);
    CHECK(sh_bonds_full_id_from_name("egirShip") == SH_FBOND_EGIR);
    CHECK(sh_bonds_full_id_from_name("aegirShip") == SH_FBOND_EGIR);
    CHECK(sh_bonds_full_id_from_name("lethaniaShip") == SH_FBOND_LETHANIA);
    CHECK(sh_items_full_has_handler("chess_item_6_05_e_a"));
    CHECK(sh_items_full_has_handler("chess_item_6_05_e_b"));
    CHECK(sh_items_full_has_handler("chess_item_4_12_e_a"));
    CHECK(sh_items_full_has_handler("eff_acarm155"));
    CHECK(sh_garrisons_full_has_handler("act1autochess_gar_eff_chaos"));
    CHECK(sh_garrisons_full_has_handler("act3autochess_gar_effect_ursusexbondcnt"));
    CHECK(sh_bands_full_has_handler("band_amiya"));
    CHECK(sh_bands_full_has_handler("band_amedic"));
    CHECK(sh_bands_full_has_combat_trigger("band_ermengard"));
    CHECK(!sh_bands_full_has_combat_trigger("band_sarkazb"));

    const char *data_dir = getenv("SP_DATA_DIR");
    if (data_dir && *data_dir) {
        ShDataStore *ds = sh_data_load_dir(data_dir);
        CHECK(ds != NULL);

        /* Audit ALL bonds in data/bonds.json */
        CHECK(ds->bond_count == 23);
        for (int32_t i = 0; i < ds->bond_count; i++) {
            CHECK(sh_bonds_full_id_from_name(ds->bonds[i].bond_id) >= 0);
        }

        /* Audit ALL 40 bands in data/bands.json */
        CHECK(ds->band_count == 40);
        int32_t band_combat = 0;
        for (int32_t i = 0; i < ds->band_count; i++) {
            CHECK(sh_bands_full_has_handler(ds->bands[i].band_id));
            if (sh_bands_full_has_combat_trigger(ds->bands[i].band_id)) band_combat++;
        }
        CHECK(band_combat == 12);

        /* Audit ALL items in data/items.json: all 84 combat+emblem items covered */
        CHECK(ds->item_count == 115);
        int32_t items_covered = 0;
        for (int32_t i = 0; i < ds->item_count; i++) {
            if (sh_items_full_has_handler(ds->items[i].id)) items_covered++;
        }
        CHECK(items_covered == 84);

        /* Audit ALL IN_BATTLE garrisons in data/garrisons.json */
        int32_t gar_in_battle = 0, gar_covered = 0;
        for (int32_t i = 0; i < ds->garrison_count; i++) {
            if (strcmp(ds->garrisons[i].event_type, "IN_BATTLE") == 0) {
                gar_in_battle++;
                if (sh_garrisons_full_has_handler(ds->garrisons[i].effect_key)) gar_covered++;
            }
        }
        CHECK(gar_in_battle == 121);
        CHECK(gar_covered == 121);

        sh_data_destroy(ds);
    }
}

/* =========================================================================
 * TEST 2: Core Bonds 1-4 (Yan + Harmony, Sargon + Narant Lend, Victoria, Kjerag)
 * ========================================================================= */

static void test_core_bonds_yan_sargon_victoria_kjerag(void) {
    /* --- 2a. Yan 9 + Mani (调和) --- */
    {
        ShHookBus bus;
        ShBattle *b = make_battle(&bus, 101u);
        int32_t yan_op = add_ally(b, 10, 4, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, true, false, 0.0);
        int32_t mani_op = add_ally(b, 11, 4, SH_DIR_RIGHT, 3000.0, 800.0, 200.0, 10.0, true, false, 0.0);

        ShCombatSystemsSpec *spec = alloc_spec();
        spec->players[0].bonds[SH_FBOND_YAN] = (ShPlayerBondSpec){ .active = true, .count = 9, .tier = 3, .layers = 10 };
        spec->players[0].bonds[SH_FBOND_MANI] = (ShPlayerBondSpec){ .active = true, .count = 1, .tier = 1 };
        spec->units[0] = (ShCsysUnitSpec){ .unit_slot = yan_op, .bond_mask = SH_FBOND_BIT(SH_FBOND_YAN), .tier = 3 };
        spec->units[1] = (ShCsysUnitSpec){ .unit_slot = mani_op, .bond_mask = SH_FBOND_BIT(SH_FBOND_MANI), .tier = 4 };
        spec->unit_spec_count = 2;

        ShCombatSystemsCtx *ctx = sh_combat_systems_full_attach(b, NULL, spec);
        CHECK(ctx != NULL);
        /* Both Yan & Mani get ATK +(0.23 + 0.009*10) = +0.32 */
        CHECK(APPROX(sh_unit_stats(b, &b->units[yan_op])->atk, 500.0 * 1.32, 1e-6));
        CHECK(APPROX(sh_unit_stats(b, &b->units[mani_op])->atk, 800.0 * 1.32, 1e-6));

        sh_battle_start(b);
        sh_battle_step(b);
        /* Yan 9 spawns 2 Yanyou tokens; stats sum ONLY real yan_op (not mani_op) */
        CHECK(ctx->yanyou_spawned == 2);
        CHECK(ctx->players[0].yan_summon_count == 2);
        int32_t yslot = b->unit_count - 1;
        CHECK(ctx->units[yslot].is_yanyou);
        /* Yanyou base ATK = 500 + 0.30 * (500*1.32) = 698, multiplied by 1.5 (ex9) = 1047 */
        CHECK(APPROX(sh_unit_stats(b, &b->units[yslot])->atk, (500.0 + 0.30 * 660.0) * 1.5, 1e-3));
        CHECK(APPROX(sh_unit_stats(b, &b->units[yslot])->dmg_taken_mul, 0.1, 1e-6));

        sh_combat_systems_full_detach(ctx);
        free(spec);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    /* --- 2b. Sargon 6 ATK stacks + Bond Timer View + Sargon/Narant Item Lend --- */
    {
        ShHookBus bus;
        ShBattle *b = make_battle(&bus, 102u);
        int32_t s1 = add_ally(b, 10, 4, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, true, true, 0.0);
        int32_t s2 = add_ally(b, 10, 5, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, true, false, 0.0);

        ShCombatSystemsSpec *spec = alloc_spec();
        spec->players[0].bonds[SH_FBOND_SARGON] = (ShPlayerBondSpec){ .active = true, .count = 6, .tier = 2, .layers = 10 };
        spec->units[0] = (ShCsysUnitSpec){ .unit_slot = s1, .bond_mask = SH_FBOND_BIT(SH_FBOND_SARGON), .tier = 3 };
        spec->units[1] = (ShCsysUnitSpec){ .unit_slot = s2, .bond_mask = SH_FBOND_BIT(SH_FBOND_SARGON), .tier = 3 };
        spec->unit_spec_count = 2;

        ShCombatSystemsCtx *ctx = sh_combat_systems_full_attach(b, NULL, spec);
        sh_battle_start(b);
        sh_battle_step(b);
        emit_simple(&bus, b, SH_HOOK_SKILL_START, s1, s1, 0.0, SH_DMG_PHYS, NULL);
        emit_simple(&bus, b, SH_HOOK_SKILL_START, s1, s1, 0.0, SH_DMG_PHYS, NULL);
        /* 2 independent stacks: +24 ASPD, +24% ATK */
        CHECK(APPROX(sh_unit_stats(b, &b->units[s2])->aspd, 124.0, 1e-6));
        CHECK(APPROX(sh_unit_stats(b, &b->units[s2])->atk, 500.0 * 1.24, 1e-6));
        ShBondTimerRow rows[4];
        int32_t rn = sh_bonds_full_timer_view(b, ctx, s2, rows, 4);
        CHECK(rn == 1 && strcmp(rows[0].id, "sargon") == 0 && rows[0].count == 2 && rows[0].remaining > 7.0);

        sh_combat_systems_full_detach(ctx);
        free(spec);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    /* --- 2c. Sargon 6 + band_narant lends items (tier <= 5) to N8 for 60s --- */
    {
        ShHookBus bus;
        ShBattle *b = make_battle(&bus, 103u);
        int32_t caster = add_ally(b, 10, 4, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, true, true, 0.0);
        int32_t neighbor = add_ally(b, 10, 5, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, true, false, 0.0);

        ShCombatSystemsSpec *spec = alloc_spec();
        strcpy(spec->players[0].band_id, "band_narant");
        spec->players[0].bonds[SH_FBOND_SARGON] = (ShPlayerBondSpec){ .active = true, .count = 6, .tier = 2, .layers = 5 };
        spec->units[0] = (ShCsysUnitSpec){ .unit_slot = caster, .bond_mask = SH_FBOND_BIT(SH_FBOND_SARGON), .tier = 4, .item_count = 1 };
        strcpy(spec->units[0].item_ids[0], "chess_item_1_01_e_b"); /* +25% ATK, T1 */
        spec->units[1] = (ShCsysUnitSpec){ .unit_slot = neighbor, .bond_mask = 0u, .tier = 3 };
        spec->unit_spec_count = 2;

        ShCombatSystemsCtx *ctx = sh_combat_systems_full_attach(b, NULL, spec);
        sh_battle_start(b);
        sh_battle_step(b);
        CHECK(APPROX(sh_unit_stats(b, &b->units[neighbor])->atk, 500.0, 1e-6));
        emit_simple(&bus, b, SH_HOOK_SKILL_START, caster, caster, 0.0, SH_DMG_PHYS, NULL);
        CHECK(ctx->lend_grants_created == 1);
        CHECK(sh_csys_carries_item(ctx, neighbor, "chess_item_1_01_e"));
        CHECK(APPROX(sh_unit_stats(b, &b->units[neighbor])->atk, 500.0 * 1.25, 1e-6));
        /* Advance 61s -> lent grant expires and ATK reverts */
        sh_battle_advance(b, 61 * 30);
        CHECK(!sh_csys_carries_item(ctx, neighbor, "chess_item_1_01_e"));
        CHECK(APPROX(sh_unit_stats(b, &b->units[neighbor])->atk, 500.0, 1e-6));

        sh_combat_systems_full_detach(ctx);
        free(spec);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    /* --- 2d. Victoria 6 & Kjerag 6 Cold Wind --- */
    {
        ShHookBus bus;
        ShBattle *b = make_battle(&bus, 104u);
        int32_t vic = add_ally(b, 10, 4, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, true, false, 0.0);
        int32_t kj = add_ally(b, 11, 4, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, true, false, 0.0);

        ShCombatSystemsSpec *spec = alloc_spec();
        spec->players[0].bonds[SH_FBOND_VICTORIA] = (ShPlayerBondSpec){ .active = true, .count = 6, .tier = 2, .layers = 25 };
        spec->players[0].bonds[SH_FBOND_KJERAG] = (ShPlayerBondSpec){ .active = true, .count = 6, .tier = 2, .layers = 20 };
        spec->units[0] = (ShCsysUnitSpec){ .unit_slot = vic, .bond_mask = SH_FBOND_BIT(SH_FBOND_VICTORIA), .item_count = 2 };
        strcpy(spec->units[0].item_ids[0], "chess_item_1_01_e_a"); /* normal (+0.15 item, +0.50 vic6) */
        strcpy(spec->units[0].item_ids[1], "chess_item_1_02_e_b"); /* golden (+0.80 vic6) */
        spec->units[1] = (ShCsysUnitSpec){ .unit_slot = kj, .bond_mask = SH_FBOND_BIT(SH_FBOND_KJERAG) };
        spec->unit_spec_count = 2;

        ShCombatSystemsCtx *ctx = sh_combat_systems_full_attach(b, NULL, spec);
        /* Victoria dmg mul = 1.25 + 0.008*25 = 1.45; ATK = 500 * (1 + 0.15 + 0.50 + 0.80) = 1225 */
        CHECK(APPROX(sh_unit_stats(b, &b->units[vic])->dmg_dealt_mul, 1.45, 1e-6));
        CHECK(APPROX(sh_unit_stats(b, &b->units[vic])->atk, 500.0 * 2.45, 1e-6));
        CHECK(APPROX(sh_unit_stats(b, &b->units[kj])->dmg_dealt_mul, 1.25, 1e-6));

        int32_t es = spawn_enemy_at(b, 12.0, 11.0, 5000.0, 100.0, 0.0, 0.0, SH_MOTION_GROUND);
        /* Advance 26s -> first Kjerag cold wind applies cold */
        sh_battle_advance(b, 26 * 30);
        CHECK(ctx->players[0].kjerag_gusts >= 1);
        CHECK((sh_unit_stats(b, &b->units[es])->flags & SH_FLAG_COLD) != 0u);

        /* Hit vs cold enemy scales by (1.35 + 0.01*20) / 1.25 = 1.55 / 1.25 = 1.24 */
        ShHookCtx hc;
        sh_hook_ctx_init(&hc);
        hc.source_slot = kj;
        hc.target_slot = es;
        hc.amount = 100.0;
        hc.mul = 1.0;
        sh_hooks_emit(&bus, b, SH_HOOK_HIT, &hc);
        CHECK(APPROX(hc.mul, 1.55 / 1.25, 1e-6));

        sh_combat_systems_full_detach(ctx);
        free(spec);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }
}

/* =========================================================================
 * TEST 3: Core Bonds 5-8 (Laterano, Egir Devour + Revive, Siracusa PRD, Kazimierz)
 * ========================================================================= */

static void test_core_bonds_laterano_egir_siracusa_kazimierz(void) {
    /* --- 3a. Laterano 6 ammo scaling & ammoUsed ATK ramp --- */
    {
        ShHookBus bus;
        ShBattle *b = make_battle(&bus, 201u);
        int32_t lat = add_ally(b, 10, 4, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, false, true, 0.0);
        ShSkillRuntime srt;
        sh_skill_rt_init(&srt, SH_SK_AMMO, SH_TRIG_DEFAULT, SH_SP_TIME, 20.0, 0.0, 0.0, 10, 0);
        srt.ammo_left = 10;

        ShCombatSystemsSpec *spec = alloc_spec();
        spec->players[0].bonds[SH_FBOND_LATERANO] = (ShPlayerBondSpec){ .active = true, .count = 6, .tier = 2, .layers = 20 };
        spec->units[0] = (ShCsysUnitSpec){ .unit_slot = lat, .bond_mask = SH_FBOND_BIT(SH_FBOND_LATERANO), .is_ranged = true, .skill_rt = &srt };
        spec->unit_spec_count = 1;

        ShCombatSystemsCtx *ctx = sh_combat_systems_full_attach(b, NULL, spec);
        emit_simple(&bus, b, SH_HOOK_SKILL_START, lat, lat, 0.0, SH_DMG_PHYS, NULL);
        /* floor(10 * (1 + 0.05 + 0.015*20)) = floor(13.5) = 13 */
        CHECK(srt.ammo_left == 13);
        for (int32_t i = 0; i < 5; i++) emit_simple(&bus, b, SH_HOOK_AMMO_USED, lat, lat, 0.0, SH_DMG_PHYS, NULL);
        CHECK(APPROX(sh_unit_stats(b, &b->units[lat])->atk, 500.0 * (1.0 + 5.0 * 0.04), 1e-6));

        sh_combat_systems_full_detach(ctx);
        free(spec);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    /* --- 3b. Egir 5 battleStart Devour chain + atkFinal + Revive scan --- */
    {
        ShHookBus bus;
        ShBattle *b = make_battle(&bus, 202u);
        int32_t e_left = add_ally(b, 10, 4, SH_DIR_RIGHT, 6000.0, 600.0, 300.0, 10.0, true, false, 0.0);
        int32_t e_mid  = add_ally(b, 10, 5, SH_DIR_RIGHT, 2000.0, 400.0, 100.0, 10.0, true, false, 0.0);
        int32_t food   = add_ally(b, 10, 6, SH_DIR_RIGHT, 1500.0, 300.0, 100.0, 10.0, true, false, 0.0);

        ShCombatSystemsSpec *spec = alloc_spec();
        spec->players[0].bonds[SH_FBOND_EGIR] = (ShPlayerBondSpec){ .active = true, .count = 5, .tier = 2, .layers = 10 };
        spec->units[0] = (ShCsysUnitSpec){ .unit_slot = e_left, .bond_mask = SH_FBOND_BIT(SH_FBOND_EGIR), .tier = 4 };
        spec->units[1] = (ShCsysUnitSpec){ .unit_slot = e_mid,  .bond_mask = SH_FBOND_BIT(SH_FBOND_EGIR), .tier = 3 };
        spec->units[2] = (ShCsysUnitSpec){ .unit_slot = food,   .bond_mask = 0u, .tier = 2 };
        spec->unit_spec_count = 3;

        ShCombatSystemsCtx *ctx = sh_combat_systems_full_attach(b, NULL, spec);
        /* Standing HP before devour: 6000 * (1 + 0.35 + 0.10) = 8700 */
        CHECK(APPROX(sh_unit_stats(b, &b->units[e_left])->max_hp, 6000.0 * 1.45, 1e-3));

        sh_battle_start(b);
        sh_battle_step(b);
        /* e_left devoured e_mid (400 atk, 2 block) + food (300 atk, 2 block) -> atkFinal +700, block +4 */
        CHECK(ctx->devour_marks_resolved >= 2);
        CHECK(APPROX(sh_unit_stats(b, &b->units[e_left])->atk, 600.0 + 700.0, 1e-3));
        CHECK(sh_unit_stats(b, &b->units[e_left])->block_cnt == 2 + 4);
        /* e_mid was knocked out by devour (2000*1.45=2900 < 4900) and revived by Aegir 5! */
        CHECK(b->units[e_mid].alive);
        CHECK(ctx->players[0].aegir_revives_used == 1);
        /* food (non-egir) stayed down; layers gained = tier(e_mid)=3 + tier(food)=2 = 5 -> total 15 */
        CHECK(!b->units[food].alive);
        CHECK(sh_csys_bond_layers(ctx, 0, SH_FBOND_EGIR) == 15);

        sh_combat_systems_full_detach(ctx);
        free(spec);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    /* --- 3c. Siracusa 6 Deploy ASPD + Stealth + PRD True Dmg & Fear + Timer View --- */
    {
        CHECK(APPROX(sh_csys_prd_constant(0.03), 0.001386, 1e-4));
        ShHookBus bus;
        ShBattle *b = make_battle(&bus, 203u);
        int32_t sira = add_ally(b, 10, 4, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, true, false, 0.0);

        ShCombatSystemsSpec *spec = alloc_spec();
        spec->players[0].bonds[SH_FBOND_SIRACUSA] = (ShPlayerBondSpec){ .active = true, .count = 6, .tier = 2, .layers = 10 };
        spec->units[0] = (ShCsysUnitSpec){ .unit_slot = sira, .bond_mask = SH_FBOND_BIT(SH_FBOND_SIRACUSA) };
        spec->unit_spec_count = 1;

        ShCombatSystemsCtx *ctx = sh_combat_systems_full_attach(b, NULL, spec);
        int32_t es = spawn_enemy_at(b, 5.0, 10.0, 20000.0, 100.0, 100.0, 10.0, SH_MOTION_GROUND);
        emit_simple(&bus, b, SH_HOOK_DEPLOY, sira, sira, 0.0, SH_DMG_PHYS, NULL);
        CHECK(APPROX(sh_unit_stats(b, &b->units[sira])->aspd, 100.0 + 25.0 + 8.0, 1e-6));
        CHECK((sh_unit_stats(b, &b->units[sira])->flags & SH_FLAG_STEALTH) != 0u);

        ShBondTimerRow rows[4];
        int32_t rn = sh_bonds_full_timer_view(b, ctx, sira, rows, 4);
        CHECK(rn == 2); /* siracusaAspd + siracusaStealth */

        /* Hammer normal hits until PRD triggers 5500 true damage + fear */
        double hp_before = b->units[es].hp;
        for (int32_t i = 0; i < 80 && b->units[es].hp == hp_before; i++) {
            emit_simple(&bus, b, SH_HOOK_DAMAGED, sira, es, 100.0, SH_DMG_PHYS, NULL);
        }
        CHECK(b->units[es].hp <= hp_before - 5499.0);
        CHECK((sh_unit_stats(b, &b->units[es])->flags & SH_FLAG_FEAR) != 0u);

        sh_combat_systems_full_detach(ctx);
        free(spec);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    /* --- 3d. Kazimierz 6 Deploy Ramp + Non-Blocking True Addition + Blocking Pulse --- */
    {
        ShHookBus bus;
        ShBattle *b = make_battle(&bus, 204u);
        int32_t kaz = add_ally(b, 10, 4, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, true, false, 0.0);

        ShCombatSystemsSpec *spec = alloc_spec();
        spec->players[0].bonds[SH_FBOND_KAZIMIERZ] = (ShPlayerBondSpec){ .active = true, .count = 6, .tier = 2, .layers = 10 };
        spec->units[0] = (ShCsysUnitSpec){ .unit_slot = kaz, .bond_mask = SH_FBOND_BIT(SH_FBOND_KAZIMIERZ) };
        spec->unit_spec_count = 1;

        ShCombatSystemsCtx *ctx = sh_combat_systems_full_attach(b, NULL, spec);
        int32_t es = spawn_enemy_at(b, 4.3, 10.0, 10000.0, 100.0, 500.0, 50.0, SH_MOTION_GROUND);
        /* 1 initial deploy in sh_battle_start() + 1 manual redeploy = 2 deploys */
        emit_simple(&bus, b, SH_HOOK_DEPLOY, kaz, kaz, 0.0, SH_DMG_PHYS, NULL);
        /* 2 deploys = +0.40 ATK (below cap 0.50 + 0.10 = 0.60) -> 700 ATK */
        CHECK(APPROX(sh_unit_stats(b, &b->units[kaz])->atk, 700.0, 1e-6));

        /* Non-blocking hit -> +0.30*700 = 210 true addition damage */
        b->units[kaz].blocking_count = 0;
        double hp0 = b->units[es].hp;
        emit_simple(&bus, b, SH_HOOK_DAMAGED, kaz, es, 50.0, SH_DMG_PHYS, NULL);
        CHECK(APPROX(hp0 - b->units[es].hp, 210.0, 1e-3));

        /* Blocking -> 2s timer pulse deals 1.2*700 = 840 true dmg + stun */
        b->units[kaz].blocking_count = 1;
        double hp1 = b->units[es].hp;
        sh_battle_advance(b, 65); /* > 2s */
        CHECK(b->units[es].hp <= hp1 - 839.0);

        sh_combat_systems_full_detach(ctx);
        free(spec);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }
}

/* =========================================================================
 * TEST 4: ALL Addon Bonds (Preci, Swift, Skillful, Arcane, Stead, Deput, Raid, Indom, Empty, Solo, Sunt)
 * ========================================================================= */

static void test_addon_bonds_complete(void) {
    ShHookBus bus;
    ShBattle *b = make_battle(&bus, 301u);
    int32_t melee  = add_ally(b, 10, 4, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, true,  true, 0.0);
    int32_t ranged = add_ally(b, 10, 5, SH_DIR_RIGHT, 1500.0, 600.0, 100.0, 15.0, false, true, 0.0);
    int32_t tanker = add_ally(b, 11, 4, SH_DIR_RIGHT, 3000.0, 400.0, 300.0, 10.0, true,  true, 0.0);

    ShCombatSystemsSpec *spec = alloc_spec();
    spec->players[0].bonds[SH_FBOND_PRECI]    = (ShPlayerBondSpec){ .active = true, .count = 3, .tier = 2, .layers = 10 };
    spec->players[0].bonds[SH_FBOND_SWIFT]    = (ShPlayerBondSpec){ .active = true, .count = 2, .tier = 1, .layers = 250 };
    spec->players[0].bonds[SH_FBOND_SKILLFUL] = (ShPlayerBondSpec){ .active = true, .count = 2, .tier = 1, .layers = 40 };
    spec->players[0].bonds[SH_FBOND_ARCANE]   = (ShPlayerBondSpec){ .active = true, .count = 3, .tier = 2, .layers = 20 };
    spec->players[0].bonds[SH_FBOND_STEAD]    = (ShPlayerBondSpec){ .active = true, .count = 3, .tier = 2, .layers = 10 };
    spec->players[0].bonds[SH_FBOND_DEPUT]    = (ShPlayerBondSpec){ .active = true, .count = 2, .tier = 1, .layers = 10 };
    spec->players[0].bonds[SH_FBOND_EMPTY]    = (ShPlayerBondSpec){ .active = true, .count = 2, .tier = 1 };
    spec->players[0].bonds[SH_FBOND_SOLO]     = (ShPlayerBondSpec){ .active = true, .count = 1, .tier = 1 };
    spec->players[0].bonds[SH_FBOND_SUNT]     = (ShPlayerBondSpec){ .active = true, .count = 5, .tier = 2 };
    spec->players[0].bonds[SH_FBOND_INDOM]    = (ShPlayerBondSpec){ .active = true, .count = 3, .tier = 2, .layers = 250 };
    spec->players[0].bonds[SH_FBOND_VISI]     = (ShPlayerBondSpec){ .active = true, .count = 2, .tier = 1 };
    spec->players[0].bonds[SH_FBOND_MIRA]     = (ShPlayerBondSpec){ .active = true, .count = 2, .tier = 1 };
    spec->players[0].bonds[SH_FBOND_INVEST]   = (ShPlayerBondSpec){ .active = true, .count = 3, .tier = 1 };

    spec->units[0] = (ShCsysUnitSpec){
        .unit_slot = melee, .is_elite = true, .is_ranged = false, .tier = 5,
        .bond_mask = SH_FBOND_BIT(SH_FBOND_SWIFT) | SH_FBOND_BIT(SH_FBOND_SKILLFUL) | SH_FBOND_BIT(SH_FBOND_SOLO)
    };
    spec->units[1] = (ShCsysUnitSpec){
        .unit_slot = ranged, .is_elite = false, .is_ranged = true, .tier = 4,
        .bond_mask = SH_FBOND_BIT(SH_FBOND_ARCANE) | SH_FBOND_BIT(SH_FBOND_EMPTY)
    };
    spec->units[2] = (ShCsysUnitSpec){
        .unit_slot = tanker, .is_elite = false, .is_ranged = false, .tier = 3,
        .bond_mask = SH_FBOND_BIT(SH_FBOND_STEAD)
    };
    spec->unit_spec_count = 3;

    ShCombatSystemsCtx *ctx = sh_combat_systems_full_attach(b, NULL, spec);
    CHECK(sh_csys_active_bond_count(ctx, 0) == 13);

    /* Preci 2 on ranged: 30% DEF & RES pen */
    CHECK(APPROX(sh_unit_stats(b, &b->units[ranged])->def_ignore_pct, 0.30, 1e-6));
    CHECK(APPROX(sh_unit_stats(b, &b->units[ranged])->res_ignore_pct, 0.30, 1e-6));
    /* Skillful L=40 aura (+50 ASPD) on melee and adjacent ranged & tanker */
    CHECK(APPROX(sh_unit_stats(b, &b->units[ranged])->aspd, 150.0, 1e-6));
    /* Deput 0.7x redeploy, Empty 0.8x taken & 1.2x dealt on non-elite member */
    CHECK(APPROX(sh_unit_stats(b, &b->units[ranged])->redeploy_mul, 0.70, 1e-6));
    CHECK(APPROX(sh_unit_stats(b, &b->units[ranged])->phys_taken_mul, 0.80, 1e-6));
    CHECK(APPROX(sh_unit_stats(b, &b->units[ranged])->dmg_dealt_mul, 1.20, 1e-6));
    /* Sunt 2: elite melee sp_cost 40 * 0.7 = 28 */
    CHECK(APPROX(b->ally_ranges[b->units[melee].ally_idx].skill.sp_cost, 28.0, 1e-6));

    /* Solo deploy -> +15 SP */
    emit_simple(&bus, b, SH_HOOK_DEPLOY, melee, melee, 0.0, SH_DMG_PHYS, NULL);
    CHECK(APPROX(b->ally_ranges[b->units[melee].ally_idx].skill.sp, 15.0, 1e-6));

    /* Swift L=250 (p=1.0): skillEnd gives melee +12 + +15 SP (capped at 28) */
    b->ally_ranges[b->units[melee].ally_idx].skill.sp = 0.0;
    emit_simple(&bus, b, SH_HOOK_SKILL_END, melee, melee, 0.0, SH_DMG_PHYS, NULL);
    CHECK(APPROX(b->ally_ranges[b->units[melee].ally_idx].skill.sp, 27.0, 1e-6));

    /* Arcane 2 on low-HP enemy -> artsTakenMul = (1.2 + 0.2) * 1.4 = 1.96 */
    int32_t es = spawn_enemy_at(b, 6.0, 10.0, 5000.0, 200.0, 0.0, 0.0, SH_MOTION_GROUND);
    b->units[es].hp = 1000.0; /* 20% < 50% */
    emit_simple(&bus, b, SH_HOOK_DAMAGED, ranged, es, 100.0, SH_DMG_ARTS, NULL);
    CHECK(APPROX(sh_unit_stats(b, &b->units[es])->arts_taken_mul, 1.40 * 1.40, 1e-4));

    /* Stead 2: 40% post-mitigation damage on non-member (ranged) redirected to member (tanker) + thorns on tanker hit */
    double thp0 = b->units[tanker].hp;
    const ShUnitStats *rst_stead = sh_unit_stats(b, &b->units[ranged]);
    double exp_post_mit = sh_mitigate(1000.0, SH_DMG_PHYS, rst_stead->def, rst_stead->res,
                                      0.0, 0.0, 0.0, 0.0, 0.0) *
                          rst_stead->dmg_taken_mul * rst_stead->phys_taken_mul;
    ShHookCtx hpc;
    sh_hook_ctx_init(&hpc);
    hpc.source_slot = es;
    hpc.target_slot = ranged;
    hpc.amount = 1000.0;
    hpc.mul = 1.0;
    sh_hooks_emit(&bus, b, SH_HOOK_HP_DAMAGE, &hpc);
    CHECK(APPROX(hpc.mul, 0.60, 1e-6));
    CHECK(APPROX(thp0 - b->units[tanker].hp, 0.40 * exp_post_mit, 1e-3));

    double ehp0 = b->units[es].hp;
    emit_simple(&bus, b, SH_HOOK_DAMAGED, es, tanker, 200.0, SH_DMG_PHYS, NULL);
    CHECK(b->units[es].hp < ehp0 - 900.0); /* 850 + 10*10 = 950 arts thorn */

    /* Indomitable L=250 (p=1.0) Tier 2: melee KO revives immediately & grants +5 SP to allies */
    b->ally_ranges[b->units[ranged].ally_idx].skill.sp = 0.0;
    b->units[melee].alive = false;
    b->units[melee].hp = 0.0;
    emit_simple(&bus, b, SH_HOOK_DEATH, -1, melee, 0.0, SH_DMG_PHYS, NULL);
    CHECK(b->units[melee].alive);
    CHECK(APPROX(b->ally_ranges[b->units[ranged].ally_idx].skill.sp, 5.0, 1e-6));

    sh_combat_systems_full_detach(ctx);
    free(spec);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);

    /* --- Raid relocation + L>=50 ASPD milestone --- */
    {
        ShHookBus rbus;
        ShBattle *rb = make_battle(&rbus, 302u);
        int32_t raider = add_ally(rb, 10, 3, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, true, true, 40.0);
        ShCombatSystemsSpec *rspec = alloc_spec();
        rspec->players[0].bonds[SH_FBOND_RAID] = (ShPlayerBondSpec){ .active = true, .count = 2, .tier = 1, .layers = 50 };
        rspec->units[0] = (ShCsysUnitSpec){ .unit_slot = raider, .bond_mask = SH_FBOND_BIT(SH_FBOND_RAID) };
        rspec->unit_spec_count = 1;
        ShCombatSystemsCtx *rctx = sh_combat_systems_full_attach(rb, NULL, rspec);
        CHECK(APPROX(sh_unit_stats(rb, &rb->units[raider])->aspd, 150.0, 1e-6)); /* L>=50 milestone */
        spawn_enemy_at(rb, 8.0, 11.0, 5000.0, 100.0, 0.0, 0.0, SH_MOTION_GROUND);
        rb->ally_ranges[rb->units[raider].ally_idx].skill.sp = 40.0; /* skill ready -> jumps on 0.25s poll */
        sh_battle_advance(rb, 15);
        CHECK(rctx->raid_relocations >= 1);
        CHECK(abs(rb->units[raider].tile_c - 8) <= 2);
        CHECK(APPROX(sh_unit_stats(rb, &rb->units[raider])->atk, 500.0 * (1.0 + 0.75), 1e-3)); /* 0.25 + 0.01*50 */
        sh_combat_systems_full_detach(rctx);
        free(rspec);
        sh_hooks_destroy(&rbus);
        sh_battle_destroy(rb);
    }
}

/* =========================================================================
 * TEST 5: Regulation Bonds & Lethania (Ursus, Iberia, Lethania, Doc, Yan2, Sargon2, Kjerag2, ArcaneReg)
 * ========================================================================= */

static void test_regulation_and_lethania_bonds(void) {
    ShHookBus bus;
    ShBattle *b = make_battle(&bus, 401u);
    int32_t u1 = add_ally(b, 10, 4, SH_DIR_RIGHT, 3000.0, 600.0, 200.0, 10.0, true, true, 0.0);
    int32_t u2 = add_ally(b, 10, 5, SH_DIR_RIGHT, 2500.0, 500.0, 150.0, 10.0, false, true, 0.0);

    ShCombatSystemsSpec *spec = alloc_spec();
    spec->players[0].bonds[SH_FBOND_URSUS]    = (ShPlayerBondSpec){ .active = true, .count = 6, .tier = 2, .layers = 10 };
    spec->players[0].bonds[SH_FBOND_IBERIA]   = (ShPlayerBondSpec){ .active = true, .count = 6, .tier = 2, .layers = 10 };
    spec->players[0].bonds[SH_FBOND_LETHANIA] = (ShPlayerBondSpec){ .active = true, .count = 6, .tier = 2, .layers = 10 };
    spec->players[0].bonds[SH_FBOND_DOC]      = (ShPlayerBondSpec){ .active = true, .count = 3, .tier = 2, .layers = 10 };
    spec->players[0].bonds[SH_FBOND_ARCANE]   = (ShPlayerBondSpec){ .active = true, .count = 3, .tier = 2, .layers = 10, .variant = SH_BOND_VAR_REGULATION };
    spec->players[0].bonds[SH_FBOND_SARGON]   = (ShPlayerBondSpec){ .active = true, .count = 6, .tier = 2, .layers = 10, .variant = SH_BOND_VAR_REGULATION };
    spec->players[0].bonds[SH_FBOND_KJERAG]   = (ShPlayerBondSpec){ .active = true, .count = 6, .tier = 2, .layers = 10, .variant = SH_BOND_VAR_REGULATION };

    spec->units[0] = (ShCsysUnitSpec){
        .unit_slot = u1, .tier = 5,
        .bond_mask = SH_FBOND_BIT(SH_FBOND_URSUS) | SH_FBOND_BIT(SH_FBOND_IBERIA) |
                     SH_FBOND_BIT(SH_FBOND_LETHANIA) | SH_FBOND_BIT(SH_FBOND_SARGON) | SH_FBOND_BIT(SH_FBOND_KJERAG)
    };
    spec->units[1] = (ShCsysUnitSpec){
        .unit_slot = u2, .is_ranged = true, .tier = 4,
        .bond_mask = SH_FBOND_BIT(SH_FBOND_DOC) | SH_FBOND_BIT(SH_FBOND_ARCANE)
    };
    spec->unit_spec_count = 2;

    ShCombatSystemsCtx *ctx = sh_combat_systems_full_attach(b, NULL, spec);
    int32_t es = spawn_enemy_at(b, 6.0, 10.0, 20000.0, 100.0, 100.0, 40.0, SH_MOTION_GROUND);
    /* Kjerag 2 spawned giant on battleStart */
    CHECK(ctx->giant_spawned == 1);

    /* Sargon 2 skillStart lays persistent sand tile */
    emit_simple(&bus, b, SH_HOOK_SKILL_START, u1, u1, 0.0, SH_DMG_PHYS, NULL);
    CHECK(ctx->players[0].sand_tile_count == 1);

    /* Arcane Reg hit shreds enemy RES and deals arts addition rider */
    double ehp0 = b->units[es].hp;
    emit_simple(&bus, b, SH_HOOK_DAMAGED, u2, es, 100.0, SH_DMG_PHYS, NULL);
    CHECK(ctx->units[es].reg_arcane_res_acc < 0.0);
    CHECK(b->units[es].hp < ehp0);

    /* Iberia hit adds DoT + slow stacks; advance 1.1s -> Doc hpRegen + shelter + Iberia DoT tick */
    emit_simple(&bus, b, SH_HOOK_DAMAGED, u1, es, 100.0, SH_DMG_PHYS, NULL);
    CHECK(ctx->units[es].reg_iberia_stacks == 1);
    CHECK(ctx->units[es].reg_iberia_slow == 1);
    sh_battle_advance(b, 35);
    CHECK(sh_unit_stats(b, &b->units[u2])->dmg_taken_mul < 0.90); /* Doc shelter */

    /* Enemy KO -> Lethania spawns Note/Chorus + Ursus grants temp layers (+4) */
    b->units[es].alive = false;
    b->units[es].hp = 0.0;
    ShCsysHookMeta dm;
    sh_csys_hook_meta_init(&dm);
    dm.death_reason = SH_CSYS_DEATH_KILLED;
    ShHookCtx dctx;
    sh_hook_ctx_init(&dctx);
    dctx.unit_slot = es;
    dctx.target_slot = es;
    dctx.source_slot = u1;
    dctx.credit_slot = u1;
    dctx.user_data = &dm;
    sh_hooks_emit(&bus, b, SH_HOOK_DEATH, &dctx);
    CHECK(ctx->lethania_spawned >= 1);
    CHECK(ctx->players[0].bonds[SH_FBOND_URSUS].temp_layers >= 4);

    sh_combat_systems_full_detach(ctx);
    free(spec);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * TEST 6: Priority Chains (Revive 13 > 12 > 11 > 10 & Fatal 20 > -99 > -100)
 * ========================================================================= */

static void test_revive_and_fatal_priority_chains(void) {
    /* --- 6a. Revive priority: M3 Cocoon (13) > Ermengarde (12) > Aegir 5 (11) > Indomitable (10) --- */
    {
        ShHookBus bus;
        ShBattle *b = make_battle(&bus, 501u);
        int32_t op = add_ally(b, 10, 4, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, true, false, 0.0);

        ShCombatSystemsSpec *spec = alloc_spec();
        strcpy(spec->players[0].band_id, "band_ermengard");
        spec->players[0].bonds[SH_FBOND_EGIR]  = (ShPlayerBondSpec){ .active = true, .count = 5, .tier = 2, .layers = 10 };
        spec->players[0].bonds[SH_FBOND_INDOM] = (ShPlayerBondSpec){ .active = true, .count = 2, .tier = 1, .layers = 250 };
        spec->units[0] = (ShCsysUnitSpec){
            .unit_slot = op, .bond_mask = SH_FBOND_BIT(SH_FBOND_EGIR), .tier = 4, .item_count = 1
        };
        strcpy(spec->units[0].item_ids[0], "chess_item_4_12_e_a"); /* M3 Cocoon: 1 charge */
        spec->unit_spec_count = 1;

        ShCombatSystemsCtx *ctx = sh_combat_systems_full_attach(b, NULL, spec);
        sh_battle_start(b);
        sh_battle_step(b);

        /* Trigger 5 consecutive KOs: 1st = M3 Cocoon (13), 2nd-4th = Ermengarde (12 x3), 5th = Aegir (11), 6th = Indom (10)! */
        for (int32_t k = 0; k < 6; k++) {
            sh_battle_step(b); /* advance time slightly so Indom same-tick guard doesn't collide */
            b->units[op].alive = false;
            b->units[op].hp = 0.0;
            ShCsysHookMeta dm;
            sh_csys_hook_meta_init(&dm);
            dm.death_reason = SH_CSYS_DEATH_KILLED;
            ShHookCtx dc;
            sh_hook_ctx_init(&dc);
            dc.unit_slot = op;
            dc.target_slot = op;
            dc.user_data = &dm;
            sh_hooks_emit(&bus, b, SH_HOOK_DEATH, &dc);
            CHECK(b->units[op].alive);
        }
        CHECK(ctx->revive_log_count == 6);
        CHECK(ctx->revive_log[0] == SH_CSYS_REVIVE_ITEM_RESPAWN); /* 13 */
        CHECK(ctx->revive_log[1] == SH_CSYS_REVIVE_BAND);         /* 12 */
        CHECK(ctx->revive_log[2] == SH_CSYS_REVIVE_BAND);         /* 12 */
        CHECK(ctx->revive_log[3] == SH_CSYS_REVIVE_BAND);         /* 12 */
        CHECK(ctx->revive_log[4] == SH_CSYS_REVIVE_AEGIR);        /* 11 */
        CHECK(ctx->revive_log[5] == SH_CSYS_REVIVE_UNYIELDING);   /* 10 */

        sh_combat_systems_full_detach(ctx);
        free(spec);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    /* --- 6b. Fatal priority: Knight's Vow (20) > Undying Held (-99) > Sturdy Hammer Lock (-100) --- */
    {
        ShHookBus bus;
        ShBattle *b = make_battle(&bus, 502u);
        int32_t op = add_ally(b, 10, 4, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, true, true, 0.0);

        ShCombatSystemsSpec *spec = alloc_spec();
        spec->players[0].bonds[SH_FBOND_KAZIMIERZ] = (ShPlayerBondSpec){ .active = true, .count = 3, .tier = 1 };
        spec->units[0] = (ShCsysUnitSpec){
            .unit_slot = op, .bond_mask = SH_FBOND_BIT(SH_FBOND_KAZIMIERZ), .tier = 6, .item_count = 3
        };
        strcpy(spec->units[0].item_ids[0], "chess_item_6_10_e_a"); /* Knight's Vow (prio 20) */
        strcpy(spec->units[0].item_ids[1], "chess_item_4_07_e_a"); /* Kaz Banner combo partner */
        strcpy(spec->units[0].item_ids[2], "chess_item_3_09_e_a"); /* Sturdy Hammer (prio -100, held -99) */
        spec->unit_spec_count = 1;

        ShCombatSystemsCtx *ctx = sh_combat_systems_full_attach(b, NULL, spec);
        sh_battle_start(b);
        sh_battle_step(b);

        /* Activate skill -> Knight's Vow combo arms (prio 20 saves first!) */
        emit_simple(&bus, b, SH_HOOK_SKILL_START, op, op, 0.0, SH_DMG_PHYS, NULL);
        ShHookCtx fc1;
        sh_hook_ctx_init(&fc1);
        fc1.unit_slot = op; fc1.target_slot = op;
        sh_hooks_emit(&bus, b, SH_HOOK_FATAL, &fc1);
        CHECK(fc1.prevented);
        CHECK(ctx->fatal_log[0] == SH_CSYS_FATAL_KNIGHT_VOW);

        /* End skill cleanly (clear doomed to test hammer next) */
        ctx->grants[0].flag_combo = false;
        ctx->grants[0].flag_doomed = false;

        /* Next fatal -> Sturdy Hammer triggers at -100 and opens 8s window */
        ShHookCtx fc2;
        sh_hook_ctx_init(&fc2);
        fc2.unit_slot = op; fc2.target_slot = op;
        sh_hooks_emit(&bus, b, SH_HOOK_FATAL, &fc2);
        CHECK(fc2.prevented);
        CHECK(sh_csys_holds_undying(b, ctx, op));
        CHECK(ctx->fatal_log[1] == SH_CSYS_FATAL_ITEM_REVIVE);

        /* Next fatal while window active -> held at -99 */
        ShHookCtx fc3;
        sh_hook_ctx_init(&fc3);
        fc3.unit_slot = op; fc3.target_slot = op;
        sh_hooks_emit(&bus, b, SH_HOOK_FATAL, &fc3);
        CHECK(fc3.prevented);
        CHECK(ctx->fatal_log[2] == SH_CSYS_FATAL_UNDYING_HELD);

        sh_combat_systems_full_detach(ctx);
        free(spec);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }
}

/* =========================================================================
 * TEST 7: Items Combat Engine (Steam Heart, Combos, Act3, Batch Install/Dispose)
 * ========================================================================= */

static void test_items_full_triggers_and_batch(void) {
    /* --- 7a. Steam Heart Victoria 2x hammer doubling + Sea Trench flat reduce (-10) + Dual Arm --- */
    {
        ShHookBus bus;
        ShBattle *b = make_battle(&bus, 601u);
        int32_t vic = add_ally(b, 10, 4, SH_DIR_RIGHT, 3000.0, 500.0, 200.0, 10.0, true, false, 0.0);
        int32_t buddy = add_ally(b, 11, 4, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, true, false, 0.0);

        ShCombatSystemsSpec *spec = alloc_spec();
        spec->players[0].bonds[SH_FBOND_VICTORIA] = (ShPlayerBondSpec){ .active = true, .count = 3, .tier = 1 };
        spec->units[0] = (ShCsysUnitSpec){
            .unit_slot = vic, .bond_mask = SH_FBOND_BIT(SH_FBOND_VICTORIA), .item_count = 4
        };
        strcpy(spec->units[0].item_ids[0], "chess_item_6_05_e_a"); /* Steam Heart: +35 ASPD + field hammers */
        strcpy(spec->units[0].item_ids[1], "chess_item_3_10_e_a"); /* Accel Hammer: own +30 ASPD -> 2x = +60 ASPD! */
        strcpy(spec->units[0].item_ids[2], "chess_item_6_04_e_a"); /* Sea Trench: -180 flat dmg */
        strcpy(spec->units[0].item_ids[3], "chess_item_5_03_e_a"); /* Dual Arm: weakness retype */
        spec->units[1] = (ShCsysUnitSpec){ .unit_slot = buddy, .item_count = 1 };
        strcpy(spec->units[1].item_ids[0], "chess_item_4_09_e_a"); /* Burn Hammer on buddy -> Steam Heart shares! */
        spec->unit_spec_count = 2;

        ShCombatSystemsCtx *ctx = sh_combat_systems_full_attach(b, NULL, spec);
        sh_battle_start(b);
        sh_battle_step(b);
        /* vic ASPD = 100 + 35 (steam) + 60 (2x accel hammer) = 195 */
        CHECK(APPROX(sh_unit_stats(b, &b->units[vic])->aspd, 195.0, 1e-3));

        /* Sea Trench flat reduction at hit prio -10 */
        int32_t es = spawn_enemy_at(b, 6.0, 10.0, 5000.0, 300.0, 2000.0, 0.0, SH_MOTION_GROUND);
        ShHookCtx hc_in;
        sh_hook_ctx_init(&hc_in);
        hc_in.source_slot = es; hc_in.target_slot = vic; hc_in.amount = 300.0; hc_in.dmg_type = SH_DMG_PHYS;
        sh_hooks_emit(&bus, b, SH_HOOK_HIT, &hc_in);
        CHECK(APPROX(hc_in.amount, 120.0, 1e-6));

        /* Dual Arm weakness retype: enemy has 2000 DEF, 0 RES -> PHYS becomes ARTS */
        ShHookCtx hc_out;
        sh_hook_ctx_init(&hc_out);
        hc_out.source_slot = vic; hc_out.target_slot = es; hc_out.amount = 500.0; hc_out.dmg_type = SH_DMG_PHYS;
        sh_hooks_emit(&bus, b, SH_HOOK_HIT, &hc_out);
        CHECK(hc_out.dmg_type == SH_DMG_ARTS);

        /* Burn Hammer shared via Steam Heart applies burn element on arts damaged */
        emit_simple(&bus, b, SH_HOOK_DAMAGED, vic, es, 500.0, SH_DMG_ARTS, NULL);
        CHECK(b->units[es].elem[SH_ELEM_BURN] > 40.0);

        sh_combat_systems_full_detach(ctx);
        free(spec);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    /* --- 7b. Batch install + step + dispose across representative & act3 items --- */
    {
        static const char *k_batch_items[] = {
            "chess_item_1_01_e_a", "chess_item_1_02_e_b", "chess_item_1_05_e_a",
            "chess_item_1_06_e_a", "chess_item_1_07_e_a", "chess_item_2_01_e_a",
            "chess_item_2_03_e_a", "chess_item_2_04_e_b", "chess_item_2_09_e_a",
            "chess_item_2_10_e_a", "chess_item_3_01_e_a", "chess_item_3_02_e_b",
            "chess_item_3_03_e_a", "chess_item_3_04_e_a", "chess_item_3_05_e_a",
            "chess_item_3_06_e_a", "chess_item_3_07_e_a", "chess_item_3_08_e_a",
            "chess_item_3_09_e_a", "chess_item_3_10_e_a", "chess_item_3_11_e_a",
            "chess_item_3_13_e_a", "chess_item_3_14_e_b", "chess_item_3_16_e_a",
            "chess_item_4_02_e_a", "chess_item_4_03_e_a", "chess_item_4_04_e_a",
            "chess_item_4_05_e_a", "chess_item_4_06_e_a", "chess_item_4_07_e_a",
            "chess_item_4_08_e_a", "chess_item_4_09_e_a", "chess_item_4_10_e_a",
            "chess_item_4_11_e_a", "chess_item_4_12_e_a", "chess_item_4_13_e_a",
            "chess_item_4_14_e_a", "chess_item_5_01_e_a", "chess_item_5_02_e_a",
            "chess_item_5_03_e_a", "chess_item_5_09_e_a", "chess_item_5_10_e_a",
            "chess_item_5_11_e_a", "chess_item_5_12_e_a", "chess_item_6_01_e_a",
            "chess_item_6_02_e_a", "chess_item_6_03_e_a", "chess_item_6_04_e_a",
            "chess_item_6_05_e_a", "chess_item_6_06_e_a", "chess_item_6_07_e_a",
            "chess_item_6_09_e_a", "chess_item_6_10_e_a", "chess_item_6_11_e_a",
            "chess_item_6_12_e_a",
            "eff_acarm138", "eff_acarm134", "eff_acarm137", "eff_acarm144",
            "eff_acarm140", "eff_acarm141", "eff_acarm145", "eff_acarm148",
            "eff_acarm149", "eff_acarm151", "eff_acarm153", "eff_acarm154",
            "eff_acarm155"
        };
        int32_t n_batch = (int32_t)(sizeof(k_batch_items) / sizeof(k_batch_items[0]));

        ShHookBus bus;
        ShBattle *b = make_battle(&bus, 602u);
        int32_t op = add_ally(b, 10, 4, SH_DIR_RIGHT, 5000.0, 500.0, 200.0, 10.0, true, true, 10.0);
        ShCombatSystemsSpec *spec = alloc_spec();
        spec->players[0].bonds[SH_FBOND_YAN] = (ShPlayerBondSpec){ .active = true, .count = 3, .tier = 1 };
        spec->units[0] = (ShCsysUnitSpec){ .unit_slot = op, .bond_mask = SH_FBOND_BIT(SH_FBOND_YAN) };
        spec->unit_spec_count = 1;
        ShCombatSystemsCtx *ctx = sh_combat_systems_full_attach(b, NULL, spec);
        int32_t es = spawn_enemy_at(b, 5.0, 10.0, 50000.0, 100.0, 100.0, 10.0, SH_MOTION_GROUND);

        for (int32_t i = 0; i < n_batch; i++) {
            int32_t gid = sh_items_full_install_item(b, ctx, op, k_batch_items[i], false);
            CHECK(gid > 0);
            emit_simple(&bus, b, SH_HOOK_DEPLOY, op, op, 0.0, SH_DMG_PHYS, NULL);
            emit_simple(&bus, b, SH_HOOK_ATTACK, op, es, 100.0, SH_DMG_PHYS, NULL);
            emit_simple(&bus, b, SH_HOOK_DAMAGED, op, es, 100.0, SH_DMG_ARTS, NULL);
            sh_battle_step(b);
            CHECK(sh_items_full_dispose_grant(b, ctx, gid));
        }
        sh_combat_systems_full_detach(ctx);
        free(spec);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }
}

/* =========================================================================
 * TEST 8: Garrisons Combat Engine (Standard + Regulation + ADD_BOND + MaoWang)
 * ========================================================================= */

static void test_garrisons_full_triggers(void) {
    ShHookBus bus;
    ShBattle *b = make_battle(&bus, 701u);
    int32_t host  = add_ally(b, 10, 4, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, true, true, 0.0);
    int32_t front = add_ally(b, 10, 5, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, true, true, 0.0);

    ShCombatSystemsSpec *spec = alloc_spec();
    spec->players[0].bonds[SH_FBOND_SARGON] = (ShPlayerBondSpec){ .active = true, .count = 3, .tier = 1, .layers = 6 };
    spec->players[0].bonds[SH_FBOND_URSUS]  = (ShPlayerBondSpec){ .active = true, .count = 3, .tier = 1, .layers = 3 };
    spec->units[0] = (ShCsysUnitSpec){ .unit_slot = host,  .bond_mask = SH_FBOND_BIT(SH_FBOND_SARGON), .tier = 4 };
    spec->units[1] = (ShCsysUnitSpec){ .unit_slot = front, .bond_mask = SH_FBOND_BIT(SH_FBOND_SARGON), .tier = 3 };
    spec->unit_spec_count = 2;

    /* G0: Template payload for ADD_BOND (skillStart -> +2 Sargon layers, cap 10) */
    spec->garrisons[0] = (ShFullGarrisonSpec){
        .garrison_id = "gar_tpl_skill", .effect_key = "act1autochess_gar_event_useskill",
        .unit_slot = -1, .is_payload = true,
        .bond_type = SH_GAR_BT_BY_ID, .bond_mask = SH_FBOND_BIT(SH_FBOND_SARGON),
        .add_type = SH_GAR_AT_BY_COUNT, .add_count = 2.0, .max_per_battle = 10
    };
    /* G1: ADD_BOND on host grants G0 to front */
    spec->garrisons[1] = (ShFullGarrisonSpec){
        .garrison_id = "gar_add_front", .effect_key = "ADD_BOND",
        .unit_slot = host, .grant_scope = SH_GAR_GRANT_FRONT, .grant_spec_idx = 0
    };
    /* G2: MaoWang (addition_cnt +1 when front gains via garrison) */
    spec->garrisons[2] = (ShFullGarrisonSpec){
        .garrison_id = "gar_maowang", .effect_key = "act1autochess_gar_event_addition_cnt",
        .unit_slot = host, .extra_cnt = 1.0
    };
    /* G3: attrByBond on front (every 3 Sargon layers -> +5% ATK) */
    spec->garrisons[3] = (ShFullGarrisonSpec){
        .garrison_id = "gar_attr", .effect_key = "act1autochess_gar_eff_attrByBond",
        .unit_slot = front, .bond_mask = SH_FBOND_BIT(SH_FBOND_SARGON), .divide_num = 3.0, .atk = 0.05
    };
    /* G4: Chaos weakness on front */
    spec->garrisons[4] = (ShFullGarrisonSpec){
        .garrison_id = "gar_chaos", .effect_key = "act1autochess_gar_eff_chaos",
        .unit_slot = front
    };
    /* G5: Regulation firstdamgecold on host */
    spec->garrisons[5] = (ShFullGarrisonSpec){
        .garrison_id = "gar_cold", .effect_key = "act3autochess_gar_effect_firstdamgecold",
        .unit_slot = host, .duration = 4.0
    };
    /* G6: Regulation ursusexbondcnt on host (+2 extra) */
    spec->garrisons[6] = (ShFullGarrisonSpec){
        .garrison_id = "gar_ursus_ex", .effect_key = "act3autochess_gar_effect_ursusexbondcnt",
        .unit_slot = host, .extra_cnt = 2.0, .extra_cnt_power = 4.0
    };
    /* G7: Regulation battlestart -> temp layers */
    spec->garrisons[7] = (ShFullGarrisonSpec){
        .garrison_id = "gar_bs_tmp", .effect_key = "act3autochess_gar_event_battlestart",
        .unit_slot = host, .bond_type = SH_GAR_BT_BY_ID, .bond_mask = SH_FBOND_BIT(SH_FBOND_URSUS),
        .add_type = SH_GAR_AT_BY_COUNT, .add_count = 3.0, .add_as_temp = true
    };
    spec->garrison_count = 8;

    ShCombatSystemsCtx *ctx = sh_combat_systems_full_attach(b, NULL, spec);
    sh_battle_start(b);
    sh_battle_step(b);

    /* Battlestart added +3 temp Ursus layers (3 + 3 = 6) */
    CHECK(sh_csys_bond_layers(ctx, 0, SH_FBOND_URSUS) == 6);
    CHECK(APPROX(sh_csys_ursus_temp_extra(b, ctx, 0), 2.0, 1e-6));

    /* Front skillStart triggers granted garrison (+2 base) + MaoWang (+1 extra) = +3 Sargon layers -> 9 total! */
    emit_simple(&bus, b, SH_HOOK_SKILL_START, front, front, 0.0, SH_DMG_PHYS, NULL);
    CHECK(sh_csys_bond_layers(ctx, 0, SH_FBOND_SARGON) == 9);
    /* attrByBond recomputes: floor(9/3)=3 steps -> +15% ATK on front (500 * 1.15 = 575) */
    sh_battle_step(b);
    CHECK(APPROX(sh_unit_stats(b, &b->units[front])->atk, 500.0 * 1.15, 1e-3));

    /* Chaos garrison converts PHYS -> ARTS against high-DEF enemy */
    int32_t es = spawn_enemy_at(b, 6.0, 10.0, 5000.0, 100.0, 1500.0, 0.0, SH_MOTION_GROUND);
    ShHookCtx dc;
    sh_hook_ctx_init(&dc);
    dc.source_slot = front; dc.target_slot = es; dc.amount = 500.0; dc.dmg_type = SH_DMG_PHYS;
    sh_hooks_emit(&bus, b, SH_HOOK_DAMAGE_CALCULATE, &dc);
    CHECK(dc.dmg_type == SH_DMG_ARTS);

    /* Firstdamgecold applies cold on first damaging hit by host */
    emit_simple(&bus, b, SH_HOOK_DAMAGED, host, es, 100.0, SH_DMG_PHYS, NULL);
    CHECK((sh_unit_stats(b, &b->units[es])->flags & SH_FLAG_COLD) != 0u);

    sh_combat_systems_full_detach(ctx);
    free(spec);
    sh_hooks_destroy(&bus);
    sh_battle_destroy(b);
}

/* =========================================================================
 * TEST 9: Bands Combat Engine (Amiya, Clementia, Emperor, Mulberry, Humus, Kalisha, Chen, Dusk, Ioletta, Touch, Marks)
 * ========================================================================= */

static void test_bands_full_triggers(void) {
    /* --- 9a. Amiya (4 active bonds -> +30% ATK/HP) + Touch retained grant --- */
    {
        ShHookBus bus;
        ShBattle *b = make_battle(&bus, 801u);
        int32_t op = add_ally(b, 10, 4, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, true, false, 0.0);
        ShCombatSystemsSpec *spec = alloc_spec();
        strcpy(spec->players[0].band_id, "band_amiya");
        spec->players[0].has_amedic_team_grant = true;
        spec->players[0].bonds[SH_FBOND_YAN].active = true;
        spec->players[0].bonds[SH_FBOND_SARGON].active = true;
        spec->players[0].bonds[SH_FBOND_PRECI].active = true;
        spec->players[0].bonds[SH_FBOND_VISI].active = true;
        spec->units[0] = (ShCsysUnitSpec){ .unit_slot = op };
        spec->unit_spec_count = 1;

        ShCombatSystemsCtx *ctx = sh_combat_systems_full_attach(b, NULL, spec);
        sh_battle_start(b);
        sh_battle_step(b);
        CHECK(APPROX(sh_unit_stats(b, &b->units[op])->atk, 500.0 * 1.30, 1e-3));
        CHECK(APPROX(sh_unit_stats(b, &b->units[op])->max_hp, 2000.0 * 1.30, 1e-3));
        CHECK(ctx->map_chars_spawned == 1);

        sh_combat_systems_full_detach(ctx);
        free(spec);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    /* --- 9b. Emperor (uncapped 0.5x redeploy stacking) --- */
    {
        ShHookBus bus;
        ShBattle *b = make_battle(&bus, 802u);
        int32_t op = add_ally(b, 10, 4, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, true, false, 0.0);
        ShCombatSystemsSpec *spec = alloc_spec();
        strcpy(spec->players[0].band_id, "band_emperor");
        ShCombatSystemsCtx *ctx = sh_combat_systems_full_attach(b, NULL, spec);
        emit_simple(&bus, b, SH_HOOK_DEPLOY, op, op, 0.0, SH_DMG_PHYS, NULL);
        emit_simple(&bus, b, SH_HOOK_DEPLOY, op, op, 0.0, SH_DMG_PHYS, NULL);
        emit_simple(&bus, b, SH_HOOK_DEPLOY, op, op, 0.0, SH_DMG_PHYS, NULL);
        CHECK(APPROX(sh_unit_stats(b, &b->units[op])->redeploy_mul, 0.125, 1e-6));
        sh_combat_systems_full_detach(ctx);
        free(spec);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    /* --- 9c. Kalisha (op KO -> others +20% ATK), Humus (ground skillEnd -> N4 +3 SP), Dusk, Ioletta, Chen, Clementia --- */
    {
        ShHookBus bus;
        ShBattle *b = make_battle(&bus, 803u);
        int32_t a1 = add_ally(b, 10, 4, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, true, true, 0.0);
        int32_t a2 = add_ally(b, 10, 5, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, true, true, 0.0);
        ShCombatSystemsSpec *spec = alloc_spec();
        strcpy(spec->players[0].band_id, "band_qalaisa");
        ShCombatSystemsCtx *ctx = sh_combat_systems_full_attach(b, NULL, spec);
        sh_battle_start(b);
        sh_battle_step(b);
        b->units[a1].alive = false;
        emit_simple(&bus, b, SH_HOOK_DEATH, -1, a1, 0.0, SH_DMG_PHYS, NULL);
        CHECK(APPROX(sh_unit_stats(b, &b->units[a2])->atk, 500.0 * 1.20, 1e-3));
        sh_combat_systems_full_detach(ctx);
        free(spec);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    {
        ShHookBus bus;
        ShBattle *b = make_battle(&bus, 804u);
        int32_t g1 = add_ally(b, 10, 4, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, true, true, 0.0);
        int32_t g2 = add_ally(b, 10, 5, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, false, true, 0.0);
        ShCombatSystemsSpec *spec = alloc_spec();
        strcpy(spec->players[0].band_id, "band_humus");
        spec->units[0] = (ShCsysUnitSpec){ .unit_slot = g1, .is_ranged = false };
        spec->units[1] = (ShCsysUnitSpec){ .unit_slot = g2, .is_ranged = true };
        spec->unit_spec_count = 2;
        ShCombatSystemsCtx *ctx = sh_combat_systems_full_attach(b, NULL, spec);
        sh_battle_start(b);
        sh_battle_step(b);
        b->ally_ranges[b->units[g2].ally_idx].skill.sp = 0.0;
        emit_simple(&bus, b, SH_HOOK_SKILL_END, g1, g1, 0.0, SH_DMG_PHYS, NULL);
        CHECK(APPROX(b->ally_ranges[b->units[g2].ally_idx].skill.sp, 3.0, 1e-6));
        sh_combat_systems_full_detach(ctx);
        free(spec);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    {
        ShHookBus bus;
        ShBattle *b = make_battle(&bus, 805u);
        int32_t d1 = add_ally(b, 10, 4, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, true, false, 0.0);
        int32_t d2 = add_ally(b, 10, 5, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, true, false, 0.0);
        ShCombatSystemsSpec *spec = alloc_spec();
        strcpy(spec->players[0].band_id, "band_dusk");
        spec->units[0] = (ShCsysUnitSpec){ .unit_slot = d1, .base_chess_id = 42 };
        spec->units[1] = (ShCsysUnitSpec){ .unit_slot = d2, .base_chess_id = 42 };
        spec->unit_spec_count = 2;
        ShCombatSystemsCtx *ctx = sh_combat_systems_full_attach(b, NULL, spec);
        sh_battle_start(b);
        sh_battle_step(b);
        CHECK(APPROX(sh_unit_stats(b, &b->units[d1])->atk, 500.0 * 1.30, 1e-3));
        CHECK(APPROX(sh_unit_stats(b, &b->units[d2])->atk, 500.0 * 1.30, 1e-3));
        sh_combat_systems_full_detach(ctx);
        free(spec);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    {
        ShHookBus bus;
        ShBattle *b = make_battle(&bus, 806u);
        int32_t e1 = add_ally(b, 10, 4, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, true, false, 0.0);
        int32_t e2 = add_ally(b, 10, 5, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, true, false, 0.0);
        ShCombatSystemsSpec *spec = alloc_spec();
        strcpy(spec->players[0].band_id, "band_ioleta");
        spec->units[0] = (ShCsysUnitSpec){ .unit_slot = e1, .is_elite = true };
        spec->units[1] = (ShCsysUnitSpec){ .unit_slot = e2, .is_elite = true };
        spec->unit_spec_count = 2;
        ShCombatSystemsCtx *ctx = sh_combat_systems_full_attach(b, NULL, spec);
        sh_battle_start(b);
        sh_battle_step(b);
        CHECK(APPROX(sh_unit_stats(b, &b->units[e1])->atk, 500.0 * 1.20, 1e-3));
        CHECK(APPROX(sh_unit_stats(b, &b->units[e1])->max_hp, 2000.0 * 1.20, 1e-3));
        sh_combat_systems_full_detach(ctx);
        free(spec);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    {
        ShHookBus bus;
        ShBattle *b = make_battle(&bus, 807u);
        int32_t c1 = add_ally(b, 10, 4, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, true, false, 0.0);
        ShCombatSystemsSpec *spec = alloc_spec();
        strcpy(spec->players[0].band_id, "band_chen");
        ShCombatSystemsCtx *ctx = sh_combat_systems_full_attach(b, NULL, spec);
        int32_t es = spawn_enemy_at(b, 5.0, 10.0, 5000.0, 100.0, 1500.0, 0.0, SH_MOTION_GROUND);
        ShHookCtx hc;
        sh_hook_ctx_init(&hc);
        hc.source_slot = c1; hc.target_slot = es; hc.amount = 500.0; hc.dmg_type = SH_DMG_PHYS;
        sh_hooks_emit(&bus, b, SH_HOOK_HIT, &hc);
        CHECK(hc.dmg_type == SH_DMG_ARTS);
        sh_combat_systems_full_detach(ctx);
        free(spec);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    {
        ShHookBus bus;
        ShBattle *b = make_battle(&bus, 808u);
        int32_t eg = add_ally(b, 10, 4, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, true, false, 0.0);
        ShCombatSystemsSpec *spec = alloc_spec();
        strcpy(spec->players[0].band_id, "band_clementia");
        spec->players[0].bonds[SH_FBOND_EGIR] = (ShPlayerBondSpec){ .active = true, .count = 3, .tier = 1, .layers = 5 };
        spec->units[0] = (ShCsysUnitSpec){ .unit_slot = eg, .bond_mask = SH_FBOND_BIT(SH_FBOND_EGIR), .tier = 6 };
        spec->unit_spec_count = 1;
        /* Also test treasure chest command mark payout on battle end */
        spec->cmd_marks[0] = (ShCmdMarkSpec){ .id = 1, .player_idx = 0, .kind = SH_CMDMARK_CHEST, .row = 12, .col = 5, .coin_reward = 7 };
        spec->cmd_mark_count = 1;
        ShCombatSystemsCtx *ctx = sh_combat_systems_full_attach(b, NULL, spec);
        sh_battle_start(b);
        sh_battle_step(b);
        b->units[eg].alive = false;
        emit_simple(&bus, b, SH_HOOK_DEATH, -1, eg, 0.0, SH_DMG_PHYS, NULL);
        CHECK(sh_csys_bond_layers(ctx, 0, SH_FBOND_EGIR) == 11);
        emit_simple(&bus, b, SH_HOOK_BATTLE_END, -1, -1, 0.0, SH_DMG_PHYS, NULL);
        CHECK(ctx->chest_coins_awarded == 7);
        sh_combat_systems_full_detach(ctx);
        free(spec);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }

    /* --- 9d. Mulberry rightmost column shield --- */
    {
        ShHookBus bus;
        ShBattle *b = make_battle(&bus, 809u);
        int32_t left_op  = add_ally(b, 10, 3, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, true, false, 0.0);
        int32_t right_op = add_ally(b, 10, 7, SH_DIR_RIGHT, 2000.0, 500.0, 200.0, 10.0, true, false, 0.0);
        ShCombatSystemsSpec *spec = alloc_spec();
        strcpy(spec->players[0].band_id, "band_mberry");
        ShCombatSystemsCtx *ctx = sh_combat_systems_full_attach(b, NULL, spec);
        sh_battle_start(b);
        sh_battle_step(b);
        CHECK(!ctx->units[left_op].mulberry_chosen);
        CHECK(ctx->units[right_op].mulberry_chosen);
        for (int32_t i = 0; i < 40 && ctx->shield_layers_added == 0; i++) {
            emit_simple(&bus, b, SH_HOOK_ATTACK, right_op, -1, 0.0, SH_DMG_PHYS, NULL);
        }
        CHECK(ctx->shield_layers_added >= 1);
        sh_combat_systems_full_detach(ctx);
        free(spec);
        sh_hooks_destroy(&bus);
        sh_battle_destroy(b);
    }
}

int main(void) {
    RUN_TEST(test_registries_and_data_audit);
    RUN_TEST(test_core_bonds_yan_sargon_victoria_kjerag);
    RUN_TEST(test_core_bonds_laterano_egir_siracusa_kazimierz);
    RUN_TEST(test_addon_bonds_complete);
    RUN_TEST(test_regulation_and_lethania_bonds);
    RUN_TEST(test_revive_and_fatal_priority_chains);
    RUN_TEST(test_items_full_triggers_and_batch);
    RUN_TEST(test_garrisons_full_triggers);
    RUN_TEST(test_bands_full_triggers);

    printf("ALL %d test_systems_full suites PASSED (%d assertions, bonds=%d, items=%d, garrisons=%d, bands=%d)\n",
           g_tests_passed, g_assertions,
           sh_bonds_full_registered_count(),
           sh_items_full_registered_count(),
           sh_garrisons_full_registered_count(),
           sh_bands_full_registered_count());
    return 0;
}
