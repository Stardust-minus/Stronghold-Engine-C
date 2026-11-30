/* test/c/test_kits.c — Pure C23 tests for Official Tokens Runtime,
 * Shared Kit Primitives & Official Operator Kit Registry */

#include "stronghold/sh_kits.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void sh_battle_kill_unit(ShBattle *b, int32_t unit_slot, int32_t killer_slot);

static int g_tests_passed = 0;

#define RUN_TEST(fn) do { \
    fn(); \
    g_tests_passed++; \
    printf("  [PASS] %s\n", #fn); \
} while (0)

#define NEAR(a, b, eps) (fabs((a) - (b)) <= (eps))

static ShBattle *make_open_battle(uint32_t seed, ShHookBus *bus) {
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
            t.special = (c == 12 && r == 5) ? SH_SPECIAL_END : SH_SPECIAL_NONE;
            sh_grid_set_tile(g, r, c, t);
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

static int32_t add_test_op(ShBattle *b, int32_t r, int32_t c, bool ground,
                           double max_hp, double atk, double def, ShDmgType dmg_type) {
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
    base.respawn_time = 70.0;

    ShAttackProfile prof;
    memset(&prof, 0, sizeof(prof));
    prof.dmg_type = (uint8_t)dmg_type;
    prof.ranged = !ground;
    prof.can_hit_fly = !ground;
    prof.max_targets = 1;
    prof.multi_hit = 1;
    prof.dmg_mul = 1.0;
    prof.splash_mul = 1.0;
    prof.elem_id = -1;

    static const int32_t k_range[18] = {
        -1, -1, -1, 0, -1, 1,
         0, -1,  0, 0,  0, 1,
         1, -1,  1, 0,  1, 1
    };
    return sh_battle_add_ally(b, 0, SH_KIND_OP, r, c, SH_DIR_RIGHT, ground,
                              &base, &prof, NULL, k_range, 9);
}

static void add_test_enemy(ShBattle *b, double time, int32_t r, int32_t c,
                           int32_t end_r, int32_t end_c,
                           double hp, double atk, double def,
                           double move_speed, ShMotion motion) {
    ShSpawnEntry sp;
    memset(&sp, 0, sizeof(sp));
    sp.time = time;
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
    sp.base.res = 0.0;
    sp.base.aspd = 100.0;
    sp.base.bat = 1.0;
    sp.base.move_speed = move_speed;
    sp.base.mass_level = 1.0;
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
 * Test 1: Official 22 Token Archetype Mapping
 * ========================================================================= */
static void test_official_22_token_ids(void) {
    static const char *const k_ids[22] = {
        "token_10000_silent_healrb", "token_10006_vodfox_doll",
        "token_10011_beewax_oblisk", "token_10012_rosmon_shield",
        "token_10015_dusk_drgn",     "token_10017_skadi2_dedant",
        "token_10019_nearl2_sword",  "token_10022_kazema_shadow",
        "token_10028_vigil_wolf",    "token_10030_mlyss_wtrman",
        "token_10031_swire2_gdtrap", "token_10039_ulpia_block",
        "token_10040_siege2_vlion",  "token_10041_cathy_catsld",
        "token_10056_angel2_target", "token_10057_svash2_eagle1",
        "token_10057_svash2_eagle2", "token_10057_svash2_eagle3",
        "token_10058_sbell2_icetgt", "enemy_9012_acloon",
        "char_605_cmedic",           "char_613_acmedc"
    };
    for (int i = 0; i < 22; i++) {
        ShTokenArchetype a = sh_token_archetype_from_id(k_ids[i]);
        assert(a != SH_TOK_NONE);
        ShTokenSpec sp;
        assert(sh_token_spec_from_official_id(&sp, k_ids[i]));
        assert(sp.archetype == a);
        assert(strcmp(sp.token_id, k_ids[i]) == 0);
        assert(sh_token_archetype_name(a) != NULL);
    }
    assert(sh_token_archetype_from_id("unknown_token") == SH_TOK_NONE);
}

/* =========================================================================
 * Test 2: Heal Drone (untargetable, AoE heal aura, timed expiry, persists on owner death)
 * ========================================================================= */
static void test_token_heal_drone(void) {
    ShHookBus bus;
    ShBattle *b = make_open_battle(101u, &bus);
    ShTokenManager tm;
    sh_tokens_init(&tm);
    sh_tokens_install(&tm, b, &bus);

    int32_t owner = add_test_op(b, 5, 4, false, 1500.0, 400.0, 150.0, SH_DMG_HEAL);
    int32_t ally  = add_test_op(b, 5, 5, true,  3000.0, 500.0, 300.0, SH_DMG_PHYS);
    sh_battle_start(b);

    /* Injure ally */
    b->units[ally].hp = 1000.0;

    ShTokenSpec sp;
    sh_token_spec_from_official_id(&sp, "token_10000_silent_healrb");
    sp.life_sec = 2.0;
    sp.aura_period = 0.5;
    sp.heal_amount = 200.0;
    int32_t drone = sh_token_spawn(&tm, b, owner, 0, 5, 6, SH_DIR_RIGHT, &sp);
    assert(drone >= 0);
    assert(b->units[drone].alive);

    const ShUnitStats *ds = sh_unit_stats_fast(b, &b->units[drone]);
    assert((ds->flags & SH_FLAG_UNTARGETABLE) != 0u);
    assert((ds->flags & SH_FLAG_INVULNERABLE) != 0u);
    assert((ds->flags & SH_FLAG_NO_HEAL) != 0u);

    /* Advance 1.1s -> at least 2 heal pulses (+400 HP) */
    sh_battle_advance(b, 33);
    assert(b->units[ally].hp >= 1399.0);
    assert(b->units[drone].alive);

    /* Kill owner -> Heal Drone stays alive (leaves_with_owner == false) */
    sh_battle_kill_unit(b, owner, -1);
    sh_tokens_on_owner_death(&tm, b, owner);
    assert(b->units[drone].alive);

    /* Advance past 2.0s lifetime -> drone expires cleanly */
    sh_battle_advance(b, 40);
    assert(!b->units[drone].alive);
    assert(tm.total_expired == 1u);

    sh_tokens_uninstall(&tm);
    sh_battle_destroy(b);
    sh_hooks_destroy(&bus);
}

/* =========================================================================
 * Test 3: Tactician Reinforcement, Deploy Limit & Deferred Docked Release
 * ========================================================================= */
static void test_token_melee_ranged_dock_and_limit(void) {
    ShHookBus bus;
    ShBattle *b = make_open_battle(102u, &bus);
    ShTokenManager tm;
    sh_tokens_init(&tm);
    sh_tokens_install(&tm, b, &bus);

    int32_t owner = add_test_op(b, 5, 3, false, 2000.0, 600.0, 200.0, SH_DMG_PHYS);

    /* Spawn a deferred docked melee reinforcement before battle start */
    ShTokenSpec sp;
    sh_token_spec_init(&sp, SH_TOK_SUMMON_MELEE);
    sp.copy_owner_stats = true;
    sp.owner_hp_scale = 0.8;
    sp.owner_atk_scale = 0.5;
    sp.defer_deploy = true;
    sp.respawn_on_owner_skill = true;
    sp.deploy_limit = 1;
    int32_t reinf = sh_token_spawn(&tm, b, owner, 0, 5, 5, SH_DIR_RIGHT, &sp);
    assert(reinf >= 0);

    sh_battle_start(b);
    /* Docked token stays off-field at battle start */
    assert(!b->units[reinf].alive);
    assert(!b->units[reinf].deployed);

    /* Owner casts skill -> releases docked reinforcement! */
    ShHookCtx sk;
    sh_hook_ctx_init(&sk);
    sk.unit_slot = owner;
    sk.source_slot = owner;
    sh_hooks_emit(&bus, b, SH_HOOK_SKILL_START, &sk);
    assert(b->units[reinf].alive);
    assert(NEAR(sh_unit_stats_fast(b, &b->units[reinf])->max_hp, 1600.0, 1e-6));
    assert(NEAR(sh_unit_stats_fast(b, &b->units[reinf])->atk, 300.0, 1e-6));

    /* Kill reinforcement, then owner skill respawns it! */
    sh_token_retreat(&tm, b, reinf, false);
    assert(!b->units[reinf].alive);
    sh_hooks_emit(&bus, b, SH_HOOK_SKILL_START, &sk);
    assert(b->units[reinf].alive);

    /* Spawn 2nd melee summon with deploy_limit=1 -> evicts 1st */
    sp.defer_deploy = false;
    int32_t second = sh_token_spawn(&tm, b, owner, 0, 5, 6, SH_DIR_RIGHT, &sp);
    assert(second >= 0);
    assert(b->units[second].alive);
    assert(!b->units[reinf].alive);

    /* Ranged Curse Doll debuff aura test */
    add_test_enemy(b, 0.0, 5, 7, 5, 12, 5000.0, 100.0, 500.0, 0.0, SH_MOTION_GROUND);
    ShTokenSpec doll_sp;
    sh_token_spec_from_official_id(&doll_sp, "token_10006_vodfox_doll");
    int32_t doll = sh_token_spawn(&tm, b, owner, 0, 5, 7, SH_DIR_RIGHT, &doll_sp);
    assert(doll >= 0);
    sh_battle_advance(b, 12);
    assert(b->enemy_count == 1);
    ShUnit *en = &b->units[b->enemy_slots[0]];
    assert(sh_unit_stats_fast(b, en)->def < 400.0); /* -30% DEF aura applied */

    sh_tokens_uninstall(&tm);
    sh_battle_destroy(b);
    sh_hooks_destroy(&bus);
}

/* =========================================================================
 * Test 4: Muelsyse Clone Copy (Chebyshev -> higher base ATK -> lower id + split)
 * ========================================================================= */
static void test_token_clone_copy_tiebreak(void) {
    ShHookBus bus;
    ShBattle *b = make_open_battle(103u, &bus);
    ShTokenManager tm;
    sh_tokens_init(&tm);
    sh_tokens_install(&tm, b, &bus);

    int32_t mlyss = add_test_op(b, 5, 2, false, 1500.0, 500.0, 150.0, SH_DMG_PHYS);
    /* Candidate A: dist 2, ATK 700, lower id */
    int32_t op_a  = add_test_op(b, 5, 7, false, 1800.0, 700.0, 180.0, SH_DMG_ARTS);
    /* Candidate B: dist 2, ATK 900 (higher base ATK -> beats A!) */
    int32_t op_b  = add_test_op(b, 3, 5, false, 2000.0, 900.0, 200.0, SH_DMG_PHYS);
    /* Candidate C: dist 2, ATK 900, higher id (loses to B by lower id!) */
    int32_t op_c  = add_test_op(b, 7, 5, false, 2000.0, 900.0, 200.0, SH_DMG_PHYS);
    /* Candidate D: dist 4, ATK 2000 (farther Chebyshev -> loses to dist 2!) */
    int32_t op_d  = add_test_op(b, 5, 9, true,  3000.0, 2000.0, 500.0, SH_DMG_PHYS);
    (void)op_a; (void)op_c; (void)op_d;

    sh_battle_start(b);

    ShTokenSpec sp;
    sh_token_spec_from_official_id(&sp, "token_10030_mlyss_wtrman");
    sp.auto_copy_on_deploy = false;
    int32_t tok = sh_token_spawn(&tm, b, mlyss, 0, 5, 5, SH_DIR_RIGHT, &sp);
    assert(tok >= 0);

    /* Distance from (5,5): mlyss=(5,2) excluded (owner); op_a=(5,7) d=2 atk=700;
     * op_b=(3,5) d=2 atk=900 id<op_c; op_c=(7,5) d=2 atk=900; op_d=(5,9) d=4 */
    int32_t picked = sh_token_pick_copy_target(b, tok);
    assert(picked == op_b);

    /* Apply copy -> 0.90x stats of op_b */
    assert(sh_token_manifold_copy(&tm, b, tok, picked));
    const ShUnitStats *ts = sh_unit_stats_fast(b, &b->units[tok]);
    assert(NEAR(ts->max_hp, 1800.0, 1e-6));
    assert(NEAR(ts->atk, 810.0, 1e-6));
    assert(NEAR(ts->def, 180.0, 1e-6));
    assert(!b->ally_ranges[b->units[tok].ally_idx].profile.no_attack);

    /* Now kill op_b -> next tie-break picks op_c (dist 2, ATK 900) over op_a (ATK 700) */
    sh_battle_kill_unit(b, op_b, -1);
    assert(sh_token_pick_copy_target(b, tok) == op_c);

    /* Verify ranged split clone spawns after split_every attacks */
    add_test_enemy(b, 0.0, 5, 6, 5, 12, 50000.0, 10.0, 0.0, 0.0, SH_MOTION_GROUND);
    sh_battle_advance(b, 200); /* > 5 attacks at 1.0s BAT */
    const ShTokenRuntime *rt = sh_token_find_runtime(&tm, tok);
    assert(rt != NULL && rt->splits_created >= 1u);

    sh_tokens_uninstall(&tm);
    sh_battle_destroy(b);
    sh_hooks_destroy(&bus);
}

/* =========================================================================
 * Test 5: Mine Trap (ground trigger, ignores fly/stealth, AoE dmg+status, self-destruct)
 * ========================================================================= */
static void test_token_mine_trap(void) {
    ShHookBus bus;
    ShBattle *b = make_open_battle(104u, &bus);
    ShTokenManager tm;
    sh_tokens_init(&tm);
    sh_tokens_install(&tm, b, &bus);

    int32_t owner = add_test_op(b, 4, 4, true, 2000.0, 500.0, 200.0, SH_DMG_PHYS);
    sh_battle_start(b);

    ShTokenSpec sp;
    sh_token_spec_init(&sp, SH_TOK_MINE_TRAP);
    sp.trap_atk_scale = 2.0;      /* 1000 phys dmg */
    sp.trap_blast_radius = 1.5;
    sp.trap_status = SH_STATUS_STUN;
    sp.trap_status_dur = 2.0;
    sp.trap_fragile_val = 0.25;
    sp.trap_fragile_dur = 4.0;
    sp.trap_double_after = 0.0;

    int32_t trap = sh_token_spawn(&tm, b, owner, 0, 5, 6, SH_DIR_RIGHT, &sp);
    assert(trap >= 0 && b->units[trap].alive);

    /* Flying enemy over trap tile does NOT trigger trap */
    add_test_enemy(b, 0.0, 5, 6, 5, 12, 5000.0, 50.0, 0.0, 0.0, SH_MOTION_FLY);
    sh_battle_advance(b, 5);
    assert(b->units[trap].alive);

    /* Ground enemy steps onto trap tile -> triggers AoE damage + stun + fragile + self-destruct! */
    add_test_enemy(b, b->time, 5, 6, 5, 12, 5000.0, 50.0, 0.0, 0.0, SH_MOTION_GROUND);
    sh_battle_advance(b, 5);

    assert(!b->units[trap].alive); /* self-destructed */
    assert(b->occ[5 * SH_COLS + 6] < 0);

    /* Find the ground enemy and verify damage + stun + fragile */
    bool found_ground = false;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        ShUnit *e = &b->units[b->enemy_slots[i]];
        if (e->motion == SH_MOTION_GROUND) {
            found_ground = true;
            assert(e->hp <= 4000.0 + 1e-6);
            const ShUnitStats *es = sh_unit_stats_fast(b, e);
            assert((es->flags & SH_FLAG_STUN) != 0u);
            assert(es->dmg_taken_mul > 1.2);
        }
    }
    assert(found_ground);

    sh_tokens_uninstall(&tm);
    sh_battle_destroy(b);
    sh_hooks_destroy(&bus);
}

/* =========================================================================
 * Test 6: Turret Summon (owner_range, buff sharing, SP forwarding)
 * ========================================================================= */
static void test_token_turret_summon(void) {
    ShHookBus bus;
    ShBattle *b = make_open_battle(105u, &bus);
    ShTokenManager tm;
    sh_tokens_init(&tm);
    sh_tokens_install(&tm, b, &bus);

    int32_t owner = add_test_op(b, 5, 3, false, 1800.0, 500.0, 150.0, SH_DMG_PHYS);
    /* Enable owner skill so SP forwarding can be verified */
    ShAllyRange *oar = &b->ally_ranges[b->units[owner].ally_idx];
    oar->skill.enabled = true;
    oar->skill.sp_cost = 20.0;
    oar->skill.init_sp = 0.0;
    oar->skill.sp_type = 1; /* onAttack */
    b->units[owner].has_skill = true;
    b->active_skill_allies++;

    sh_battle_start(b);

    /* Buff owner ATK +50% and ASPD +40 */
    ShBuff ob;
    memset(&ob, 0, sizeof(ob));
    ob.key_hash = sh_key_hash("owner:boost");
    ob.duration = 20.0;
    ob.time_left = 20.0;
    ob.stacks = 1;
    ob.max_stacks = 1;
    ob.add_mask = (1u << SH_ADD_ATK_PCT) | (1u << SH_ADD_ASPD);
    ob.add_vals[SH_ADD_ATK_PCT] = 0.50;
    ob.add_vals[SH_ADD_ASPD] = 40.0;
    sh_unit_add_buff(b, &b->units[owner], &ob);

    ShTokenSpec sp;
    sh_token_spec_init(&sp, SH_TOK_TURRET_SUMMON);
    sp.owner_range = true;
    sp.share_owner_buffs = true;
    sp.sp_on_attack_to_owner = 2.0;
    sp.base.atk = 400.0;

    int32_t turret = sh_token_spawn(&tm, b, owner, 0, 5, 5, SH_DIR_RIGHT, &sp);
    assert(turret >= 0);
    assert(b->ally_ranges[b->units[turret].ally_idx].rel_range_count == oar->rel_range_count);

    add_test_enemy(b, 0.0, 5, 6, 5, 12, 10000.0, 10.0, 0.0, 0.0, SH_MOTION_GROUND);
    sh_battle_advance(b, 45);

    const ShUnitStats *ts = sh_unit_stats_fast(b, &b->units[turret]);
    assert(ts->atk > 550.0);  /* 400 * 1.5 = 600 */
    assert(ts->aspd > 130.0); /* 100 + 40 = 140 */
    assert(b->units[turret].stat_attacks >= 1);
    assert(oar->skill.sp >= 2.0);

    sh_tokens_uninstall(&tm);
    sh_battle_destroy(b);
    sh_hooks_destroy(&bus);
}

/* =========================================================================
 * Test 7: Vigil Wolf Pack (shadows, fatal absorb, tactical point, return)
 * ========================================================================= */
static void test_token_vigil_wolf(void) {
    ShHookBus bus;
    ShBattle *b = make_open_battle(106u, &bus);
    ShTokenManager tm;
    sh_tokens_init(&tm);
    sh_tokens_install(&tm, b, &bus);

    int32_t vigil = add_test_op(b, 5, 3, false, 1600.0, 550.0, 180.0, SH_DMG_PHYS);
    sh_battle_start(b);

    ShTokenSpec sp;
    sh_token_spec_from_official_id(&sp, "token_10028_vigil_wolf");
    sp.wolf_init_shadows = 2;
    sp.wolf_max_shadows = 3;
    sp.wolf_interval = 2.0;

    int32_t wolf = sh_token_spawn(&tm, b, vigil, 0, 5, 5, SH_DIR_RIGHT, &sp);
    assert(wolf >= 0);
    assert(sh_token_wolf_shadows(&tm, wolf) == 2);
    assert(sh_unit_stats_fast(b, &b->units[wolf])->block_cnt == 2);
    assert(b->ally_ranges[b->units[wolf].ally_idx].profile.multi_hit == 2);

    /* Advance 2.1s -> grows to 3 shadows! */
    sh_battle_advance(b, 64);
    assert(sh_token_wolf_shadows(&tm, wolf) == 3);
    assert(sh_unit_stats_fast(b, &b->units[wolf])->block_cnt == 3);
    assert(b->ally_ranges[b->units[wolf].ally_idx].profile.multi_hit == 3);

    /* Fatal blow #1 via SH_HOOK_FATAL -> prevented, drops to 2 shadows, full HP */
    b->units[wolf].hp = 10.0;
    ShHookCtx fctx;
    sh_hook_ctx_init(&fctx);
    fctx.unit_slot = wolf;
    sh_hooks_emit(&bus, b, SH_HOOK_FATAL, &fctx);
    assert(fctx.prevented);
    assert(sh_token_wolf_shadows(&tm, wolf) == 2);
    assert(NEAR(b->units[wolf].hp, sh_unit_stats_fast(b, &b->units[wolf])->max_hp, 1e-6));

    /* Fatal blow #2 via native battle kill -> tick revives wolf at 1 shadow! */
    sh_battle_kill_unit(b, wolf, -1);
    sh_battle_advance(b, 1);
    assert(b->units[wolf].alive);
    assert(sh_token_wolf_shadows(&tm, wolf) == 1);

    /* Fatal blow #3 on last shadow -> enters Tactical Point form */
    sh_battle_kill_unit(b, wolf, -1);
    sh_battle_advance(b, 1);
    assert(!b->units[wolf].alive);
    assert(sh_token_wolf_in_tactical(&tm, wolf));
    assert(sh_token_wolf_shadows(&tm, wolf) == 0);

    /* Return immediately via sh_token_wolf_return_now -> back with 1 shadow & full HP */
    assert(sh_token_wolf_return_now(&tm, b, wolf));
    assert(b->units[wolf].alive);
    assert(!sh_token_wolf_in_tactical(&tm, wolf));
    assert(sh_token_wolf_shadows(&tm, wolf) == 1);

    sh_tokens_uninstall(&tm);
    sh_battle_destroy(b);
    sh_hooks_destroy(&bus);
}

/* =========================================================================
 * Test 8: Yan Guard (30% summed Yan HP/ATK, 3-target burn, elem fragile aura)
 * ========================================================================= */
static void test_token_yan_guard(void) {
    ShHookBus bus;
    ShBattle *b = make_open_battle(107u, &bus);
    ShTokenManager tm;
    sh_tokens_init(&tm);
    sh_tokens_install(&tm, b, &bus);

    sh_battle_start(b);

    /* 6-Yan summed HP = 20000, ATK = 4000 -> +6000 HP (18000), +1200 ATK (1800); 9-Yan 1.5x ATK, 0.1x taken */
    int32_t yan = sh_token_spawn_yan_guard(&tm, b, 0, 20000.0, 4000.0, 1.5, 0.1, 5, 4);
    assert(yan >= 0);
    const ShUnitStats *ys = sh_unit_stats_fast(b, &b->units[yan]);
    assert(NEAR(ys->max_hp, 18000.0, 1e-6));
    assert(NEAR(ys->atk, 2700.0, 1e-6)); /* (600 + 1200) * 1.5 */
    assert(NEAR(ys->dmg_taken_mul, 0.1, 1e-6));
    assert(b->units[yan].motion == SH_MOTION_FLY);
    assert(b->ally_ranges[b->units[yan].ally_idx].profile.max_targets == 3);

    /* Element damage immunity check via SH_HOOK_ELEMENT_HIT */
    ShHookCtx ectx;
    sh_hook_ctx_init(&ectx);
    ectx.target_slot = yan;
    ectx.elem_id = SH_ELEM_BURN;
    ectx.amount = 500.0;
    sh_hooks_emit(&bus, b, SH_HOOK_ELEMENT_HIT, &ectx);
    assert(ectx.cancel);

    /* Spawn 3 enemies near (5, 5) -> Yan Guard hovers, applies elem fragile + 3-target burn */
    add_test_enemy(b, 0.0, 5, 5, 5, 12, 20000.0, 10.0, 0.0, 0.0, SH_MOTION_GROUND);
    add_test_enemy(b, 0.0, 4, 5, 4, 12, 20000.0, 10.0, 0.0, 0.0, SH_MOTION_GROUND);
    add_test_enemy(b, 0.0, 6, 5, 6, 12, 20000.0, 10.0, 0.0, 0.0, SH_MOTION_GROUND);
    sh_battle_advance(b, 60); /* 2.0s */

    const ShTokenRuntime *yrt = sh_token_find_runtime(&tm, yan);
    assert(yrt != NULL);
    assert(yrt->aura_pulses >= 1u);
    assert(yrt->yan_burn_procs >= 3u);

    int32_t burned = 0, fragile = 0;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        ShUnit *e = &b->units[b->enemy_slots[i]];
        if (e->elem[SH_ELEM_BURN] > 0.0) burned++;
        if (sh_unit_stats_fast(b, e)->elemental_taken_mul > 1.1) fragile++;
    }
    assert(burned == 3);
    assert(fragile >= 1);

    sh_tokens_uninstall(&tm);
    sh_battle_destroy(b);
    sh_hooks_destroy(&bus);
}

/* =========================================================================
 * Test 9: SH_HOOK_SUMMON_KILL Forwarding & Owner-Death Cleanup
 * ========================================================================= */
typedef struct SummonKillProbe {
    int32_t count;
    int32_t last_token;
    int32_t last_owner;
} SummonKillProbe;

static void probe_summon_kill(ShBattle *b, ShHookCtx *ctx, void *ud) {
    (void)b;
    SummonKillProbe *p = (SummonKillProbe *)ud;
    p->count++;
    p->last_token = ctx->source_slot;
    p->last_owner = ctx->credit_slot;
}

static void test_summon_kill_and_owner_death_cleanup(void) {
    ShHookBus bus;
    ShBattle *b = make_open_battle(108u, &bus);
    ShTokenManager tm;
    sh_tokens_init(&tm);
    sh_tokens_install(&tm, b, &bus);

    SummonKillProbe probe = { 0, -1, -1 };
    sh_hooks_on(&bus, SH_HOOK_SUMMON_KILL, probe_summon_kill, &probe, 0, -1, false);

    int32_t owner = add_test_op(b, 5, 2, false, 1500.0, 500.0, 150.0, SH_DMG_ARTS);
    sh_battle_start(b);

    ShTokenSpec drag_sp;
    sh_token_spec_from_official_id(&drag_sp, "token_10015_dusk_drgn");
    drag_sp.base.atk = 1000.0;
    int32_t drag = sh_token_spawn(&tm, b, owner, 0, 5, 5, SH_DIR_RIGHT, &drag_sp);
    assert(drag >= 0);

    ShTokenSpec drone_sp;
    sh_token_spec_from_official_id(&drone_sp, "token_10000_silent_healrb");
    int32_t drone = sh_token_spawn(&tm, b, owner, 0, 5, 4, SH_DIR_RIGHT, &drone_sp);
    assert(drone >= 0);

    /* Low-HP enemy killed by dragon -> forwards SH_HOOK_SUMMON_KILL to owner! */
    add_test_enemy(b, 0.0, 5, 5, 5, 12, 100.0, 10.0, 0.0, 0.0, SH_MOTION_GROUND);
    sh_battle_advance(b, 15);
    assert(probe.count >= 1);
    assert(probe.last_token == drag);
    assert(probe.last_owner == owner);

    /* Owner dies natively -> dragon retreats (leaves_with_owner=true), heal drone survives! */
    sh_battle_kill_unit(b, owner, -1);
    sh_battle_advance(b, 1);
    assert(!b->units[drag].alive);
    assert(b->units[drone].alive);
    assert(tm.total_owner_cleanups >= 1u);

    sh_tokens_uninstall(&tm);
    sh_battle_destroy(b);
    sh_hooks_destroy(&bus);
}

/* =========================================================================
 * Test 10: Shared Kit Primitives (tiles, AoE, pull/push, multi-hit, crit, hold_protect)
 * ========================================================================= */
static void test_shared_kit_primitives(void) {
    ShHookBus bus;
    ShBattle *b = make_open_battle(777u, &bus);

    int32_t op   = add_test_op(b, 5, 5, true,  2000.0, 500.0, 200.0, SH_DMG_PHYS);
    int32_t ally = add_test_op(b, 5, 4, true,  2000.0, 400.0, 200.0, SH_DMG_PHYS);
    sh_battle_start(b);

    /* 1. sh_kit_best_free_tile nearest vs farthest */
    int32_t nr = -1, nc = -1, fr = -1, fc = -1;
    assert(sh_kit_best_free_tile(b, 5, 5, false, true, false, 3, &nr, &nc));
    assert(sh_kit_best_free_tile(b, 5, 5, false, true, true, 3, &fr, &fc));
    assert(sh_hypot_fast((double)(nc - 5), (double)(nr - 5)) <
           sh_hypot_fast((double)(fc - 5), (double)(fr - 5)));

    /* 2. AoE damage / status / element */
    add_test_enemy(b, 0.0, 5, 6, 5, 12, 3000.0, 10.0, 0.0, 0.0, SH_MOTION_GROUND);
    add_test_enemy(b, 0.0, 6, 5, 6, 12, 3000.0, 10.0, 0.0, 0.0, SH_MOTION_GROUND);
    sh_battle_advance(b, 1);
    assert(b->enemy_count == 2);

    int32_t hits = 0;
    double dealt = sh_kit_aoe_damage(b, op, 5.0, 5.0, 1.5, false, 400.0, SH_DMG_TRUE, true, false, 0, &hits);
    assert(hits == 2);
    assert(NEAR(dealt, 800.0, 1e-6));

    int32_t st_n = sh_kit_aoe_status(b, op, 5.0, 5.0, 1.5, false, SH_STATUS_FRAGILE, 3.0, 0.30, true, 0);
    assert(st_n == 2);

    int32_t el_n = sh_kit_aoe_element(b, op, 5.0, 5.0, 1.5, false, SH_ELEM_BURN, 300.0, true, 0);
    assert(el_n == 2);
    assert(b->units[b->enemy_slots[0]].elem[SH_ELEM_BURN] >= 300.0);

    /* 3. AoE heal with overheal shield */
    b->units[ally].hp = 1800.0;
    int32_t healed_n = 0;
    sh_kit_aoe_heal(b, op, 5.0, 5.0, 1.5, false, 500.0, true, 10.0, true, 0, &healed_n);
    assert(healed_n == 1);
    assert(NEAR(b->units[ally].hp, 2000.0, 1e-6));
    assert(sh_unit_stats(b, &b->units[ally])->shield >= 299.0);

    /* 4. Push away & pull toward */
    int32_t e0 = b->enemy_slots[0];
    b->units[e0].x = 7.0;
    b->units[e0].y = 5.0;
    b->units[e0].blocked_by = -1;
    double pushed = sh_kit_push_away(b, op, e0, 3, true, false);
    assert(pushed > 0.5);
    double after_push_x = b->units[e0].x;
    assert(after_push_x > 7.5);
    double pulled = sh_kit_pull_toward(b, op, e0, 3, SH_PULL_STOP_RADIUS);
    assert(pulled > 0.5);
    assert(b->units[e0].x < after_push_x - 0.4);

    /* 5. Multi-hit & deterministic crit roll */
    int32_t landed = 0;
    double mh = sh_kit_multi_hit(b, op, e0, 4, 250.0, SH_DMG_TRUE, 1.0, 0.0, 0.0, 0.0, 0.0, &landed);
    assert(landed == 4);
    assert(mh >= 1000.0);

    sh_rng_init(&b->rng, 424242u);
    int32_t crits1 = 0;
    for (int i = 0; i < 64; i++) if (sh_kit_crit_roll(b, 0.5, 2.0) > 1.5) crits1++;
    sh_rng_init(&b->rng, 424242u);
    int32_t crits2 = 0;
    for (int i = 0; i < 64; i++) if (sh_kit_crit_roll(b, 0.5, 2.0) > 1.5) crits2++;
    assert(crits1 == crits2 && crits1 > 10 && crits1 < 54);

    /* 6. Cleanse abnormal + apply_protect strongest wins */
    sh_unit_apply_status(b, &b->units[ally], SH_STATUS_STUN, 5.0, 0.0, -1);
    sh_unit_apply_status(b, &b->units[ally], SH_STATUS_COLD, 5.0, 0.0, -1);
    assert(sh_kit_cleanse_abnormal(b, ally) == 2);
    assert((sh_unit_stats(b, &b->units[ally])->flags & (SH_FLAG_STUN | SH_FLAG_COLD)) == 0u);

    sh_kit_apply_protect(b, ally, 0.25, 5.0, op);
    sh_kit_apply_protect(b, ally, 0.10, 5.0, op);
    assert(NEAR(sh_unit_stats(b, &b->units[ally])->phys_taken_mul, 0.75, 1e-6));

    /* 7. Undying sh_kit_hold_protect prevents fatal death and optionally retreats on end */
    ShHoldProtect hp_st;
    memset(&hp_st, 0, sizeof(hp_st));
    assert(sh_kit_hold_protect(b, &bus, &hp_st, op, 1.0, true));

    ShHookCtx fctx;
    sh_hook_ctx_init(&fctx);
    fctx.unit_slot = op;
    b->units[op].hp = 0.0;
    sh_hooks_emit(&bus, b, SH_HOOK_FATAL, &fctx);
    assert(fctx.prevented);
    assert(NEAR(b->units[op].hp, 1.0, 1e-6));
    assert(hp_st.saves == 1u);

    /* Native kill during hold_protect also revived at HP=1 until duration ends */
    sh_battle_kill_unit(b, op, -1);
    sh_battle_advance(b, 10); /* ~0.33s < 1.0s */
    assert(b->units[op].alive);
    assert(hp_st.saves >= 2u);

    /* Advance past 1.0s -> retreat_on_end kills unit cleanly */
    sh_battle_advance(b, 30);
    assert(!b->units[op].alive);
    assert(!hp_st.active);

    sh_battle_destroy(b);
    sh_hooks_destroy(&bus);
}

/* =========================================================================
 * Test 11: Official Kit Registry (28 Native Archetypes + DSL -> Native -> Generic)
 * ========================================================================= */
static void test_kit_registry_and_resolution_order(void) {
    ShKitRegistry reg;
    sh_kit_registry_init_official(&reg);
    assert(reg.count >= 60);

    /* Verify all 28 archetypes are registered */
    bool seen[SH_KIT_ARCH_COUNT];
    memset(seen, 0, sizeof(seen));
    for (int32_t i = 0; i < SH_KIT_REG_CAP; i++) {
        if (reg.entries[i].occupied) {
            assert(reg.entries[i].archetype > SH_KIT_ARCH_NONE &&
                   reg.entries[i].archetype < SH_KIT_ARCH_COUNT);
            seen[reg.entries[i].archetype] = true;
        }
    }
    for (int32_t a = 1; a < SH_KIT_ARCH_COUNT; a++) {
        assert(seen[a]);
        assert(sh_kit_archetype_name((ShKitArchetypeId)a) != NULL);
    }

    /* Verify _a / _b normalization and char_id fallback */
    const ShKitRegEntry *e1 = sh_kit_registry_lookup(&reg, "chess_char_6_11_a", NULL);
    const ShKitRegEntry *e2 = sh_kit_registry_lookup(&reg, "chess_char_6_11_b", NULL);
    const ShKitRegEntry *e3 = sh_kit_registry_lookup(&reg, "unknown_chess", "char_249_mlyss");
    assert(e1 && e2 && e3);
    assert(e1->archetype == SH_KIT_ARCH_TACTICIAN_CLONE);
    assert(e2->archetype == SH_KIT_ARCH_TACTICIAN_CLONE);
    assert(e3->archetype == SH_KIT_ARCH_TACTICIAN_CLONE);

    /* Test full resolution order: DSL -> Native -> Generic in live battle */
    ShHookBus bus;
    ShBattle *b = make_open_battle(202u, &bus);
    ShTokenManager tm;
    sh_tokens_init(&tm);
    sh_tokens_install(&tm, b, &bus);

    int32_t op_dsl    = add_test_op(b, 3, 4, true,  2000.0, 500.0, 200.0, SH_DMG_PHYS);
    int32_t op_native = add_test_op(b, 5, 4, true,  2000.0, 600.0, 200.0, SH_DMG_PHYS);
    int32_t op_gen    = add_test_op(b, 6, 4, false, 1500.0, 450.0, 150.0, SH_DMG_ARTS);

    /* 1. DSL overrides even a registered chess_id! */
    ShDslProgram prog;
    sh_dsl_program_init(&prog, "custom_override");
    int16_t v_amt = sh_dsl_val_const(&prog, 50.0);
    ShDslAction act;
    memset(&act, 0, sizeof(act));
    act.op = SH_DSL_ACT_DEAL_DAMAGE;
    act.target = SH_DSL_TGT_NEAREST_ENEMY;
    act.amount_val = v_amt;
    act.duration_val = -1;
    act.extra_val = -1;
    act.dmg_type = SH_DMG_TRUE;
    act.then_start = -1;
    int16_t aidx = sh_dsl_add_action(&prog, &act);
    ShDslRule rule;
    memset(&rule, 0, sizeof(rule));
    rule.trigger = SH_DSL_TRIG_TICK;
    rule.interval = 0.5;
    rule.action_start = aidx;
    rule.action_count = 1;
    sh_dsl_add_rule(&prog, &rule);

    ShKitInstance k_dsl, k_nat, k_gen;
    ShKitResolveOpts o1;
    memset(&o1, 0, sizeof(o1));
    o1.chess_id = "chess_char_1_08_a";
    o1.dsl_prog = &prog;
    assert(sh_kit_resolve_and_install(&k_dsl, &reg, b, &bus, op_dsl, &o1));
    assert(k_dsl.source == SH_KIT_SRC_DSL);

    /* 2. Native kit (Texas DP Vanguard) */
    ShBlackboard bb_nat;
    sh_bb_init(&bb_nat);
    sh_bb_set(&bb_nat, "sp_cost", 4.0);
    sh_bb_set(&bb_nat, "init_sp", 4.0);
    sh_bb_set(&bb_nat, "cost", 12.0);
    ShKitResolveOpts o2;
    memset(&o2, 0, sizeof(o2));
    o2.chess_id = "chess_char_1_08_a";
    o2.skill_bb = &bb_nat;
    o2.tokens = &tm;
    assert(sh_kit_resolve_and_install(&k_nat, &reg, b, &bus, op_native, &o2));
    assert(k_nat.source == SH_KIT_SRC_NATIVE);
    assert(k_nat.archetype == SH_KIT_ARCH_DP_VANGUARD);

    /* 3. Unregistered chess_id falls back cleanly to sh_generic_kit_install + talents */
    ShBlackboard bb_gen, tal_gen;
    sh_bb_init(&bb_gen);
    sh_bb_set(&bb_gen, "sp_cost", 5.0);
    sh_bb_set(&bb_gen, "init_sp", 5.0);
    sh_bb_set(&bb_gen, "duration", 5.0);
    sh_bb_set(&bb_gen, "atk", 0.50);
    sh_bb_init(&tal_gen);
    sh_bb_set(&tal_gen, "attack_speed", 20.0);

    ShKitResolveOpts o3;
    memset(&o3, 0, sizeof(o3));
    o3.chess_id = "chess_char_9_99_a";
    o3.char_id = "char_999_unregistered";
    o3.subprof = SH_SUBPROF_CHAIN;
    o3.skill_bb = &bb_gen;
    o3.talents = &tal_gen;
    o3.talent_count = 1;
    assert(sh_kit_resolve_and_install(&k_gen, &reg, b, &bus, op_gen, &o3));
    assert(k_gen.source == SH_KIT_SRC_GENERIC);
    assert(sh_unit_stats(b, &b->units[op_gen])->aspd >= 119.0);

    add_test_enemy(b, 0.0, 5, 5, 5, 12, 8000.0, 10.0, 0.0, 0.0, SH_MOTION_GROUND);
    sh_battle_start(b);
    sh_battle_advance(b, 40);

    assert(k_nat.skill_casts >= 1u);
    assert(k_nat.dp_generated >= 12.0);
    assert(b->players[0].dp >= 32.0);
    assert(k_gen.generic_kit.skill_rt.active);

    sh_kit_uninstall(&k_dsl);
    sh_kit_uninstall(&k_nat);
    sh_kit_uninstall(&k_gen);
    sh_tokens_uninstall(&tm);
    sh_battle_destroy(b);
    sh_hooks_destroy(&bus);
}

/* =========================================================================
 * Test 12: Live Battle Simulation Across Summoner, Elemental, Undying & Cleanse Kits
 * ========================================================================= */
static void test_live_battle_native_kits_integration(void) {
    ShKitRegistry reg;
    sh_kit_registry_init_official(&reg);

    ShHookBus bus;
    ShBattle *b = make_open_battle(303u, &bus);
    ShTokenManager tm;
    sh_tokens_init(&tm);
    sh_tokens_install(&tm, b, &bus);

    int32_t mlyss  = add_test_op(b, 2, 4, false, 1500.0, 500.0, 150.0, SH_DMG_PHYS);
    int32_t yu     = add_test_op(b, 5, 5, true,  3000.0, 700.0, 400.0, SH_DMG_ARTS);
    int32_t lumen  = add_test_op(b, 4, 3, false, 1600.0, 500.0, 150.0, SH_DMG_HEAL);
    int32_t surtr  = add_test_op(b, 6, 5, true,  2500.0, 800.0, 300.0, SH_DMG_ARTS);
    int32_t lemuen = add_test_op(b, 1, 2, false, 1400.0, 900.0, 120.0, SH_DMG_PHYS);

    ShBlackboard fast_bb;
    sh_bb_init(&fast_bb);
    sh_bb_set(&fast_bb, "sp_cost", 3.0);
    sh_bb_set(&fast_bb, "init_sp", 3.0);
    sh_bb_set(&fast_bb, "duration", 5.0);

    ShKitInstance km, ky, kl, ks, klem;
    ShKitResolveOpts opts;
    memset(&opts, 0, sizeof(opts));
    opts.skill_bb = &fast_bb;
    opts.tokens = &tm;

    opts.chess_id = "chess_char_6_11_a"; /* Muelsyse */
    assert(sh_kit_resolve_and_install(&km, &reg, b, &bus, mlyss, &opts));
    opts.chess_id = "chess_char_6_03_a"; /* Yu */
    assert(sh_kit_resolve_and_install(&ky, &reg, b, &bus, yu, &opts));
    opts.chess_id = "chess_char_6_14_a"; /* Lumen */
    assert(sh_kit_resolve_and_install(&kl, &reg, b, &bus, lumen, &opts));
    opts.chess_id = "chess_char_5_07_a"; /* Surtr */
    assert(sh_kit_resolve_and_install(&ks, &reg, b, &bus, surtr, &opts));
    opts.chess_id = "chess_char_6_01_a"; /* Lemuen (global sniper) */
    assert(sh_kit_resolve_and_install(&klem, &reg, b, &bus, lemuen, &opts));

    /* Spawn far enemy (for Lemuen global sniper) and close enemy (for Yu burn + Surtr) */
    add_test_enemy(b, 0.0, 5, 6,  5, 12, 15000.0, 100.0, 100.0, 0.0, SH_MOTION_GROUND);
    add_test_enemy(b, 0.0, 8, 11, 8, 12, 15000.0, 100.0, 100.0, 0.0, SH_MOTION_GROUND);

    sh_battle_start(b);
    /* Stun Yu so Lumen's cleanse triggers */
    sh_unit_apply_status(b, &b->units[yu], SH_STATUS_STUN, 10.0, 0.0, -1);

    sh_battle_advance(b, 45); /* 1.5s */

    assert(km.tokens_spawned >= 1u);   /* Muelsyse spawned Manifold */
    assert(kl.cleanses >= 1u);         /* Lumen cleansed Yu's stun */
    assert(ky.elem_procs >= 1u);       /* Yu applied AoE burn */
    assert(ks.hold_protect.active);    /* Surtr activated undying hold */
    assert(klem.extra_hits >= 1u);     /* Lemuen hit far enemy globally */

    /* Simulate 282-chess zero-error resolution sweep */
    ShKitInstance sweep;
    for (int i = 0; i < 282; i++) {
        char cid[32];
        snprintf(cid, sizeof(cid), "chess_char_%d_%02d_%c",
                 (i % 6) + 1, (i / 6) % 25 + 1, (i & 1) ? 'b' : 'a');
        ShKitResolveOpts so;
        memset(&so, 0, sizeof(so));
        so.chess_id = cid;
        so.skill_bb = &fast_bb;
        so.tokens = &tm;
        assert(sh_kit_resolve_and_install(&sweep, &reg, b, &bus, yu, &so));
        assert(sweep.source == SH_KIT_SRC_NATIVE || sweep.source == SH_KIT_SRC_GENERIC);
        sh_kit_uninstall(&sweep);
    }

    sh_kit_uninstall(&km);
    sh_kit_uninstall(&ky);
    sh_kit_uninstall(&kl);
    sh_kit_uninstall(&ks);
    sh_kit_uninstall(&klem);
    sh_tokens_uninstall(&tm);
    sh_battle_destroy(b);
    sh_hooks_destroy(&bus);
}

int main(void) {
    printf("=== Stronghold Pure-C23 Tokens & Operator Kits Tests ===\n");
    RUN_TEST(test_official_22_token_ids);
    RUN_TEST(test_token_heal_drone);
    RUN_TEST(test_token_melee_ranged_dock_and_limit);
    RUN_TEST(test_token_clone_copy_tiebreak);
    RUN_TEST(test_token_mine_trap);
    RUN_TEST(test_token_turret_summon);
    RUN_TEST(test_token_vigil_wolf);
    RUN_TEST(test_token_yan_guard);
    RUN_TEST(test_summon_kill_and_owner_death_cleanup);
    RUN_TEST(test_shared_kit_primitives);
    RUN_TEST(test_kit_registry_and_resolution_order);
    RUN_TEST(test_live_battle_native_kits_integration);
    printf("=== ALL %d KIT & TOKEN TESTS PASSED ===\n", g_tests_passed);
    return 0;
}
