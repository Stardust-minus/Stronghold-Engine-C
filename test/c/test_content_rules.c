/* test/c/test_content_rules.c — Comprehensive unit tests for Pure-C23 Official Content Rules:
 * Enemies, Bosses, Core/Addon Bonds, Battle Items, Garrisons, Bands & Tactical Choices. */

#include "stronghold/sh_content_rules.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void sh_battle_kill_unit(ShBattle *b, int32_t unit_slot, int32_t killer_slot);

static int g_tests_passed = 0;

#define RUN_TEST(fn) do { fn(); g_tests_passed++; } while (0)
#define APPROX(a, b, eps) (fabs((a) - (b)) <= (eps))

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

static ShBattle *make_battle(ShHookBus *bus, bool shared_boss, double boss_hp) {
    ShBattleConfig cfg;
    sh_battle_config_default(&cfg);
    cfg.seed = 12345u;
    cfg.time_limit = 180.0;
    cfg.auto_finish = false;
    cfg.has_shared_boss = shared_boss;
    cfg.shared_boss_hp = boss_hp;
    cfg.shared_boss_max_hp = boss_hp;
    ShBattle *b = sh_battle_create(&cfg);
    assert(b != NULL);
    sh_grid_load_default_rows(sh_battle_grid_mut(b), TEST_ROWS, SH_ROWS);
    sh_grid_finalize_tiles(sh_battle_grid_mut(b));
    assert(sh_battle_add_player(b, 0, 0, false, false) == 0);
    sh_hooks_init(bus);
    sh_battle_attach_hooks(b, bus);
    return b;
}

static int32_t add_ally(ShBattle *b, int32_t r, int32_t c, double hp, double atk, double def, double res,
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
        sk.sp_cost = 20.0;
        sk.init_sp = init_sp;
        sk.duration = 10.0;
    }
    int32_t range_rc[] = { 0, 0, 0, 1, 0, 2 };
    int32_t slot = sh_battle_add_ally(b, 0, SH_KIND_OP, r, c, SH_DIR_RIGHT, ground, &ub, &prof,
                                      with_skill ? &sk : NULL, range_rc, 3);
    assert(slot >= 0);
    return slot;
}

static int32_t spawn_enemy_at(ShBattle *b, int32_t def_id, double x, double y,
                              double hp, double atk, double def, double res,
                              ShMotion motion, ShEnemyRank rank, bool is_boss) {
    ShSpawnEntry sp;
    memset(&sp, 0, sizeof(sp));
    sp.time = b->time;
    sp.player_idx = 0;
    sp.def_id = def_id;
    sp.x = x;
    sp.y = y;
    sp.motion = (uint8_t)motion;
    sp.is_boss = is_boss;
    sp.precounted = true;
    sp.block_weight = 1;
    sp.lpr = 1;
    sp.base = (ShUnitBase){
        .max_hp = hp, .atk = atk, .def = def, .res = res,
        .aspd = 100.0, .bat = 1.5, .move_speed = 0.0,
        .mass_level = 1.0, .rank = (uint8_t)rank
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
    int32_t before = b->unit_count;
    sh_battle_step(b);
    assert(b->unit_count > before);
    int32_t slot = b->unit_count - 1;
    b->units[slot].x = x;
    b->units[slot].y = y;
    b->units[slot].tile_r = (int16_t)y;
    b->units[slot].tile_c = (int16_t)x;
    return slot;
}

/* =========================================================================
 * TEST 1: Enemy Reborn (kill prio 1000) hides first kill, invuln + Form 2
 * ========================================================================= */

static int g_lower_kill_fired = 0;
static void lower_prio_kill_spy(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    (void)b; (void)ctx; (void)user_ctx;
    g_lower_kill_fired++;
}

static void test_enemy_reborn_prio1000(void) {
    ShHookBus bus;
    ShBattle *b = make_battle(&bus, false, 0.0);
    ShEnemyRulesCtx *er = (ShEnemyRulesCtx *)calloc(1, sizeof(*er));
    assert(er != NULL);
    sh_enemy_rules_init(er);

    ShEnemyAbility ab;
    sh_enemy_ability_default(&ab);
    ab.flags = SH_EAB_REBORN;
    ab.reborn_dur = 2.0;
    ab.reborn_hp_ratio = 1.0;
    ab.reborn_invuln_dur = 1.0;
    ab.reborn_atk_pct = 0.50;
    ab.reborn_hp_pct = 0.25;
    assert(sh_enemy_rules_register_def(er, 101, &ab));

    sh_content_install_enemies(b, er);
    g_lower_kill_fired = 0;
    sh_hooks_on(&bus, SH_HOOK_KILL, lower_prio_kill_spy, NULL, 100, -1, false);

    int32_t eslot = spawn_enemy_at(b, 101, 6.0, 10.0, 1000.0, 200.0, 50.0, 10.0,
                                   SH_MOTION_GROUND, SH_RANK_ELITE, false);
    ShUnit *e = &b->units[eslot];
    assert(er->has_slot_ab[eslot]);

    /* First KO -> reborn intercepts at prio 1000 and stops propagation! */
    e->hp = 0.0;
    ShHookCtx kctx;
    sh_hook_ctx_init(&kctx);
    kctx.target_slot = eslot;
    sh_hooks_emit(&bus, b, SH_HOOK_KILL, &kctx);

    assert(kctx.prevented == true);
    assert(kctx.stop_propagation == true);
    assert(g_lower_kill_fired == 0);
    assert(e->alive == true);
    assert(er->slot_ab[eslot].reborn_state == SH_REBORN_TRANSITION);
    assert((sh_unit_stats(b, e)->flags & SH_FLAG_INVULNERABLE) != 0u);

    /* Advance past 2.0s transition -> enters Form 2 with HP +25%, ATK +50%, 1s invuln */
    sh_battle_advance(b, 65);
    assert(er->slot_ab[eslot].reborn_state == SH_REBORN_FORM2);
    const ShUnitStats *s2 = sh_unit_stats(b, e);
    assert(APPROX(s2->max_hp, 1250.0, 1e-6));
    assert(APPROX(s2->atk, 300.0, 1e-6));
    assert(APPROX(e->hp, 1250.0, 1e-6));
    assert((s2->flags & SH_FLAG_INVULNERABLE) != 0u);

    /* Second KO -> reborn does NOT trigger again, lower-priority handler sees real kill */
    ShHookCtx kctx2;
    sh_hook_ctx_init(&kctx2);
    kctx2.target_slot = eslot;
    sh_hooks_emit(&bus, b, SH_HOOK_KILL, &kctx2);
    assert(kctx2.prevented == false);
    assert(g_lower_kill_fired == 1);

    free(er);
    sh_battle_destroy(b);
    sh_hooks_destroy(&bus);
}

/* =========================================================================
 * TEST 2: Stealth while unblocked + 3.0s restore delay after unblock
 * ========================================================================= */

static void test_enemy_stealth_restore(void) {
    ShHookBus bus;
    ShBattle *b = make_battle(&bus, false, 0.0);
    ShEnemyRulesCtx *er = (ShEnemyRulesCtx *)calloc(1, sizeof(*er));
    sh_enemy_rules_init(er);

    ShEnemyAbility ab;
    sh_enemy_ability_default(&ab);
    ab.flags = SH_EAB_INVISIBLE;
    ab.stealth_restore = SH_STEALTH_RESTORE; /* 3.0s */
    sh_enemy_rules_register_def(er, 102, &ab);
    sh_content_install_enemies(b, er);

    int32_t aslot = add_ally(b, 10, 5, 2000.0, 100.0, 100.0, 0.0, true, false, 0.0);
    int32_t eslot = spawn_enemy_at(b, 102, 8.0, 10.0, 1000.0, 100.0, 0.0, 0.0,
                                   SH_MOTION_GROUND, SH_RANK_NORMAL, false);
    ShUnit *e = &b->units[eslot];

    /* Unblocked: stealthed */
    assert((sh_unit_stats(b, e)->flags & SH_FLAG_STEALTH) != 0u);

    /* Blocked -> stealth lifted immediately */
    e->blocked_by = (int16_t)aslot;
    ShHookCtx bctx;
    sh_hook_ctx_init(&bctx);
    bctx.target_slot = eslot;
    sh_hooks_emit(&bus, b, SH_HOOK_BLOCKED, &bctx);
    assert((sh_unit_stats(b, e)->flags & SH_FLAG_STEALTH) == 0u);

    /* Unblocked -> still visible during 3.0s grace window */
    e->blocked_by = -1;
    sh_battle_advance(b, 30); /* ~1.0s */
    assert((sh_unit_stats(b, e)->flags & SH_FLAG_STEALTH) == 0u);

    /* After 3.0s -> stealth restored */
    sh_battle_advance(b, 70); /* +2.33s > 3.0s total */
    assert((sh_unit_stats(b, e)->flags & SH_FLAG_STEALTH) != 0u);

    free(er);
    sh_battle_destroy(b);
    sh_hooks_destroy(&bus);
}

/* =========================================================================
 * TEST 3: Thorns reflection (-500), Refraction silence, Damage cap & Chalice (-400)
 * ========================================================================= */

static void test_enemy_thorns_reflection_cap_chalice(void) {
    ShHookBus bus;
    ShBattle *b = make_battle(&bus, false, 0.0);
    ShEnemyRulesCtx *er = (ShEnemyRulesCtx *)calloc(1, sizeof(*er));
    sh_enemy_rules_init(er);
    sh_content_install_enemies(b, er);

    int32_t aslot = add_ally(b, 10, 5, 2000.0, 500.0, 0.0, 0.0, true, false, 0.0);
    int32_t eslot = spawn_enemy_at(b, 103, 6.0, 10.0, 5000.0, 100.0, 0.0, 10.0,
                                   SH_MOTION_GROUND, SH_RANK_ELITE, false);

    ShEnemyAbility ab;
    sh_enemy_ability_default(&ab);
    ab.flags = SH_EAB_THORNS | SH_EAB_REFLECTION | SH_EAB_DAMAGE_CAP;
    ab.thorns_scale = 0.25;
    ab.thorns_flat = 50.0;
    ab.thorns_type = SH_DMG_ARTS;
    ab.reflect_res_flat = 70.0;
    ab.dmg_cap = SH_BOSS_HIT_LIMIT;
    sh_enemy_rules_attach_unit(er, b, eslot, &ab);

    /* Refraction: RES 10 + 70 = 80 while not silenced */
    assert(APPROX(sh_unit_stats(b, &b->units[eslot])->res, 80.0, 1e-6));

    /* Hit enemy with 500000 -> capped to 300000 AND reflects 50 + 0.25*300000? Wait: cap runs before thorns! */
    ShHookCtx hctx;
    sh_hook_ctx_init(&hctx);
    hctx.source_slot = aslot;
    hctx.target_slot = eslot;
    hctx.amount = 400.0;
    hctx.mul = 1.0;
    hctx.dmg_type = SH_DMG_PHYS;
    double hp_before = b->units[aslot].hp;
    sh_hooks_emit(&bus, b, SH_HOOK_HIT, &hctx);
    /* Reflect = 50 + 0.25 * 400 = 150 arts dmg to ally (0 RES) */
    assert(APPROX(hp_before - b->units[aslot].hp, 150.0, 1e-6));
    assert(er->slot_ab[eslot].thorns_procs == 1);

    /* Damage cap test: 500000 -> 300000 */
    ShHookCtx cctx;
    sh_hook_ctx_init(&cctx);
    cctx.source_slot = -1;
    cctx.target_slot = eslot;
    cctx.amount = 500000.0;
    cctx.mul = 1.0;
    cctx.dmg_type = SH_DMG_TRUE;
    sh_hooks_emit(&bus, b, SH_HOOK_HIT, &cctx);
    assert(APPROX(cctx.amount, SH_BOSS_HIT_LIMIT, 1e-6));

    /* Silence disables refraction -> RES drops back to 10 */
    sh_unit_apply_status(b, &b->units[eslot], SH_STATUS_SILENCE, 5.0, 0.0, aslot);
    sh_battle_step(b);
    assert(APPROX(sh_unit_stats(b, &b->units[eslot])->res, 10.0, 1e-6));

    /* Chalice share prio -400: nearby ground enemy keeps 5%, chalice takes 95% true damage */
    int32_t cslot = spawn_enemy_at(b, 104, 6.5, 10.0, 5000.0, 0.0, 0.0, 0.0,
                                   SH_MOTION_GROUND, SH_RANK_ELITE, false);
    ShEnemyAbility cab;
    sh_enemy_ability_default(&cab);
    cab.flags = SH_EAB_CHALICE_SHARE;
    cab.chalice_radius = 1.7;
    cab.chalice_keep_ratio = 0.05;
    sh_enemy_rules_attach_unit(er, b, cslot, &cab);

    double chp_before = b->units[cslot].hp;
    ShHookCtx sctx;
    sh_hook_ctx_init(&sctx);
    sctx.source_slot = -1;
    sctx.target_slot = eslot;
    sctx.amount = 1000.0;
    sctx.mul = 1.0;
    sctx.dmg_type = SH_DMG_PHYS;
    sh_hooks_emit(&bus, b, SH_HOOK_HIT, &sctx);
    assert(APPROX(sctx.amount, 50.0, 1e-6));
    assert(APPROX(chp_before - b->units[cslot].hp, 950.0, 1e-6));
    assert(er->chalice_shares == 1);

    free(er);
    sh_battle_destroy(b);
    sh_hooks_destroy(&bus);
}

/* =========================================================================
 * TEST 4: Death explosion, Split on death, DoT Aura, Nth-Attack Counter
 * ========================================================================= */

static void test_enemy_explode_split_dot_times(void) {
    ShHookBus bus;
    ShBattle *b = make_battle(&bus, false, 0.0);
    ShEnemyRulesCtx *er = (ShEnemyRulesCtx *)calloc(1, sizeof(*er));
    sh_enemy_rules_init(er);
    sh_content_install_enemies(b, er);

    int32_t aslot = add_ally(b, 10, 6, 3000.0, 100.0, 0.0, 0.0, true, false, 0.0);
    int32_t eslot = spawn_enemy_at(b, 105, 6.5, 10.0, 1000.0, 200.0, 0.0, 0.0,
                                   SH_MOTION_GROUND, SH_RANK_NORMAL, false);

    ShEnemyAbility ab;
    sh_enemy_ability_default(&ab);
    ab.flags = SH_EAB_EXPLODE_ON_DEATH | SH_EAB_SPLIT_ON_DEATH | SH_EAB_DOT_AURA | SH_EAB_TIMES_COUNTER;
    ab.explode_radius = 2.0;
    ab.explode_atk_scale = 2.0; /* 400 phys */
    ab.explode_dmg_type = SH_DMG_PHYS;
    ab.explode_elem_id = SH_ELEM_BURN;
    ab.explode_elem_amount = 300.0;
    ab.split_count = 2;
    ab.split_child_def_id = 199;
    ab.aura_radius = 2.0;
    ab.aura_interval = 0.5;
    ab.aura_dmg = 50.0;
    ab.aura_dmg_type = SH_DMG_ARTS;
    ab.times_n = 3;
    ab.times_dmg_scale = 2.0;
    sh_enemy_rules_attach_unit(er, b, eslot, &ab);

    /* DoT aura ticks after 0.5s (16 ticks) */
    double hp0 = b->units[aslot].hp;
    sh_battle_advance(b, 16);
    assert(er->slot_ab[eslot].dot_ticks >= 1);
    assert(b->units[aslot].hp < hp0);

    /* Nth-attack counter: 3rd hit scales amount by 2.0 */
    for (int k = 1; k <= 3; k++) {
        ShHookCtx hctx;
        sh_hook_ctx_init(&hctx);
        hctx.source_slot = eslot;
        hctx.target_slot = aslot;
        hctx.amount = 100.0;
        sh_hooks_emit(&bus, b, SH_HOOK_HIT, &hctx);
        if (k == 3) assert(APPROX(hctx.amount, 200.0, 1e-6));
        else assert(APPROX(hctx.amount, 100.0, 1e-6));

        ShHookCtx actx;
        sh_hook_ctx_init(&actx);
        actx.source_slot = eslot;
        actx.target_slot = aslot;
        sh_hooks_emit(&bus, b, SH_HOOK_ATTACK, &actx);
    }
    assert(er->slot_ab[eslot].times_procs == 1);

    /* Death explosion + split */
    double hp_pre_boom = b->units[aslot].hp;
    ShHookCtx dctx;
    sh_hook_ctx_init(&dctx);
    dctx.unit_slot = eslot;
    sh_hooks_emit(&bus, b, SH_HOOK_DEATH, &dctx);
    assert(er->slot_ab[eslot].explode_procs == 1);
    assert(APPROX(hp_pre_boom - b->units[aslot].hp, 400.0, 1e-6));
    assert(APPROX(b->units[aslot].elem[SH_ELEM_BURN], 300.0, 1e-6));
    assert(er->slot_ab[eslot].split_spawned == 2);

    free(er);
    sh_battle_destroy(b);
    sh_hooks_destroy(&bus);
}

/* =========================================================================
 * TEST 5: Boss Erosion Immunity (prio 100), Phase Transition, Periodic Skill & Part Transfer
 * ========================================================================= */

static void test_boss_erosion_phase_skill_part(void) {
    ShHookBus bus;
    ShBattle *b = make_battle(&bus, true, 100000.0);
    ShEnemyRulesCtx *er = (ShEnemyRulesCtx *)calloc(1, sizeof(*er));
    sh_enemy_rules_init(er);
    sh_content_install_bosses(b, er);

    int32_t aslot = add_ally(b, 10, 6, 5000.0, 500.0, 0.0, 0.0, true, false, 0.0);
    int32_t bslot = spawn_enemy_at(b, 9001, 6.5, 10.0, 100000.0, 300.0, 200.0, 20.0,
                                   SH_MOTION_GROUND, SH_RANK_BOSS, true);
    int32_t pslot = spawn_enemy_at(b, 9014, 7.0, 10.0, 20000.0, 100.0, 0.0, 0.0,
                                   SH_MOTION_GROUND, SH_RANK_ELITE, false);

    /* Attach boss_6 (Alistair) with fast 1.0s periodic skill & <=50% phase transition */
    ShBossSpec bspec;
    sh_boss_spec_default(&bspec, SH_BOSS_6);
    bspec.phase_hp_ratio = 0.50;
    bspec.phase_invuln_dur = 2.0;
    bspec.phase_aoe_radius = 3.0;
    bspec.phase_aoe_atk_scale = 1.0; /* 300 arts pulse */
    bspec.phase_aoe_type = SH_DMG_ARTS;
    bspec.skill_interval = 1.0;
    bspec.skill_aoe_radius = 3.0;
    bspec.skill_atk_scale = 0.5; /* 150 phys */
    sh_enemy_rules_attach_boss(er, b, bslot, &bspec);

    /* Attach boss part linked to leader */
    ShBossSpec pspec;
    sh_boss_spec_default(&pspec, SH_BOSS_PART);
    pspec.part_leader_slot = bslot;
    pspec.part_transfer_ratio = SH_PART_TRANSFER;
    sh_enemy_rules_attach_boss(er, b, pslot, &pspec);

    /* 1. Erosion immunity on leader (elementHit prio 100) */
    ShHookCtx ectx;
    sh_hook_ctx_init(&ectx);
    ectx.target_slot = bslot;
    ectx.elem_id = SH_ELEM_EROSION;
    ectx.amount = 500.0;
    sh_hooks_emit(&bus, b, SH_HOOK_ELEMENT_HIT, &ectx);
    assert(ectx.cancel == true);
    assert(er->erosion_blocked_count == 1);

    /* Non-erosion element (BURN) is NOT cancelled */
    ShHookCtx ectx2;
    sh_hook_ctx_init(&ectx2);
    ectx2.target_slot = bslot;
    ectx2.elem_id = SH_ELEM_BURN;
    ectx2.amount = 500.0;
    sh_hooks_emit(&bus, b, SH_HOOK_ELEMENT_HIT, &ectx2);
    assert(ectx2.cancel == false);

    /* Erosion on non-leader part is NOT cancelled */
    ShHookCtx ectx3;
    sh_hook_ctx_init(&ectx3);
    ectx3.target_slot = pslot;
    ectx3.elem_id = SH_ELEM_EROSION;
    ectx3.amount = 500.0;
    sh_hooks_emit(&bus, b, SH_HOOK_ELEMENT_HIT, &ectx3);
    assert(ectx3.cancel == false);

    /* 2. Boss part damage transfer via sh_deal_hp_lose */
    double pool_before = b->shared_boss_hp;
    ShHookCtx dctx;
    sh_hook_ctx_init(&dctx);
    dctx.source_slot = aslot;
    dctx.target_slot = pslot;
    dctx.amount = 10000.0;
    dctx.dmg_type = SH_DMG_PHYS;
    sh_hooks_emit(&bus, b, SH_HOOK_DAMAGED, &dctx);
    assert(er->boss_part_transfers == 1);
    assert(APPROX(pool_before - b->shared_boss_hp, 10000.0, 1e-6));

    /* 3. Periodic skill cast via sh_sched_every (advance 1.2s) */
    double ally_hp0 = b->units[aslot].hp;
    sh_battle_advance(b, 36);
    assert(er->boss_skill_casts >= 1);
    assert(b->units[aslot].hp < ally_hp0);

    /* 4. Phase transition when shared boss HP drops to <=50% */
    b->shared_boss_hp = 45000.0;
    double ally_hp_pre_phase = b->units[aslot].hp;
    sh_battle_step(b);
    assert(er->slot_boss[bslot].phase == 2);
    assert(er->boss_phase_transitions == 1);
    assert(APPROX(sh_unit_stats(b, &b->units[bslot])->def, 400.0, 1e-6)); /* DEF +100% */
    assert(APPROX(sh_unit_stats(b, &b->units[bslot])->res, 65.0, 1e-6));  /* RES +45 */
    assert((sh_unit_stats(b, &b->units[bslot])->flags & SH_FLAG_INVULNERABLE) != 0u);
    assert(b->units[aslot].hp < ally_hp_pre_phase); /* phase AoE pulse hit ally */

    free(er);
    sh_battle_destroy(b);
    sh_hooks_destroy(&bus);
}

/* =========================================================================
 * TEST 6: Exact Revive Priority Ordering (item 13 > band 12 > aegir 11 > unyielding 10)
 * ========================================================================= */

static void test_revive_priority_order(void) {
    ShHookBus bus;
    ShBattle *b = make_battle(&bus, false, 0.0);
    ShContentRulesCtx *cr = (ShContentRulesCtx *)calloc(1, sizeof(*cr));
    assert(cr != NULL);
    sh_content_rules_init(cr);

    int32_t u = add_ally(b, 10, 5, 1000.0, 100.0, 50.0, 0.0, true, true, 0.0);
    sh_battle_start(b);

    /* Give unit both Aegir and Unyielding bonds, 100% unyielding prob */
    sh_content_set_unit_meta(cr, u, SH_BOND_BIT(SH_BOND_AEGIR) | SH_BOND_BIT(SH_BOND_UNYIELDING),
                             false, 3, 1, false);
    sh_content_set_bond_state(cr, 0, SH_BOND_AEGIR, true, 2, 5, 0);
    sh_content_set_bond_state(cr, 0, SH_BOND_UNYIELDING, true, 2, 4, 50); /* prob = 1.0 */

    /* Install in REVERSE priority order: bonds (10 & 11) -> band (12) -> item (13)! */
    sh_content_install_bonds(b, cr);

    ShBandSpec band;
    memset(&band, 0, sizeof(band));
    band.kind = SH_BAND_ERMENGARDE;
    band.max_respawn_cnt = 1;
    sh_content_set_band(cr, 0, &band);
    sh_content_install_bands(b, cr);

    ShItemSpec cocoon;
    memset(&cocoon, 0, sizeof(cocoon));
    cocoon.item_id = 301;
    cocoon.flags = SH_ITEM_FLAG_M3_COCOON;
    cocoon.respawn_charges = 1;
    sh_content_equip_item(b, cr, u, &cocoon);
    sh_content_install_items(b, cr);

    /* Kill 4 times and verify exact strict descending revive priority! */
    for (int k = 0; k < 4; k++) {
        sh_battle_kill_unit(b, u, -1);
        assert(b->units[u].alive == false);
        ShHookCtx dctx;
        sh_hook_ctx_init(&dctx);
        dctx.unit_slot = u;
        sh_hooks_emit(&bus, b, SH_HOOK_DEATH, &dctx);
        assert(dctx.prevented == true);
        assert(b->units[u].alive == true);
    }

    assert(cr->revive_log_count == 4);
    assert(cr->revive_log[0] == SH_REVIVE_ITEM_RESPAWN); /* prio 13 */
    assert(cr->revive_log[1] == SH_REVIVE_BAND);         /* prio 12 */
    assert(cr->revive_log[2] == SH_REVIVE_AEGIR);        /* prio 11 */
    assert(cr->revive_log[3] == SH_REVIVE_UNYIELDING);   /* prio 10 */

    free(cr);
    sh_battle_destroy(b);
    sh_hooks_destroy(&bus);
}

/* =========================================================================
 * TEST 7: Exact Fatal Priority Ordering (knight 20 > undying -99 > revive -100)
 * ========================================================================= */

static void test_fatal_priority_order(void) {
    ShHookBus bus;
    ShBattle *b = make_battle(&bus, false, 0.0);
    ShContentRulesCtx *cr = (ShContentRulesCtx *)calloc(1, sizeof(*cr));
    sh_content_rules_init(cr);

    int32_t u = add_ally(b, 10, 5, 1000.0, 100.0, 50.0, 0.0, true, true, 0.0);
    sh_battle_start(b);

    /* Equip Sturdy Hammer (-100 / -99) FIRST, then Knight's Vow (20) SECOND */
    ShItemSpec hammer;
    memset(&hammer, 0, sizeof(hammer));
    hammer.item_id = 401;
    hammer.flags = SH_ITEM_FLAG_REVIVE_UNDYING;
    hammer.undying_dur = 2.0;
    sh_content_equip_item(b, cr, u, &hammer);

    ShItemSpec knight;
    memset(&knight, 0, sizeof(knight));
    knight.item_id = 402;
    knight.flags = SH_ITEM_FLAG_KNIGHT_VOW;
    knight.knight_require_skill = true;
    sh_content_equip_item(b, cr, u, &knight);

    sh_content_install_items(b, cr);

    /* 1. Skill active -> Knight's Vow (prio 20) prevents fatal WITHOUT spending hammer lock */
    b->ally_ranges[b->units[u].ally_idx].skill.active = true;
    b->units[u].hp = 0.0;
    ShHookCtx f1;
    sh_hook_ctx_init(&f1);
    f1.unit_slot = u;
    sh_hooks_emit(&bus, b, SH_HOOK_FATAL, &f1);
    assert(f1.prevented == true);
    assert(b->units[u].hp >= 1.0);
    assert(cr->unit_meta[u].hammer_lock_deploy == -1); /* lock NOT spent! */

    /* 2. Skill inactive -> Sturdy Hammer (prio -100) triggers lock & opens 2.0s undying window */
    b->ally_ranges[b->units[u].ally_idx].skill.active = false;
    b->units[u].hp = 0.0;
    ShHookCtx f2;
    sh_hook_ctx_init(&f2);
    f2.unit_slot = u;
    sh_hooks_emit(&bus, b, SH_HOOK_FATAL, &f2);
    assert(f2.prevented == true);
    assert(sh_content_holds_undying(b, cr, u) == true);

    /* 3. Inside 2.0s window -> Undying Held (prio -99) prevents fatal */
    sh_battle_advance(b, 15); /* 0.5s */
    b->units[u].hp = 0.0;
    ShHookCtx f3;
    sh_hook_ctx_init(&f3);
    f3.unit_slot = u;
    sh_hooks_emit(&bus, b, SH_HOOK_FATAL, &f3);
    assert(f3.prevented == true);

    /* 4. After 2.0s window expires -> lock already spent for this deployment, no saver triggers */
    sh_battle_advance(b, 60); /* +2.0s */
    assert(sh_content_holds_undying(b, cr, u) == false);
    b->units[u].hp = 0.0;
    ShHookCtx f4;
    sh_hook_ctx_init(&f4);
    f4.unit_slot = u;
    sh_hooks_emit(&bus, b, SH_HOOK_FATAL, &f4);
    assert(f4.prevented == false);

    assert(cr->fatal_log_count == 3);
    assert(cr->fatal_log[0] == SH_FATAL_KNIGHT_VOW);   /* prio 20 */
    assert(cr->fatal_log[1] == SH_FATAL_ITEM_REVIVE);  /* prio -100 */
    assert(cr->fatal_log[2] == SH_FATAL_UNDYING_HELD); /* prio -99 */

    free(cr);
    sh_battle_destroy(b);
    sh_hooks_destroy(&bus);
}

/* =========================================================================
 * TEST 8: Core & Addon Bonds + Live Layer Recalculation + Yan 6-tier Summon
 * ========================================================================= */

static void test_core_and_addon_bonds(void) {
    ShHookBus bus;
    ShBattle *b = make_battle(&bus, false, 0.0);
    ShContentRulesCtx *cr = (ShContentRulesCtx *)calloc(1, sizeof(*cr));
    sh_content_rules_init(cr);

    int32_t u_yan = add_ally(b, 10, 4, 2000.0, 1000.0, 200.0, 10.0, true, false, 0.0);
    int32_t u_lat = add_ally(b, 10, 5, 1500.0, 600.0, 100.0, 0.0, false, true, 0.0);
    int32_t u_kje = add_ally(b, 10, 6, 1500.0, 500.0, 100.0, 0.0, false, false, 0.0);
    int32_t eslot = spawn_enemy_at(b, 201, 8.0, 10.0, 5000.0, 100.0, 100.0, 10.0,
                                   SH_MOTION_GROUND, SH_RANK_NORMAL, false);

    sh_content_set_unit_meta(cr, u_yan, SH_BOND_BIT(SH_BOND_YAN) | SH_BOND_BIT(SH_BOND_FORTRESS), false, 5, 10, false);
    sh_content_set_unit_meta(cr, u_lat, SH_BOND_BIT(SH_BOND_LATERANO) | SH_BOND_BIT(SH_BOND_PRECISION), false, 4, 11, true);
    sh_content_set_unit_meta(cr, u_kje, SH_BOND_BIT(SH_BOND_KJERAG) | SH_BOND_BIT(SH_BOND_ARCANE), false, 4, 12, true);

    sh_content_set_bond_state(cr, 0, SH_BOND_YAN, true, 2, 6, 10);       /* ATK +15% + 10*1% = +25% */
    sh_content_set_bond_state(cr, 0, SH_BOND_FORTRESS, true, 1, 2, 0);   /* DEF +25%, HP +15%, block +1 */
    sh_content_set_bond_state(cr, 0, SH_BOND_LATERANO, true, 2, 6, 10);  /* ammo *(1 + 0.25 + 0.20) = *1.45 */
    sh_content_set_bond_state(cr, 0, SH_BOND_PRECISION, true, 2, 3, 5);  /* ATK +20%, DEF ign 25%, RES ign 20% */
    sh_content_set_bond_state(cr, 0, SH_BOND_KJERAG, true, 1, 3, 10);    /* ex_dmg 1.35 + 0.15 = 1.50 */
    sh_content_set_bond_state(cr, 0, SH_BOND_ARCANE, true, 1, 2, 5);     /* arts vuln 1.20 */

    sh_content_install_bonds(b, cr);

    /* Yan ATK = 1000 * 1.25 = 1250; Fortress DEF = 200 * 1.25 = 250, block 2+1=3 */
    assert(APPROX(sh_unit_stats(b, &b->units[u_yan])->atk, 1250.0, 1e-6));
    assert(APPROX(sh_unit_stats(b, &b->units[u_yan])->def, 250.0, 1e-6));
    assert(sh_unit_stats(b, &b->units[u_yan])->block_cnt == 3);

    /* Add +15 Yan layers -> live recalculation updates Yan ATK to 1000 * 1.40 = 1400 */
    sh_content_add_bond_layers(b, cr, 0, SH_BOND_YAN, 15, u_yan, true);
    assert(APPROX(sh_unit_stats(b, &b->units[u_yan])->atk, 1400.0, 1e-6));

    /* Yan 6-tier battleStart summon creates a SH_KIND_TOKEN ally */
    int32_t allies_before = b->ally_count;
    ShHookCtx bsctx;
    sh_hook_ctx_init(&bsctx);
    sh_hooks_emit(&bus, b, SH_HOOK_BATTLE_START, &bsctx);
    assert(b->ally_count == allies_before + 1);
    assert(b->units[b->ally_slots[b->ally_count - 1]].kind == SH_KIND_TOKEN);

    /* Laterano ammo scaling (skillStart prio -10): 10 ammo -> floor(10 * 1.45) = 14 */
    ShHookCtx skctx;
    sh_hook_ctx_init(&skctx);
    skctx.unit_slot = u_lat;
    skctx.n = 10.0;
    sh_hooks_emit(&bus, b, SH_HOOK_SKILL_START, &skctx);
    assert(APPROX(skctx.n, 14.0, 1e-6));

    /* Precision tier 2 DEF/RES ignore */
    assert(APPROX(sh_unit_stats(b, &b->units[u_lat])->def_ignore_pct, 0.25, 1e-6));
    assert(APPROX(sh_unit_stats(b, &b->units[u_lat])->res_ignore_pct, 0.20, 1e-6));

    /* Kjerag hit vs COLD enemy scales mul by 1.50 / 1.10 */
    sh_unit_apply_status(b, &b->units[eslot], SH_STATUS_COLD, 5.0, 0.0, u_kje);
    ShHookCtx khit;
    sh_hook_ctx_init(&khit);
    khit.source_slot = u_kje;
    khit.target_slot = eslot;
    khit.amount = 100.0;
    khit.mul = 1.0;
    sh_hooks_emit(&bus, b, SH_HOOK_HIT, &khit);
    assert(APPROX(khit.mul, 1.50 / 1.10, 1e-6));

    /* Arcane damaged applies strongest arts vulnerability */
    ShHookCtx admg;
    sh_hook_ctx_init(&admg);
    admg.source_slot = u_kje;
    admg.target_slot = eslot;
    admg.amount = 200.0;
    admg.dmg_type = SH_DMG_ARTS;
    sh_hooks_emit(&bus, b, SH_HOOK_DAMAGED, &admg);
    assert(APPROX(sh_unit_stats(b, &b->units[eslot])->arts_taken_mul, 1.20, 1e-6));

    free(cr);
    sh_battle_destroy(b);
    sh_hooks_destroy(&bus);
}

/* =========================================================================
 * TEST 9: Steam Heart live recalculation on ally death/deploy + Disposable Scope + Flat Reduce
 * ========================================================================= */

static void test_steam_heart_and_item_scopes(void) {
    ShHookBus bus;
    ShBattle *b = make_battle(&bus, false, 0.0);
    ShContentRulesCtx *cr = (ShContentRulesCtx *)calloc(1, sizeof(*cr));
    sh_content_rules_init(cr);

    int32_t u1 = add_ally(b, 10, 4, 2000.0, 1000.0, 100.0, 0.0, true, false, 0.0);
    int32_t u2 = add_ally(b, 10, 5, 2000.0, 1000.0, 100.0, 0.0, true, false, 0.0);
    int32_t u3 = add_ally(b, 10, 6, 2000.0, 1000.0, 100.0, 0.0, true, false, 0.0);
    sh_battle_start(b);

    ShItemSpec steam;
    memset(&steam, 0, sizeof(steam));
    steam.item_id = 501;
    steam.flags = SH_ITEM_FLAG_STEAM_HEART | SH_ITEM_FLAG_FLAT_REDUCE;
    steam.steam_atk_per_ally = 0.10; /* +10% ATK per live ally */
    steam.steam_aspd_per_ally = 10.0;
    steam.flat_dmg_reduce = 120.0;
    int32_t gid = sh_content_equip_item(b, cr, u1, &steam);
    sh_content_install_items(b, cr);

    /* 3 live allies -> ATK = 1000 * 1.30 = 1300, ASPD = 130 */
    assert(APPROX(sh_unit_stats(b, &b->units[u1])->atk, 1300.0, 1e-6));
    assert(APPROX(sh_unit_stats(b, &b->units[u1])->aspd, 130.0, 1e-6));

    /* Kill u2 and emit death -> Steam Heart invalidates & recalculates for 2 live allies! */
    sh_battle_kill_unit(b, u2, -1);
    ShHookCtx dctx;
    sh_hook_ctx_init(&dctx);
    dctx.unit_slot = u2;
    sh_hooks_emit(&bus, b, SH_HOOK_DEATH, &dctx);
    assert(APPROX(sh_unit_stats(b, &b->units[u1])->atk, 1200.0, 1e-6));
    assert(APPROX(sh_unit_stats(b, &b->units[u1])->aspd, 120.0, 1e-6));

    /* Kill u3 -> 1 live ally -> ATK = 1100 */
    sh_battle_kill_unit(b, u3, -1);
    dctx.unit_slot = u3;
    sh_hooks_emit(&bus, b, SH_HOOK_DEATH, &dctx);
    assert(APPROX(sh_unit_stats(b, &b->units[u1])->atk, 1100.0, 1e-6));

    /* Flat damage reduction (hit prio -10): 500 -> 380 */
    ShHookCtx hctx;
    sh_hook_ctx_init(&hctx);
    hctx.target_slot = u1;
    hctx.amount = 500.0;
    hctx.dmg_type = SH_DMG_PHYS;
    sh_hooks_emit(&bus, b, SH_HOOK_HIT, &hctx);
    assert(APPROX(hctx.amount, 380.0, 1e-6));

    /* Disposable scope: dispose removes Steam Heart buff & flat-reduce hook cleanly! */
    assert(sh_content_item_dispose(b, cr, gid) == true);
    assert(APPROX(sh_unit_stats(b, &b->units[u1])->atk, 1000.0, 1e-6));
    assert(APPROX(sh_unit_stats(b, &b->units[u1])->aspd, 100.0, 1e-6));

    ShHookCtx hctx2;
    sh_hook_ctx_init(&hctx2);
    hctx2.target_slot = u1;
    hctx2.amount = 500.0;
    hctx2.dmg_type = SH_DMG_PHYS;
    sh_hooks_emit(&bus, b, SH_HOOK_HIT, &hctx2);
    assert(APPROX(hctx2.amount, 500.0, 1e-6));

    free(cr);
    sh_battle_destroy(b);
    sh_hooks_destroy(&bus);
}

/* =========================================================================
 * TEST 10: Garrisons — ADD_BOND, Layer Listeners, Stat-Per-Layer & Weakness (-10)
 * ========================================================================= */

static void test_garrisons_and_weakness(void) {
    ShHookBus bus;
    ShBattle *b = make_battle(&bus, false, 0.0);
    ShContentRulesCtx *cr = (ShContentRulesCtx *)calloc(1, sizeof(*cr));
    sh_content_rules_init(cr);

    int32_t u_back = add_ally(b, 10, 4, 2000.0, 1000.0, 100.0, 0.0, true, true, 0.0);
    int32_t u_front = add_ally(b, 10, 5, 2000.0, 1000.0, 100.0, 0.0, true, true, 0.0);
    int32_t e_armored = spawn_enemy_at(b, 301, 7.0, 10.0, 5000.0, 100.0, 900.0, 0.0,
                                       SH_MOTION_GROUND, SH_RANK_ELITE, false);
    int32_t e_res = spawn_enemy_at(b, 302, 8.0, 10.0, 5000.0, 100.0, 0.0, 90.0,
                                   SH_MOTION_GROUND, SH_RANK_ELITE, false);

    sh_content_set_bond_state(cr, 0, SH_BOND_YAN, true, 1, 3, 0);

    /* 1. ADD_BOND on u_back grants skillStart layer garrison (id 95, cap 4) to u_front! */
    ShGarrisonSpec g_grant;
    memset(&g_grant, 0, sizeof(g_grant));
    g_grant.garrison_id = 10;
    g_grant.unit_slot = u_back;
    g_grant.kind = SH_GAR_ADD_BOND;
    g_grant.grant_target = SH_GAR_TGT_FRONT;
    g_grant.grant_garrison_id = 95;
    g_grant.grant_kind = SH_GAR_LAYER_SKILL_START;
    g_grant.grant_bond_id = SH_BOND_YAN;
    g_grant.grant_layer_amount = 2;
    g_grant.grant_max_per_battle = 4;
    sh_content_add_garrison(cr, &g_grant);

    /* 2. Stat-per-layer reader on u_front: every 2 Yan layers -> +10% ATK */
    ShGarrisonSpec g_stat;
    memset(&g_stat, 0, sizeof(g_stat));
    g_stat.garrison_id = 20;
    g_stat.unit_slot = u_front;
    g_stat.kind = SH_GAR_STAT_BY_BOND;
    g_stat.bond_id = SH_BOND_YAN;
    g_stat.divide_num = 2;
    g_stat.atk_pct_per_step = 0.10;
    sh_content_add_garrison(cr, &g_stat);

    /* 3. Weakness damage (damageCalculate prio -10) on u_front */
    ShGarrisonSpec g_weak;
    memset(&g_weak, 0, sizeof(g_weak));
    g_weak.garrison_id = 30;
    g_weak.unit_slot = u_front;
    g_weak.kind = SH_GAR_WEAKNESS;
    sh_content_add_garrison(cr, &g_weak);

    sh_content_install_garrisons(b, cr);

    /* Fire skillStart on u_front 3 times: +2, +2, capped at 4! */
    for (int i = 0; i < 3; i++) {
        ShHookCtx sk;
        sh_hook_ctx_init(&sk);
        sk.unit_slot = u_front;
        sh_hooks_emit(&bus, b, SH_HOOK_SKILL_START, &sk);
    }
    assert(cr->player_bonds[0][SH_BOND_YAN].layers == 4);
    /* Stat reader: floor(4/2) = 2 steps -> +20% ATK -> 1200 */
    assert(APPROX(sh_unit_stats(b, &b->units[u_front])->atk, 1200.0, 1e-6));

    /* Adaptive weakness vs high-DEF/low-RES enemy: PHYS(1000-900=100) < ARTS(1000) -> switches to ARTS! */
    ShHookCtx wc1;
    sh_hook_ctx_init(&wc1);
    wc1.source_slot = u_front;
    wc1.target_slot = e_armored;
    wc1.amount = 1000.0;
    wc1.dmg_type = SH_DMG_PHYS;
    sh_hooks_emit(&bus, b, SH_HOOK_DAMAGE_CALCULATE, &wc1);
    assert(wc1.dmg_type == SH_DMG_ARTS);

    /* Adaptive weakness vs low-DEF/high-RES enemy: ARTS(1000*0.1=100) < PHYS(1000) -> switches to PHYS! */
    ShHookCtx wc2;
    sh_hook_ctx_init(&wc2);
    wc2.source_slot = u_front;
    wc2.target_slot = e_res;
    wc2.amount = 1000.0;
    wc2.dmg_type = SH_DMG_ARTS;
    sh_hooks_emit(&bus, b, SH_HOOK_DAMAGE_CALCULATE, &wc2);
    assert(wc2.dmg_type == SH_DMG_PHYS);
    assert(cr->weakness_switches == 2);

    free(cr);
    sh_battle_destroy(b);
    sh_hooks_destroy(&bus);
}

/* =========================================================================
 * TEST 11: Bands (Kalisha, Emperor, Amiya) & Tactical Choices (Self-Heal, Flawless, Enemy Scale, Same-Row Respawn)
 * ========================================================================= */

static void test_bands_and_choices(void) {
    ShHookBus bus;
    ShBattle *b = make_battle(&bus, false, 0.0);
    ShContentRulesCtx *cr = (ShContentRulesCtx *)calloc(1, sizeof(*cr));
    sh_content_rules_init(cr);

    int32_t u1 = add_ally(b, 10, 4, 2000.0, 1000.0, 100.0, 0.0, true, false, 0.0);
    int32_t u2 = add_ally(b, 10, 5, 2000.0, 1000.0, 100.0, 0.0, true, false, 0.0);
    int32_t u3 = add_ally(b, 10, 6, 2000.0, 1000.0, 100.0, 0.0, true, false, 0.0);
    sh_battle_start(b);

    /* Band: Kalisha (+20% ATK per ally KO to surviving allies) */
    ShBandSpec kal;
    memset(&kal, 0, sizeof(kal));
    kal.kind = SH_BAND_KALISHA;
    kal.atk_pct = 0.20;
    kal.max_stacks = 10;
    sh_content_set_band(cr, 0, &kal);
    sh_content_install_bands(b, cr);

    /* Choices:
     * 1. Same-row respawn mul (requires >=3 ops in same row -> passes!)
     * 2. Self-heal on damaged (+150 HP)
     * 3. Flawless (+25% ATK at full HP)
     * 4. Enemy scale (ELITE enemies ATK *0.8) */
    ShChoiceSpec c_resp;
    memset(&c_resp, 0, sizeof(c_resp));
    c_resp.choice_id = 1;
    c_resp.player_idx = 0;
    c_resp.kind = SH_CHOICE_RESPAWN_MUL;
    c_resp.same_row_min = 3;
    c_resp.prep_ok = true;
    c_resp.redeploy_mul = 0.5;
    sh_content_add_choice(cr, &c_resp);

    ShChoiceSpec c_heal;
    memset(&c_heal, 0, sizeof(c_heal));
    c_heal.choice_id = 2;
    c_heal.player_idx = 0;
    c_heal.kind = SH_CHOICE_SELF_HEAL_ON_DMG;
    c_heal.prep_ok = true;
    c_heal.heal_value = 150.0;
    sh_content_add_choice(cr, &c_heal);

    ShChoiceSpec c_flaw;
    memset(&c_flaw, 0, sizeof(c_flaw));
    c_flaw.choice_id = 3;
    c_flaw.player_idx = 0;
    c_flaw.kind = SH_CHOICE_FLAWLESS;
    c_flaw.prep_ok = true;
    c_flaw.atk_pct = 0.25;
    sh_content_add_choice(cr, &c_flaw);

    ShChoiceSpec c_escale;
    memset(&c_escale, 0, sizeof(c_escale));
    c_escale.choice_id = 4;
    c_escale.player_idx = 0;
    c_escale.kind = SH_CHOICE_ENEMY_SCALE;
    c_escale.prep_ok = true;
    c_escale.target_rank = SH_RANK_ELITE;
    c_escale.enemy_atk_mul = 0.8;
    sh_content_add_choice(cr, &c_escale);

    sh_content_install_choices(b, cr);

    /* Trigger battleStart -> same-row gate passes (3 ops on row 10), Flawless activates */
    ShHookCtx bs;
    sh_hook_ctx_init(&bs);
    sh_hooks_emit(&bus, b, SH_HOOK_BATTLE_START, &bs);
    assert(APPROX(sh_unit_stats(b, &b->units[u1])->redeploy_mul, 0.5, 1e-6));
    assert(APPROX(sh_unit_stats(b, &b->units[u1])->atk, 1250.0, 1e-6)); /* Flawless +25% */

    /* u1 takes 400 damage -> drops to 1600 -> self-heal restores +150 to 1750, Flawless drops! */
    b->units[u1].hp = 1600.0;
    ShHookCtx dctx;
    sh_hook_ctx_init(&dctx);
    dctx.target_slot = u1;
    dctx.amount = 400.0;
    dctx.dmg_type = SH_DMG_PHYS;
    sh_hooks_emit(&bus, b, SH_HOOK_DAMAGED, &dctx);
    assert(APPROX(b->units[u1].hp, 1750.0, 1e-6));
    assert(cr->choice_heal_procs == 1);
    assert(APPROX(sh_unit_stats(b, &b->units[u1])->atk, 1000.0, 1e-6)); /* Flawless removed */

    /* Kill u3 -> Kalisha gives +20% ATK to u1 and u2 */
    sh_battle_kill_unit(b, u3, -1);
    ShHookCtx kctx;
    sh_hook_ctx_init(&kctx);
    kctx.unit_slot = u3;
    sh_hooks_emit(&bus, b, SH_HOOK_DEATH, &kctx);
    assert(APPROX(sh_unit_stats(b, &b->units[u1])->atk, 1200.0, 1e-6));
    assert(APPROX(sh_unit_stats(b, &b->units[u2])->atk, 1450.0, 1e-6)); /* +25% Flawless + 20% Kalisha */

    /* Enemy spawn debuff applies to ELITE, not NORMAL */
    int32_t e_el = spawn_enemy_at(b, 401, 8.0, 10.0, 1000.0, 500.0, 0.0, 0.0,
                                  SH_MOTION_GROUND, SH_RANK_ELITE, false);
    int32_t e_nm = spawn_enemy_at(b, 402, 8.0, 10.0, 1000.0, 500.0, 0.0, 0.0,
                                  SH_MOTION_GROUND, SH_RANK_NORMAL, false);
    ShHookCtx s1; sh_hook_ctx_init(&s1); s1.unit_slot = e_el;
    sh_hooks_emit(&bus, b, SH_HOOK_ENEMY_SPAWN, &s1);
    ShHookCtx s2; sh_hook_ctx_init(&s2); s2.unit_slot = e_nm;
    sh_hooks_emit(&bus, b, SH_HOOK_ENEMY_SPAWN, &s2);
    assert(APPROX(sh_unit_stats(b, &b->units[e_el])->atk, 400.0, 1e-6));
    assert(APPROX(sh_unit_stats(b, &b->units[e_nm])->atk, 500.0, 1e-6));

    free(cr);
    sh_battle_destroy(b);
    sh_hooks_destroy(&bus);
}

int main(void) {
    RUN_TEST(test_enemy_reborn_prio1000);
    RUN_TEST(test_enemy_stealth_restore);
    RUN_TEST(test_enemy_thorns_reflection_cap_chalice);
    RUN_TEST(test_enemy_explode_split_dot_times);
    RUN_TEST(test_boss_erosion_phase_skill_part);
    RUN_TEST(test_revive_priority_order);
    RUN_TEST(test_fatal_priority_order);
    RUN_TEST(test_core_and_addon_bonds);
    RUN_TEST(test_steam_heart_and_item_scopes);
    RUN_TEST(test_garrisons_and_weakness);
    RUN_TEST(test_bands_and_choices);

    printf("test_content_rules: ALL %d tests PASSED\n", g_tests_passed);
    return 0;
}
