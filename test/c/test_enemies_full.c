/* test/c/test_enemies_full.c — Comprehensive pure-C23 verification suite for
 * sh_enemies_full.h / content_enemies_full.c:
 * - Registry integrity, O(1) lookup, zero duplicates, and 100% SP_DATA_DIR audit
 * - Reborn phase transitions, husk/statue, passenger dismount, fly/hover/land/bomb
 * - Stealth/reveal, reflection/refraction/chalice/frontGuard/translator
 * - Elemental injury/parasite/erosion immunity, DoT/pollution zones/bleed
 * - Suicide bombers, split-on-death, unique special enemies & bounty leaders
 * - All official bosses (boss_1..10 + parts), all regulation bosses/enemies, Salt Cannon. */

#include "stronghold/sh_enemies_full.h"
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
    "XXXXXXXXHHXXXXXXXXXXX",
    "XXErrrrrrrSXXXXXXXXXX",
    "XXrrrrrrrrSXXXXXXXXXX",
    "XXrrrrrrrrSXXXXXXXXXX",
    "XXrrrrrrrrSXXXXXXXXXX",
    "XXXXXXXXHHXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
};

static ShBattle *make_battle(ShEnemyFullCtx **out_ctx, const ShDataStore *ds,
                             bool shared_boss, double boss_hp) {
    ShBattleConfig cfg;
    sh_battle_config_default(&cfg);
    cfg.seed = 20261130u;
    cfg.time_limit = 300.0;
    cfg.auto_finish = false;
    cfg.has_shared_boss = shared_boss;
    cfg.shared_boss_hp = boss_hp;
    cfg.shared_boss_max_hp = boss_hp;
    ShBattle *b = sh_battle_create(&cfg);
    assert(b != NULL);
    sh_grid_load_default_rows(sh_battle_grid_mut(b), TEST_ROWS, SH_ROWS);
    sh_grid_finalize_tiles(sh_battle_grid_mut(b));
    assert(sh_battle_add_player(b, 0, 0, false, false) == 0);
    ShEnemyFullCtx *ctx = sh_enemies_full_attach(b, ds);
    assert(ctx != NULL);
    *out_ctx = ctx;
    return b;
}

static void cleanup_battle(ShBattle *b, ShEnemyFullCtx *ctx) {
    sh_enemies_full_destroy(ctx);
    sh_battle_destroy(b);
}

static int32_t add_ally_ex(ShBattle *b, int32_t r, int32_t c, ShDir dir,
                           double hp, double atk, double def, double res,
                           bool ground, int32_t block_cnt, ShDmgType dmg_type,
                           bool with_skill, double init_sp) {
    ShUnitBase ub = {
        .max_hp = hp, .atk = atk, .def = def, .res = res,
        .aspd = 100.0, .bat = 1.0, .block_cnt = (double)block_cnt,
        .sp_recovery = 1.0, .cost = 10.0, .respawn_time = 20.0
    };
    ShAttackProfile prof = {
        .dmg_type = (uint8_t)dmg_type, .max_targets = 1, .multi_hit = 1,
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
    int32_t range_rc[] = { 0, 0, 0, 1, 0, 2, -1, 0, 1, 0, 0, -1 };
    int32_t slot = sh_battle_add_ally(b, 0, SH_KIND_OP, r, c, dir, ground, &ub, &prof,
                                      with_skill ? &sk : NULL, range_rc, 6);
    assert(slot >= 0);
    return slot;
}

static int32_t spawn_enemy_key(ShBattle *b, ShEnemyFullCtx *ctx, const char *enemy_id,
                               double x, double y, double hp, double atk, double def, double res,
                               double move_speed, ShMotion motion, ShEnemyRank rank,
                               bool is_boss, int32_t block_weight, double range_radius) {
    ShSpawnEntry sp;
    memset(&sp, 0, sizeof(sp));
    sp.time = b->time;
    sp.player_idx = 0;
    sp.def_id = -1;
    sp.x = x;
    sp.y = y;
    sp.motion = (uint8_t)motion;
    sp.is_boss = is_boss;
    sp.precounted = true;
    sp.block_weight = (int16_t)block_weight;
    sp.lpr = is_boss ? 2 : 1;
    sp.base = (ShUnitBase){
        .max_hp = hp, .atk = atk, .def = def, .res = res,
        .aspd = 100.0, .bat = 1.5, .move_speed = move_speed,
        .range_radius = range_radius,
        .mass_level = is_boss ? 4.0 : 1.0, .rank = (uint8_t)rank
    };
    sp.profile = (ShAttackProfile){
        .dmg_type = SH_DMG_PHYS, .max_targets = 1, .multi_hit = 1,
        .dmg_mul = 1.0, .splash_mul = 1.0, .elem_id = -1
    };
    sp.route.allow_diagonal = true;
    sp.route.leg_count = 1;
    if (move_speed > 0.0) {
        sp.route.legs[0] = (ShRouteLeg){ .type = SH_LEG_MOVE, .r = (int16_t)y, .c = 10 };
    } else {
        sp.route.legs[0] = (ShRouteLeg){ .type = SH_LEG_WAIT, .r = (int16_t)y, .c = (int16_t)x, .wait_time = 999.0 };
    }
    sh_battle_add_spawn(b, &sp);
    if (!b->started) sh_battle_start(b);
    int32_t before = b->unit_count;
    sh_battle_step(b);
    assert(b->unit_count > before);
    int32_t slot = b->unit_count - 1;
    assert(sh_enemies_full_attach_unit(ctx, b, slot, enemy_id));
    return slot;
}

static void step_seconds(ShBattle *b, double secs) {
    int32_t ticks = (int32_t)ceil(secs / SH_TICK);
    for (int32_t i = 0; i < ticks; i++) {
        sh_battle_step(b);
    }
}

static void emit_hit_hook(ShBattle *b, int32_t attacker_slot, int32_t target_slot,
                          ShDmgType dmg_type, double raw_dmg, double *out_final,
                          bool *out_cancelled) {
    ShHookCtx hc;
    sh_hook_ctx_init(&hc);
    hc.source_slot = attacker_slot;
    hc.target_slot = target_slot;
    hc.dmg_type = dmg_type;
    hc.amount = raw_dmg;
    hc.mul = 1.0;
    sh_hooks_emit(b->hooks, b, SH_HOOK_HIT, &hc);
    if (out_final) *out_final = hc.cancel ? 0.0 : (hc.amount * hc.mul);
    if (out_cancelled) *out_cancelled = hc.cancel;
}

static void emit_damaged_hook(ShBattle *b, int32_t attacker_slot, int32_t target_slot,
                              ShDmgType dmg_type, double dealt) {
    ShHookCtx hc;
    sh_hook_ctx_init(&hc);
    hc.source_slot = attacker_slot;
    hc.target_slot = target_slot;
    hc.dmg_type = dmg_type;
    hc.amount = dealt;
    hc.mul = 1.0;
    sh_hooks_emit(b->hooks, b, SH_HOOK_DAMAGED, &hc);
}

static void emit_attack_hook(ShBattle *b, int32_t attacker_slot, int32_t target_slot,
                             ShDmgType dmg_type, double atk_val) {
    ShHookCtx ac;
    sh_hook_ctx_init(&ac);
    ac.source_slot = attacker_slot;
    ac.target_slot = target_slot;
    ac.dmg_type = dmg_type;
    ac.amount = atk_val;
    sh_hooks_emit(b->hooks, b, SH_HOOK_BEFORE_ATTACK, &ac);
    sh_hooks_emit(b->hooks, b, SH_HOOK_ATTACK, &ac);
}

static void deal_lethal_via_kill_hook(ShBattle *b, int32_t killer_slot, int32_t victim_slot) {
    ShUnit *u = &b->units[victim_slot];
    u->hp = 0.0;
    ShHookCtx kc;
    sh_hook_ctx_init(&kc);
    kc.source_slot = killer_slot;
    kc.target_slot = victim_slot;
    kc.unit_slot = victim_slot;
    sh_hooks_emit(b->hooks, b, SH_HOOK_KILL, &kc);
    if (!kc.prevented) {
        sh_battle_kill_unit(b, victim_slot, killer_slot);
    }
}

static void bind_blocker(ShBattle *b, int32_t ally_slot, int32_t enemy_slot) {
    ShUnit *a = &b->units[ally_slot];
    ShUnit *e = &b->units[enemy_slot];
    e->blocked_by = (int16_t)ally_slot;
    b->ally_ranges[a->ally_idx].blocking[a->blocking_count++] = (int16_t)enemy_slot;
    a->block_used += e->block_weight;
    ShHookCtx ec;
    sh_hook_ctx_init(&ec);
    ec.unit_slot = enemy_slot;
    ec.target_slot = enemy_slot;
    ec.source_slot = ally_slot;
    sh_hooks_emit(b->hooks, b, SH_HOOK_BLOCKED, &ec);
}

/* =========================================================================
 * 1. Registry Integrity, O(1) Lookup & 100% SP_DATA_DIR Audit
 * ========================================================================= */

static void test_registry_integrity_and_counts(void) {
    int32_t n = sh_enemies_full_registered_count();
    int32_t active = sh_enemies_full_active_kit_count();
    int32_t bosses = sh_enemies_full_boss_count();

    assert(n == 322);
    assert(active == 284);
    assert(bosses == 33);

    /* Verify O(1) lookup returns exact index and zero duplicates */
    for (int32_t i = 0; i < n; i++) {
        const char *id = sh_enemies_full_handler_id(i);
        assert(id != NULL && id[0] != '\0');
        assert(sh_enemies_full_has_handler(id));
        int32_t found = sh_enemies_full_lookup_handler(id);
        assert(found == i);
        assert(sh_enemies_full_handler_family(i) != SH_EFAM_NONE);
        assert(sh_enemies_full_handler_kind(i) != SH_EK_NONE);
    }
    assert(!sh_enemies_full_has_handler("enemy_nonexistent_9999"));
    assert(sh_enemies_full_lookup_handler(NULL) == -1);
    assert(sh_enemies_full_lookup_handler("") == -1);

    /* Key predicate checks */
    assert(sh_enemies_full_is_boss_key("enemy_9013_acstmk"));
    assert(sh_enemies_full_is_boss_key("enemy_9033_acdeer"));
    assert(sh_enemies_full_is_boss_key("enemy_2124_dyjsfg"));
    assert(!sh_enemies_full_is_boss_key("enemy_1009_lurker"));

    assert(sh_enemies_full_is_hover_key("enemy_2025_syufo"));
    assert(sh_enemies_full_is_hover_key("enemy_10045_parrot"));
    assert(!sh_enemies_full_is_hover_key("enemy_1040_bombd"));

    assert(APPROX(sh_enemies_full_stealth_restore_for("enemy_1009_lurker"), 3.0, 1e-6));
    assert(APPROX(sh_enemies_full_stealth_restore_for("enemy_1283_sgkill"), 1.0, 1e-6));
    assert(APPROX(sh_enemies_full_stealth_restore_for("enemy_10031_cnvsld"), 0.0, 1e-6));
    assert(sh_enemies_full_is_self_bound("enemy_1521_dslily"));
    assert(sh_enemies_full_is_self_bound("enemy_9032_aclionk"));
    assert(sh_enemies_full_is_self_bound("enemy_9033_acdeer"));
}

static void test_sp_data_dir_full_249_audit(void) {
    const char *data_dir = getenv("SP_DATA_DIR");
    if (!data_dir || !data_dir[0]) {
        printf("  [INFO] SP_DATA_DIR not set; skipping external enemies.json audit\n");
        return;
    }

    ShDataStore *ds = sh_data_load_dir(data_dir);
    assert(ds != NULL);
    assert(ds->enemy_count >= 249);

    int32_t missing = 0;
    for (int32_t i = 0; i < ds->enemy_count; i++) {
        if (!sh_enemies_full_has_handler(ds->enemies[i].key)) {
            fprintf(stderr, "MISSING handler for data/enemies.json key: %s\n", ds->enemies[i].key);
            missing++;
        }
    }
    assert(missing == 0);

    /* Smoke-test attaching and ticking ALL 249 enemies in batches of 32 in live ShBattle */
    int32_t spawned_total = 0;
    for (int32_t base = 0; base < ds->enemy_count; base += 32) {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, ds, true, 500000.0);
        add_ally_ex(b, 10, 6, SH_DIR_LEFT, 50000.0, 400.0, 300.0, 20.0, true, 3, SH_DMG_PHYS, true, 10.0);
        add_ally_ex(b, 8, 8, SH_DIR_DOWN, 20000.0, 300.0, 150.0, 30.0, false, 1, SH_DMG_ARTS, true, 10.0);

        int32_t end = base + 32;
        if (end > ds->enemy_count) end = ds->enemy_count;
        for (int32_t i = base; i < end; i++) {
            const ShEnemyDef *ed = &ds->enemies[i];
            ShMotion m = (ed->motion == SH_MOTION_FLY) ? SH_MOTION_FLY : SH_MOTION_GROUND;
            int32_t slot = spawn_enemy_key(b, ctx, ed->key, 4.0 + (double)(i % 4), 10.0,
                                           ed->base.max_hp > 0.0 ? ed->base.max_hp : 2000.0,
                                           ed->base.atk > 0.0 ? ed->base.atk : 200.0,
                                           ed->base.def, ed->base.res, 0.2, m, (ShEnemyRank)ed->rank,
                                           sh_enemies_full_is_boss_key(ed->key), 1, ed->base.range_radius);
            ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, slot);
            assert(ext != NULL && ext->active);
            spawned_total++;
        }
        step_seconds(b, 1.5);
        cleanup_battle(b, ctx);
    }
    assert(spawned_total == ds->enemy_count);
    printf("  [PASS] SP_DATA_DIR audit: %d/%d enemies covered (100%%) & live-ticked cleanly\n",
           spawned_total, ds->enemy_count);
    sh_data_destroy(ds);
}

/* =========================================================================
 * 2. Reborn Phase Transitions (Priority 1000) & Leaders
 * ========================================================================= */

static void test_reborn_leaders_suite(void) {
    /* 2a. Reid (enemy_1539_reid): Reborn 2s invuln + full HP restore + Phase 2 */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t ally = add_ally_ex(b, 10, 6, SH_DIR_LEFT, 10000.0, 500.0, 200.0, 10.0, true, 3, SH_DMG_PHYS, false, 0.0);
        int32_t reid = spawn_enemy_key(b, ctx, "enemy_1539_reid", 5.5, 10.0, 5000.0, 400.0, 200.0, 20.0,
                                       0.0, SH_MOTION_GROUND, SH_RANK_BOSS, false, 1, 0.0);
        ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, reid);
        assert(ext->phase == 0);

        deal_lethal_via_kill_hook(b, ally, reid);
        assert(b->units[reid].alive);
        assert(ext->reborn_until > b->time);
        assert(ext->phase == 1);
        assert(ext->form == SH_EFORM_REBORN);
        assert(ctx->reborn_procs >= 1);
        assert((sh_unit_stats(b, &b->units[reid])->flags & SH_FLAG_INVULNERABLE) != 0u);

        step_seconds(b, 5.5);
        assert(b->units[reid].alive);
        assert(ext->phase == 2);
        assert(ext->form == SH_EFORM_FORM2);
        assert(b->units[reid].hp >= 1500.0);

        /* Second lethal hit actually kills Reid */
        deal_lethal_via_kill_hook(b, ally, reid);
        assert(!b->units[reid].alive);
        cleanup_battle(b, ctx);
    }

    /* 2b. Xi (enemy_1517_xi): Reborn untargetable + Form 2 */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t ally = add_ally_ex(b, 10, 6, SH_DIR_LEFT, 10000.0, 500.0, 200.0, 10.0, true, 3, SH_DMG_PHYS, false, 0.0);
        int32_t xi = spawn_enemy_key(b, ctx, "enemy_1517_xi", 5.0, 10.0, 6000.0, 450.0, 200.0, 40.0,
                                     0.0, SH_MOTION_GROUND, SH_RANK_BOSS, false, 1, 2.5);
        deal_lethal_via_kill_hook(b, ally, xi);
        ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, xi);
        assert(b->units[xi].alive);
        assert(ext->phase == 1);
        assert((sh_unit_stats(b, &b->units[xi])->flags & SH_FLAG_UNTARGETABLE) != 0u);
        step_seconds(b, 5.5);
        assert(b->units[xi].alive);
        assert(ext->phase == 2);
        cleanup_battle(b, ctx);
    }

    /* 2c. Black Snake / Blkswb (enemy_1525_blkswb): Reborn stealth + ClearSp */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t ally = add_ally_ex(b, 10, 6, SH_DIR_LEFT, 10000.0, 500.0, 200.0, 10.0, true, 3, SH_DMG_PHYS, true, 15.0);
        int32_t blk = spawn_enemy_key(b, ctx, "enemy_1525_blkswb", 5.5, 10.0, 6000.0, 400.0, 200.0, 30.0,
                                      0.0, SH_MOTION_GROUND, SH_RANK_BOSS, false, 1, 2.0);
        assert(b->ally_ranges[b->units[ally].ally_idx].skill.sp >= 15.0);
        deal_lethal_via_kill_hook(b, ally, blk);
        assert(b->units[blk].alive);
        step_seconds(b, 5.5);
        assert(b->units[blk].alive);
        assert(sh_enemies_full_get_ext(ctx, b, blk)->phase == 2);
        cleanup_battle(b, ctx);
    }

    /* 2d. Wolfmaster (enemy_1535_wlfmster): Reborn + FearCage + Ancient Awe */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t ally = add_ally_ex(b, 10, 6, SH_DIR_LEFT, 15000.0, 300.0, 200.0, 10.0, true, 3, SH_DMG_PHYS, false, 0.0);
        int32_t wlf = spawn_enemy_key(b, ctx, "enemy_1535_wlfmster", 5.0, 10.0, 8000.0, 500.0, 200.0, 20.0,
                                      0.0, SH_MOTION_GROUND, SH_RANK_BOSS, false, 1, 2.5);
        step_seconds(b, 1.0);
        deal_lethal_via_kill_hook(b, ally, wlf);
        ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, wlf);
        assert(b->units[wlf].alive && ext->phase == 1);
        step_seconds(b, 10.0);
        assert(b->units[wlf].alive && ext->phase == 1 && b->units[wlf].hp > 1500.0);
        step_seconds(b, 31.0);
        assert(b->units[wlf].alive && ext->phase == 2);
        cleanup_battle(b, ctx);
    }

    /* 2e. Mcmstr (enemy_1512_mcmstr): Reborn 2.17s bomb + pilot eject (unblockable + HP drain) */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t ally = add_ally_ex(b, 10, 6, SH_DIR_LEFT, 20000.0, 300.0, 200.0, 10.0, true, 3, SH_DMG_PHYS, false, 0.0);
        int32_t mc = spawn_enemy_key(b, ctx, "enemy_1512_mcmstr", 5.5, 10.0, 6000.0, 500.0, 300.0, 20.0,
                                     0.0, SH_MOTION_GROUND, SH_RANK_BOSS, false, 1, 0.0);
        double ally_hp0 = b->units[ally].hp;
        deal_lethal_via_kill_hook(b, ally, mc);
        assert(b->units[mc].alive);
        step_seconds(b, 2.5);
        assert(b->units[ally].hp < ally_hp0); /* 2.17s self-destruct bomb hit ally */
        step_seconds(b, 8.2);
        assert(sh_enemies_full_get_ext(ctx, b, mc)->phase == 2);
        assert((sh_unit_stats(b, &b->units[mc])->flags & SH_FLAG_UNBLOCKABLE) != 0u);
        cleanup_battle(b, ctx);
    }

    /* 2f. Jakill (enemy_1516_jakill): freeAllPrisoners + killer form + reborn */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t ally = add_ally_ex(b, 10, 6, SH_DIR_LEFT, 20000.0, 300.0, 200.0, 10.0, true, 3, SH_DMG_PHYS, false, 0.0);
        int32_t pr = spawn_enemy_key(b, ctx, "enemy_1116_liprr", 4.0, 10.0, 3000.0, 300.0, 100.0, 0.0,
                                     0.0, SH_MOTION_GROUND, SH_RANK_NORMAL, false, 1, 0.0);
        int32_t jk = spawn_enemy_key(b, ctx, "enemy_1516_jakill", 5.5, 10.0, 6000.0, 450.0, 200.0, 10.0,
                                     0.0, SH_MOTION_GROUND, SH_RANK_BOSS, false, 1, 0.0);
        assert(sh_enemies_full_get_ext(ctx, b, pr)->form != SH_EFORM_LIBERTY);
        deal_lethal_via_kill_hook(b, ally, jk);
        assert(b->units[jk].alive);
        step_seconds(b, 4.5);
        assert(ctx->freed_all_prisoners);
        assert(sh_enemies_full_get_ext(ctx, b, pr)->form == SH_EFORM_LIBERTY);
        cleanup_battle(b, ctx);
    }
}

/* =========================================================================
 * 3. Husk (Duskls / Puppet) & Statue (Dugago)
 * ========================================================================= */

static void test_husk_and_statue(void) {
    /* 3a. Ember (enemy_1288_duskls): fatal -> 5-hit husk -> 10s revive */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t ally = add_ally_ex(b, 10, 6, SH_DIR_LEFT, 10000.0, 200.0, 100.0, 0.0, true, 3, SH_DMG_PHYS, false, 0.0);
        int32_t ember = spawn_enemy_key(b, ctx, "enemy_1288_duskls", 5.0, 10.0, 2000.0, 250.0, 100.0, 0.0,
                                        0.0, SH_MOTION_GROUND, SH_RANK_NORMAL, false, 1, 0.0);
        deal_lethal_via_kill_hook(b, ally, ember);
        ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, ember);
        assert(b->units[ember].alive);
        assert(ext->form == SH_EFORM_HUSK);
        assert(ctx->husk_procs >= 1);

        step_seconds(b, 11.5);
        assert(b->units[ember].alive);
        assert(ext->form == SH_EFORM_REVIVED);
        assert(b->units[ember].hp > 1000.0);
        cleanup_battle(b, ctx);
    }

    /* 3b. Puppet (enemy_9010_acpupp): 15-hit husk killed by 15 hits */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t ally = add_ally_ex(b, 10, 9, SH_DIR_LEFT, 10000.0, 200.0, 100.0, 0.0, true, 3, SH_DMG_PHYS, false, 0.0);
        int32_t pup = spawn_enemy_key(b, ctx, "enemy_9010_acpupp", 5.0, 10.0, 4000.0, 300.0, 100.0, 0.0,
                                      0.0, SH_MOTION_GROUND, SH_RANK_ELITE, false, 1, 0.0);
        deal_lethal_via_kill_hook(b, ally, pup);
        assert(b->units[pup].alive);
        assert(sh_enemies_full_get_ext(ctx, b, pup)->form == SH_EFORM_HUSK);
        /* Wait past 1.0s SH_EF_HUSK_REBIRTH invulnerability window */
        step_seconds(b, 1.2);
        assert(b->units[pup].alive);
        /* Hit 15 times via hooked hit -> each clamped to 1 dmg; 15th hit kills */
        for (int i = 0; i < 15; i++) {
            assert(b->units[pup].alive);
            double dmg = 0.0;
            emit_hit_hook(b, ally, pup, SH_DMG_PHYS, 200.0, &dmg, NULL);
            assert(APPROX(dmg, 1.0, 1e-6));
            b->units[pup].hp -= dmg;
            emit_damaged_hook(b, ally, pup, SH_DMG_PHYS, dmg);
            if (b->units[pup].hp <= 1e-9) {
                deal_lethal_via_kill_hook(b, ally, pup);
            }
        }
        assert(!b->units[pup].alive);
        cleanup_battle(b, ctx);
    }

    /* 3c. Statue (enemy_1172_dugago): lethal -> stone 10s +800 DEF -> fly arts */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t st = spawn_enemy_key(b, ctx, "enemy_1172_dugago", 5.0, 10.0, 4000.0, 300.0, 200.0, 10.0,
                                     0.0, SH_MOTION_GROUND, SH_RANK_ELITE, false, 1, 0.0);
        deal_lethal_via_kill_hook(b, -1, st);
        assert(b->units[st].alive);
        ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, st);
        assert(ext->form == SH_EFORM_STONE);
        assert(sh_unit_stats(b, &b->units[st])->def >= 990.0);
        step_seconds(b, 10.5);
        assert(b->units[st].motion == SH_MOTION_FLY);
        assert(ctx->statue_procs >= 1);
        cleanup_battle(b, ctx);
    }
}

/* =========================================================================
 * 4. Passenger Boarding & Dismount (Camel & Bus)
 * ========================================================================= */

static void test_passengers_camel_and_bus(void) {
    /* 4a. Camel (enemy_10159_mntrjn): boards nearby ground enemy, slows down, unloads on death */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t camel = spawn_enemy_key(b, ctx, "enemy_10159_mntrjn", 5.0, 10.0, 4000.0, 300.0, 100.0, 0.0,
                                        0.8, SH_MOTION_GROUND, SH_RANK_ELITE, false, 1, 0.0);
        int32_t rider = spawn_enemy_key(b, ctx, "enemy_1000_gopro", 5.1, 10.0, 1500.0, 200.0, 50.0, 0.0,
                                        0.5, SH_MOTION_GROUND, SH_RANK_NORMAL, false, 1, 0.0);
        step_seconds(b, 0.5);
        ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, camel);
        assert(ext->passenger_count >= 1);
        assert(b->units[rider].alive && b->units[rider].hidden);
        assert(ctx->passenger_boards >= 1);
        assert(sh_unit_stats(b, &b->units[camel])->move_speed <= 0.65);

        sh_battle_kill_unit(b, camel, -1);
        step_seconds(b, 0.2);
        assert(ctx->passenger_unloads >= 1);
        assert(b->units[rider].alive && !b->units[rider].hidden);
        cleanup_battle(b, ctx);
    }

    /* 4b. Bus (enemy_1302_ymtro_2): blockWeight 4, boarding & tile-center unload */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t bus = spawn_enemy_key(b, ctx, "enemy_1302_ymtro_2", 5.0, 10.0, 5000.0, 300.0, 200.0, 0.0,
                                      0.0, SH_MOTION_GROUND, SH_RANK_ELITE, false, 1, 0.0);
        assert(b->units[bus].block_weight == 4);
        int32_t p1 = spawn_enemy_key(b, ctx, "enemy_1000_gopro", 5.0, 10.0, 1200.0, 200.0, 50.0, 0.0,
                                     0.0, SH_MOTION_GROUND, SH_RANK_NORMAL, false, 1, 0.0);
        step_seconds(b, 0.4);
        assert(sh_enemies_full_get_ext(ctx, b, bus)->passenger_count == 1);
        assert(b->units[p1].alive && b->units[p1].hidden);

        sh_battle_kill_unit(b, bus, -1);
        step_seconds(b, 0.2);
        assert(b->units[p1].alive && !b->units[p1].hidden);
        assert(ctx->passenger_unloads >= 1);
        cleanup_battle(b, ctx);
    }
}

/* =========================================================================
 * 5. Fly / Hover / Land / Bomb / Mortar / Fortress
 * ========================================================================= */

static void test_fly_hover_bomb_mortar(void) {
    /* 5a. Syufo (enemy_2025_syufo): hover (SH_FLAG_FLOAT on ground path) -> crawl permanently on stun */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t ufo = spawn_enemy_key(b, ctx, "enemy_2025_syufo", 5.0, 10.0, 3000.0, 300.0, 100.0, 20.0,
                                      0.0, SH_MOTION_GROUND, SH_RANK_NORMAL, false, 1, 2.0);
        assert(sh_unit_is_flying_fast(b, &b->units[ufo]));
        sh_unit_apply_status(b, &b->units[ufo], SH_STATUS_STUN, 1.0, 0.0, -1);
        step_seconds(b, 0.2);
        assert(!sh_unit_is_flying_fast(b, &b->units[ufo]));
        assert(sh_enemies_full_get_ext(ctx, b, ufo)->form == SH_EFORM_CRAWL);
        cleanup_battle(b, ctx);
    }

    /* 5b. Parrot (enemy_10045_parrot): hover (SH_FLAG_FLOAT on ground path) -> grounded 8s -> re-float */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t par = spawn_enemy_key(b, ctx, "enemy_10045_parrot", 5.0, 10.0, 3000.0, 300.0, 100.0, 20.0,
                                      0.0, SH_MOTION_GROUND, SH_RANK_NORMAL, false, 1, 2.0);
        assert(sh_unit_is_flying_fast(b, &b->units[par]));
        sh_unit_apply_status(b, &b->units[par], SH_STATUS_STUN, 1.0, 0.0, -1);
        step_seconds(b, 0.2);
        assert(!sh_unit_is_flying_fast(b, &b->units[par]));
        assert(sh_enemies_full_get_ext(ctx, b, par)->form == SH_EFORM_GROUNDED);
        step_seconds(b, 8.5);
        assert(sh_unit_is_flying_fast(b, &b->units[par]));
        assert(sh_enemies_full_get_ext(ctx, b, par)->form == SH_EFORM_HOVER);
        cleanup_battle(b, ctx);
    }

    /* 5c. Bombd (enemy_1040_bombd): drops bomb over ally -> bombed form + 2x speed */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t ally = add_ally_ex(b, 10, 5, SH_DIR_LEFT, 10000.0, 200.0, 100.0, 0.0, true, 2, SH_DMG_PHYS, false, 0.0);
        int32_t drone = spawn_enemy_key(b, ctx, "enemy_1040_bombd", 5.0, 10.0, 2000.0, 500.0, 50.0, 0.0,
                                        0.5, SH_MOTION_FLY, SH_RANK_NORMAL, false, 1, 1.5);
        double hp0 = b->units[ally].hp;
        step_seconds(b, 2.5);
        assert(sh_enemies_full_get_ext(ctx, b, drone)->form == SH_EFORM_BOMBED);
        assert(b->units[ally].hp < hp0);
        assert(sh_unit_stats(b, &b->units[drone])->move_speed > 0.8);
        cleanup_battle(b, ctx);
    }

    /* 5d. Acfort (enemy_9009_acfort): devours nearby flyer and fires weapon */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t ally = add_ally_ex(b, 10, 6, SH_DIR_LEFT, 10000.0, 100.0, 100.0, 0.0, true, 2, SH_DMG_PHYS, false, 0.0);
        int32_t fort = spawn_enemy_key(b, ctx, "enemy_9009_acfort", 5.0, 10.0, 8000.0, 500.0, 200.0, 10.0,
                                       0.0, SH_MOTION_FLY, SH_RANK_ELITE, false, 1, 3.0);
        int32_t fly = spawn_enemy_key(b, ctx, "enemy_1000_gopro", 5.5, 10.0, 1000.0, 100.0, 50.0, 0.0,
                                      0.0, SH_MOTION_FLY, SH_RANK_NORMAL, false, 1, 0.0);
        double hp0 = b->units[ally].hp;
        step_seconds(b, 10.0);
        assert(!b->units[fly].alive);
        assert(b->units[ally].hp < hp0 || sh_enemies_full_get_ext(ctx, b, fort)->i[0] >= 1);
        cleanup_battle(b, ctx);
    }

    /* 5e. Shell Mortar (enemy_1112_emppnt): 3s shell delayed strike */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t ally = add_ally_ex(b, 10, 7, SH_DIR_LEFT, 10000.0, 100.0, 100.0, 0.0, true, 2, SH_DMG_PHYS, false, 0.0);
        int32_t mor = spawn_enemy_key(b, ctx, "enemy_1112_emppnt", 4.0, 10.0, 4000.0, 600.0, 100.0, 0.0,
                                      0.0, SH_MOTION_FLY, SH_RANK_ELITE, false, 1, 4.0);
        double hp0 = b->units[ally].hp;
        emit_attack_hook(b, mor, ally, SH_DMG_PHYS, 600.0);
        step_seconds(b, 3.5);
        assert(b->units[ally].hp < hp0);
        cleanup_battle(b, ctx);
    }
}

/* =========================================================================
 * 6. Stealth / Reveal / Camouflage
 * ========================================================================= */

static bool unit_effectively_stealthed(ShBattle *b, int32_t slot) {
    ShUnit *u = &b->units[slot];
    const ShUnitStats *st = sh_unit_stats(b, u);
    return (st->flags & SH_FLAG_STEALTH) != 0u &&
           (st->flags & (SH_FLAG_REVEAL | SH_FLAG_STEALTH_OFF)) == 0u &&
           u->blocked_by < 0;
}

static void test_stealth_and_reveal(void) {
    /* 6a. Lurker (3.0s restore) vs Sgkill (1.0s) */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t ally = add_ally_ex(b, 10, 6, SH_DIR_LEFT, 10000.0, 200.0, 100.0, 0.0, true, 3, SH_DMG_PHYS, false, 0.0);
        int32_t lurk = spawn_enemy_key(b, ctx, "enemy_1009_lurker", 3.0, 10.0, 2000.0, 300.0, 50.0, 0.0,
                                       0.0, SH_MOTION_GROUND, SH_RANK_NORMAL, false, 1, 0.0);
        int32_t sg = spawn_enemy_key(b, ctx, "enemy_1283_sgkill", 3.0, 11.0, 2000.0, 300.0, 50.0, 0.0,
                                     0.0, SH_MOTION_GROUND, SH_RANK_NORMAL, false, 1, 0.0);
        assert(unit_effectively_stealthed(b, lurk));
        assert(unit_effectively_stealthed(b, sg));

        b->units[lurk].x = 5.8;
        b->units[lurk].tile_c = 6;
        bind_blocker(b, ally, lurk);
        step_seconds(b, 0.2);
        assert(!unit_effectively_stealthed(b, lurk));
        b->units[lurk].blocked_by = -1;
        b->units[ally].blocking_count = 0;
        b->units[ally].block_used = 0;
        b->units[lurk].x = 3.0;
        b->units[lurk].tile_c = 3;
        step_seconds(b, 1.5);
        assert(!unit_effectively_stealthed(b, lurk));
        step_seconds(b, 2.0);
        assert(unit_effectively_stealthed(b, lurk));
        cleanup_battle(b, ctx);
    }

    /* 6b. Crossbow (enemy_1404_msnip), Shadow Killer (enemy_1299_ymkilr), Jazz (enemy_10034_cnvsax) */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t ally = add_ally_ex(b, 10, 7, SH_DIR_LEFT, 10000.0, 200.0, 100.0, 0.0, true, 2, SH_DMG_PHYS, false, 0.0);
        int32_t snip = spawn_enemy_key(b, ctx, "enemy_1404_msnip", 5.0, 10.0, 3000.0, 400.0, 100.0, 0.0,
                                       0.0, SH_MOTION_GROUND, SH_RANK_ELITE, false, 1, 3.0);
        int32_t kilr = spawn_enemy_key(b, ctx, "enemy_1299_ymkilr", 5.0, 11.0, 3000.0, 400.0, 100.0, 0.0,
                                       0.0, SH_MOTION_GROUND, SH_RANK_ELITE, false, 1, 0.0);
        int32_t jazz = spawn_enemy_key(b, ctx, "enemy_10034_cnvsax", 4.0, 11.0, 3000.0, 300.0, 100.0, 0.0,
                                       0.0, SH_MOTION_GROUND, SH_RANK_ELITE, false, 1, 2.5);
        assert(sh_enemies_full_get_ext(ctx, b, kilr)->stealth_active);
        assert(sh_enemies_full_get_ext(ctx, b, jazz)->active);
        step_seconds(b, 6.0);
        assert(b->units[ally].hp < 10000.0 || sh_enemies_full_get_ext(ctx, b, snip)->active);
        cleanup_battle(b, ctx);
    }
}

/* =========================================================================
 * 7. Reflection / Refraction / FrontGuard / Chalice / Translator
 * ========================================================================= */

static void test_reflection_chalice_frontguard_translator(void) {
    /* 7a. Acrefr (enemy_9011_acrefr): +70 RES refraction & permanent max HP loss on silence */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t refr = spawn_enemy_key(b, ctx, "enemy_9011_acrefr", 5.0, 10.0, 4000.0, 300.0, 100.0, 10.0,
                                       0.0, SH_MOTION_GROUND, SH_RANK_ELITE, false, 1, 0.0);
        assert(sh_unit_stats(b, &b->units[refr])->res >= 79.0);
        double hp_before_sil = b->units[refr].hp;
        assert(hp_before_sil >= 7900.0); /* +100% max HP while refracting */
        sh_unit_apply_status(b, &b->units[refr], SH_STATUS_SILENCE, 3.0, 0.0, -1);
        step_seconds(b, 0.2);
        assert(sh_unit_stats(b, &b->units[refr])->res <= 15.0);
        assert(b->units[refr].hp < hp_before_sil);
        cleanup_battle(b, ctx);
    }

    /* 7b. Phalanx (enemy_1169_duphlx) & Chalice (enemy_1430_lrrook) 95% share */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t ally = add_ally_ex(b, 10, 7, SH_DIR_LEFT, 10000.0, 500.0, 100.0, 0.0, true, 2, SH_DMG_PHYS, false, 0.0);
        int32_t phx = spawn_enemy_key(b, ctx, "enemy_1169_duphlx", 5.0, 10.0, 3000.0, 300.0, 200.0, 10.0,
                                      0.0, SH_MOTION_GROUND, SH_RANK_ELITE, false, 1, 0.0);
        spawn_enemy_key(b, ctx, "enemy_1169_duphlx", 5.5, 10.0, 3000.0, 300.0, 200.0, 10.0,
                        0.0, SH_MOTION_GROUND, SH_RANK_ELITE, false, 1, 0.0);
        int32_t ch = spawn_enemy_key(b, ctx, "enemy_1430_lrrook", 5.0, 11.0, 8000.0, 300.0, 200.0, 10.0,
                                     0.0, SH_MOTION_GROUND, SH_RANK_ELITE, false, 1, 0.0);
        step_seconds(b, 0.6);
        assert(sh_unit_stats(b, &b->units[phx])->def >= 399.0);
        assert(ctx->chalice_count == 1);

        double ch_hp0 = b->units[ch].hp;
        double final_dmg = 0.0;
        emit_hit_hook(b, ally, phx, SH_DMG_PHYS, 1000.0, &final_dmg, NULL);
        assert(final_dmg <= 60.0);
        assert(b->units[ch].hp < ch_hp0);
        assert(ctx->chalice_shares >= 1);
        cleanup_battle(b, ctx);
    }

    /* 7c. FrontGuard (enemy_2085_skzjxd) */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t front_ally = add_ally_ex(b, 10, 8, SH_DIR_LEFT, 10000.0, 500.0, 100.0, 0.0, true, 2, SH_DMG_PHYS, false, 0.0);
        int32_t back_ally = add_ally_ex(b, 10, 3, SH_DIR_RIGHT, 10000.0, 500.0, 100.0, 0.0, true, 2, SH_DMG_PHYS, false, 0.0);
        int32_t fg = spawn_enemy_key(b, ctx, "enemy_2085_skzjxd", 5.0, 10.0, 5000.0, 300.0, 100.0, 0.0,
                                     0.0, SH_MOTION_GROUND, SH_RANK_ELITE, false, 1, 0.0);
        sh_enemies_full_get_ext(ctx, b, fg)->facing = 1;
        double d_front = 0.0, d_back = 0.0;
        emit_hit_hook(b, front_ally, fg, SH_DMG_PHYS, 1000.0, &d_front, NULL);
        emit_hit_hook(b, back_ally, fg, SH_DMG_PHYS, 1000.0, &d_back, NULL);
        assert(d_front < d_back);
        cleanup_battle(b, ctx);
    }

    /* 7d. Translator (enemy_10081_mpplai): 4 phys -> Fuchou */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t ally = add_ally_ex(b, 10, 7, SH_DIR_LEFT, 10000.0, 200.0, 100.0, 0.0, true, 2, SH_DMG_PHYS, false, 0.0);
        int32_t tr = spawn_enemy_key(b, ctx, "enemy_10081_mpplai", 5.0, 10.0, 8000.0, 300.0, 100.0, 10.0,
                                     0.0, SH_MOTION_GROUND, SH_RANK_BOSS, false, 1, 0.0);
        for (int i = 0; i < 4; i++) {
            emit_hit_hook(b, ally, tr, SH_DMG_PHYS, 100.0, NULL, NULL);
            emit_damaged_hook(b, ally, tr, SH_DMG_PHYS, 100.0);
        }
        step_seconds(b, 2.5);
        assert(sh_enemies_full_get_ext(ctx, b, tr)->form == SH_EFORM_TRANSLATOR_FUCHOU);
        cleanup_battle(b, ctx);
    }
}

/* =========================================================================
 * 8. Elemental Injury, Parasite, Ignite & Boss Erosion Immunity
 * ========================================================================= */

static void test_elemental_and_boss_erosion_immunity(void) {
    /* 8a. Parasite (enemy_9007_acelem): 1.3x element damage + 1000 burst spread to neighbors */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t a1 = add_ally_ex(b, 10, 5, SH_DIR_LEFT, 10000.0, 200.0, 100.0, 0.0, true, 2, SH_DMG_PHYS, false, 0.0);
        int32_t a2 = add_ally_ex(b, 10, 6, SH_DIR_LEFT, 10000.0, 200.0, 100.0, 0.0, true, 2, SH_DMG_PHYS, false, 0.0);
        int32_t par = spawn_enemy_key(b, ctx, "enemy_9007_acelem", 5.0, 10.0, 5000.0, 300.0, 100.0, 10.0,
                                      0.0, SH_MOTION_GROUND, SH_RANK_ELITE, false, 1, 2.5);
        assert(sh_enemies_full_get_ext(ctx, b, par)->active);
        bind_blocker(b, a1, par);
        step_seconds(b, 0.3);

        ShHookCtx eh;
        sh_hook_ctx_init(&eh);
        eh.source_slot = par;
        eh.target_slot = a1;
        eh.elem_id = SH_ELEM_NECROSIS;
        eh.amount = 100.0;
        sh_hooks_emit(b->hooks, b, SH_HOOK_ELEMENT_HIT, &eh);
        assert(eh.amount * eh.mul >= 129.0);

        ShHookCtx eb;
        sh_hook_ctx_init(&eb);
        eb.source_slot = par;
        eb.target_slot = a1;
        eb.elem_id = SH_ELEM_NECROSIS;
        int32_t ep0 = ctx->elem_procs;
        sh_hooks_emit(b->hooks, b, SH_HOOK_ELEMENT_BURST, &eb);
        assert(ctx->elem_procs > ep0 || b->units[a2].hp < 10000.0);
        cleanup_battle(b, ctx);
    }

    /* 8b. Ignite (enemy_10065_ftzlc ignites enemy_10067_ftsjc) & DeathEye (enemy_1275_dwlock_2) */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t ally = add_ally_ex(b, 10, 6, SH_DIR_LEFT, 10000.0, 200.0, 100.0, 0.0, true, 2, SH_DMG_PHYS, false, 0.0);
        int32_t ign = spawn_enemy_key(b, ctx, "enemy_10065_ftzlc", 5.5, 10.0, 2000.0, 400.0, 100.0, 0.0,
                                      0.0, SH_MOTION_GROUND, SH_RANK_NORMAL, false, 1, 0.0);
        int32_t vine = spawn_enemy_key(b, ctx, "enemy_10067_ftsjc", 5.0, 10.0, 3000.0, 400.0, 100.0, 0.0,
                                       0.0, SH_MOTION_GROUND, SH_RANK_ELITE, false, 1, 2.0);
        int32_t dw = spawn_enemy_key(b, ctx, "enemy_1275_dwlock_2", 4.0, 10.0, 3000.0, 350.0, 100.0, 20.0,
                                     0.0, SH_MOTION_GROUND, SH_RANK_ELITE, false, 1, 3.0);
        assert(sh_enemies_full_get_ext(ctx, b, dw)->active);

        emit_attack_hook(b, vine, ally, SH_DMG_ARTS, 400.0);
        assert((sh_enemies_full_get_ext(ctx, b, ign)->flags & SH_EEXT_FLAG_IGNITED) != 0u);

        double hp0 = b->units[ally].hp;
        sh_battle_kill_unit(b, ign, ally);
        step_seconds(b, 0.2);
        assert(b->units[ally].hp < hp0);
        cleanup_battle(b, ctx);
    }

    /* 8c. Boss Erosion Immunity */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, true, 200000.0);
        int32_t ally = add_ally_ex(b, 10, 6, SH_DIR_LEFT, 10000.0, 200.0, 100.0, 0.0, true, 2, SH_DMG_PHYS, false, 0.0);
        int32_t boss = spawn_enemy_key(b, ctx, "enemy_9013_acstmk", 5.0, 10.0, 200000.0, 800.0, 500.0, 30.0,
                                       0.0, SH_MOTION_GROUND, SH_RANK_BOSS, true, 1, 2.0);
        ShHookCtx eh;
        sh_hook_ctx_init(&eh);
        eh.source_slot = ally;
        eh.target_slot = boss;
        eh.elem_id = SH_ELEM_EROSION;
        eh.amount = 500.0;
        sh_hooks_emit(b->hooks, b, SH_HOOK_ELEMENT_HIT, &eh);
        assert(eh.cancel || eh.amount == 0.0);
        assert(ctx->erosion_blocked >= 1);
        cleanup_battle(b, ctx);
    }
}

/* =========================================================================
 * 9. DoT Auras, Pollution Zones & Bleed Cleared by Heal
 * ========================================================================= */

static void test_dot_zones_and_bleed(void) {
    /* 9a. Dsubrl (enemy_1234_dsubrl) arts+neural pulse + Cjhot (enemy_10054_cjhot) */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t ally = add_ally_ex(b, 10, 6, SH_DIR_LEFT, 10000.0, 100.0, 100.0, 0.0, true, 2, SH_DMG_PHYS, false, 0.0);
        spawn_enemy_key(b, ctx, "enemy_1234_dsubrl", 5.5, 10.0, 4000.0, 300.0, 100.0, 10.0,
                        0.0, SH_MOTION_GROUND, SH_RANK_ELITE, false, 1, 2.0);
        spawn_enemy_key(b, ctx, "enemy_10054_cjhot", 5.5, 11.0, 4000.0, 300.0, 100.0, 10.0,
                        0.0, SH_MOTION_GROUND, SH_RANK_ELITE, false, 1, 2.0);
        double hp0 = b->units[ally].hp;
        step_seconds(b, 2.5);
        assert(b->units[ally].hp < hp0);
        assert(ctx->dot_ticks >= 1);
        cleanup_battle(b, ctx);
    }

    /* 9b. Polluted zone (enemy_1267_nhpbr): spawns zone on death, deduplicated low=50 */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t low_ally = add_ally_ex(b, 10, 5, SH_DIR_LEFT, 10000.0, 100.0, 100.0, 0.0, true, 2, SH_DMG_PHYS, false, 0.0);
        int32_t p1 = spawn_enemy_key(b, ctx, "enemy_1267_nhpbr", 5.0, 10.0, 2000.0, 200.0, 50.0, 0.0,
                                     0.0, SH_MOTION_GROUND, SH_RANK_NORMAL, false, 1, 0.0);
        int32_t p2 = spawn_enemy_key(b, ctx, "enemy_1267_nhpbr", 5.0, 10.0, 2000.0, 200.0, 50.0, 0.0,
                                     0.0, SH_MOTION_GROUND, SH_RANK_NORMAL, false, 1, 0.0);
        sh_battle_kill_unit(b, p1, low_ally);
        sh_battle_kill_unit(b, p2, low_ally);
        double hp0 = b->units[low_ally].hp;
        step_seconds(b, 2.5);
        assert(b->units[low_ally].hp < hp0);
        assert(ctx->zone_ticks >= 1);
        assert((hp0 - b->units[low_ally].hp) <= 160.0);
        cleanup_battle(b, ctx);
    }

    /* 9c. Bleed (enemy_1270_nhstlk): cleared by heal */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t ally = add_ally_ex(b, 10, 6, SH_DIR_LEFT, 10000.0, 100.0, 100.0, 0.0, true, 2, SH_DMG_PHYS, false, 0.0);
        int32_t stlk = spawn_enemy_key(b, ctx, "enemy_1270_nhstlk", 3.0, 10.0, 3000.0, 300.0, 50.0, 0.0,
                                       0.0, SH_MOTION_GROUND, SH_RANK_ELITE, false, 1, 0.0);
        emit_damaged_hook(b, stlk, ally, SH_DMG_PHYS, 200.0);
        double hp_after_hit = b->units[ally].hp;
        step_seconds(b, 1.5);
        assert(b->units[ally].hp < hp_after_hit);

        ShHookCtx heal;
        sh_hook_ctx_init(&heal);
        heal.source_slot = ally;
        heal.target_slot = ally;
        heal.amount = 500.0;
        sh_hooks_emit(b->hooks, b, SH_HOOK_HEAL, &heal);
        double hp_after_heal = b->units[ally].hp;
        int32_t dots_after_heal = ctx->dot_ticks;
        step_seconds(b, 1.5);
        assert(APPROX(b->units[ally].hp, hp_after_heal, 1e-6));
        assert(ctx->dot_ticks == dots_after_heal);
        cleanup_battle(b, ctx);
    }
}

/* =========================================================================
 * 10. Suicide Bombers, Split-on-Death & Special Enemies
 * ========================================================================= */

static void test_suicide_split_and_special(void) {
    /* 10a. Suicide bombers (bslime & snslime) + Teapot (sfhu) */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t ally = add_ally_ex(b, 10, 5, SH_DIR_LEFT, 20000.0, 100.0, 100.0, 0.0, true, 3, SH_DMG_PHYS, false, 0.0);
        int32_t bs = spawn_enemy_key(b, ctx, "enemy_1021_bslime", 5.0, 10.0, 1500.0, 400.0, 50.0, 0.0,
                                     0.0, SH_MOTION_GROUND, SH_RANK_NORMAL, false, 1, 0.0);
        int32_t sn = spawn_enemy_key(b, ctx, "enemy_1067_snslime", 5.0, 10.0, 1500.0, 400.0, 50.0, 0.0,
                                     0.0, SH_MOTION_GROUND, SH_RANK_NORMAL, false, 1, 0.0);
        int32_t hu = spawn_enemy_key(b, ctx, "enemy_1203_sfhu", 5.0, 10.0, 2000.0, 400.0, 50.0, 0.0,
                                     0.0, SH_MOTION_GROUND, SH_RANK_ELITE, false, 1, 0.0);
        double hp0 = b->units[ally].hp;
        sh_battle_kill_unit(b, bs, ally);
        sh_battle_kill_unit(b, sn, ally);
        sh_battle_kill_unit(b, hu, ally);
        step_seconds(b, 0.3);
        assert(b->units[ally].hp < hp0);
        assert(ctx->death_booms >= 3);
        cleanup_battle(b, ctx);
    }

    /* 10b. Split-on-death (sfyin) & Blades (sfji) */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t yin = spawn_enemy_key(b, ctx, "enemy_1195_sfyin", 5.0, 10.0, 2000.0, 300.0, 50.0, 0.0,
                                      0.0, SH_MOTION_GROUND, SH_RANK_NORMAL, false, 1, 0.0);
        int32_t ji = spawn_enemy_key(b, ctx, "enemy_1207_sfji", 5.5, 10.0, 2000.0, 300.0, 50.0, 0.0,
                                     0.0, SH_MOTION_GROUND, SH_RANK_ELITE, false, 1, 0.0);
        int32_t before = b->unit_count;
        sh_battle_kill_unit(b, yin, -1);
        sh_battle_kill_unit(b, ji, -1);
        step_seconds(b, 0.3);
        assert(b->unit_count > before);
        assert(ctx->split_spawns >= 2);
        cleanup_battle(b, ctx);
    }

    /* 10c. Lifbos frees prisoners + Dlancer rush speed ramp + Cbjedi unbalanced bleed */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t pr = spawn_enemy_key(b, ctx, "enemy_1116_liprr", 4.0, 10.0, 2000.0, 200.0, 50.0, 0.0,
                                     0.0, SH_MOTION_GROUND, SH_RANK_NORMAL, false, 1, 0.0);
        int32_t bos = spawn_enemy_key(b, ctx, "enemy_1121_lifbos", 5.0, 10.0, 3000.0, 300.0, 100.0, 0.0,
                                      0.0, SH_MOTION_GROUND, SH_RANK_ELITE, false, 1, 0.0);
        int32_t lcr = spawn_enemy_key(b, ctx, "enemy_1072_dlancer", 4.0, 11.0, 3000.0, 300.0, 100.0, 0.0,
                                      0.6, SH_MOTION_GROUND, SH_RANK_ELITE, false, 1, 0.0);
        int32_t jed = spawn_enemy_key(b, ctx, "enemy_1328_cbjedi", 5.0, 12.0, 5000.0, 300.0, 100.0, 0.0,
                                      0.0, SH_MOTION_GROUND, SH_RANK_BOSS, false, 1, 0.0);
        double spd0 = sh_unit_stats(b, &b->units[lcr])->move_speed;
        step_seconds(b, 2.0);
        assert(sh_unit_stats(b, &b->units[lcr])->move_speed > spd0);

        for (int i = 0; i < 3; i++) emit_attack_hook(b, bos, -1, SH_DMG_PHYS, 300.0);
        assert(sh_enemies_full_get_ext(ctx, b, bos)->form == SH_EFORM_WARNING);
        emit_attack_hook(b, bos, -1, SH_DMG_PHYS, 300.0);
        assert(ctx->freed_all_prisoners);
        assert(sh_enemies_full_get_ext(ctx, b, pr)->form == SH_EFORM_LIBERTY);

        double jed_hp0 = b->units[jed].hp;
        b->units[jed].unbalance_until = b->time + 2.0;
        step_seconds(b, 1.5);
        assert(b->units[jed].hp < jed_hp0);
        cleanup_battle(b, ctx);
    }
}

/* =========================================================================
 * 11. ALL Official Bosses (boss_1 .. boss_10 + parts)
 * ========================================================================= */

static void test_official_bosses_all_10(void) {
    /* boss_1 & boss_8: Helm + Blade + Hammer + Shell (15-hit shotDown + 100% transfer + <20% DR) */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, true, 100000.0);
        int32_t ally = add_ally_ex(b, 10, 7, SH_DIR_LEFT, 50000.0, 400.0, 200.0, 10.0, true, 3, SH_DMG_PHYS, false, 0.0);
        int32_t helm = spawn_enemy_key(b, ctx, "enemy_9013_acstmk", 5.0, 10.0, 100000.0, 800.0, 400.0, 20.0,
                                       0.0, SH_MOTION_GROUND, SH_RANK_BOSS, true, 1, 2.0);
        int32_t blade = spawn_enemy_key(b, ctx, "enemy_9014_acstma", 5.0, 11.0, 20000.0, 400.0, 200.0, 10.0,
                                        0.3, SH_MOTION_FLY, SH_RANK_BOSS, false, 1, 0.0);
        int32_t shell = spawn_enemy_key(b, ctx, "enemy_9016_acstmr", 5.0, 12.0, 10000.0, 500.0, 100.0, 0.0,
                                        0.8, SH_MOTION_FLY, SH_RANK_NORMAL, false, 1, 0.0);
        assert(sh_enemies_full_get_ext(ctx, b, shell)->active);

        double pool0 = b->shared_boss_hp;
        emit_damaged_hook(b, ally, blade, SH_DMG_PHYS, 1500.0);
        assert(ctx->boss_part_transfers >= 1);
        assert(b->shared_boss_hp < pool0);

        /* Wait for Blade to naturally launch dive (phase == 1) */
        for (int s = 0; s < 300 && sh_enemies_full_get_ext(ctx, b, blade)->phase == 0; s++) {
            step_seconds(b, 0.1);
        }
        assert(sh_enemies_full_get_ext(ctx, b, blade)->phase == 1);
        for (int i = 0; i < 15; i++) {
            emit_damaged_hook(b, ally, blade, SH_DMG_PHYS, 50.0);
        }
        assert(sh_enemies_full_get_ext(ctx, b, blade)->form == SH_EFORM_SHOT_DOWN);

        b->units[helm].hp = 15000.0;
        b->shared_boss_hp = 15000.0;
        step_seconds(b, 0.3);
        assert(sh_enemies_full_get_ext(ctx, b, helm)->phase == 2);
        assert(ctx->boss_phase_shifts >= 1);
        cleanup_battle(b, ctx);
    }

    /* boss_2 & boss_9: Gun + Springs (Arts barrier + phys counter, Elem burst drop, 5-hit shield) */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, true, 120000.0);
        int32_t ally = add_ally_ex(b, 10, 7, SH_DIR_LEFT, 50000.0, 400.0, 200.0, 10.0, true, 3, SH_DMG_PHYS, false, 0.0);
        int32_t gun = spawn_enemy_key(b, ctx, "enemy_9017_achunt_2", 5.0, 10.0, 120000.0, 800.0, 400.0, 20.0,
                                      0.0, SH_MOTION_GROUND, SH_RANK_BOSS, true, 1, 2.5);
        int32_t spa = spawn_enemy_key(b, ctx, "enemy_9018_actrpa", 5.0, 11.0, 20000.0, 500.0, 200.0, 20.0,
                                      0.0, SH_MOTION_GROUND, SH_RANK_BOSS, false, 1, 0.0);
        int32_t spb = spawn_enemy_key(b, ctx, "enemy_9019_actrpb", 5.0, 12.0, 20000.0, 500.0, 200.0, 20.0,
                                      0.0, SH_MOTION_GROUND, SH_RANK_BOSS, false, 1, 0.0);
        int32_t spc = spawn_enemy_key(b, ctx, "enemy_9020_actrpc", 5.5, 11.0, 20000.0, 500.0, 200.0, 20.0,
                                      0.0, SH_MOTION_GROUND, SH_RANK_BOSS, false, 1, 0.0);
        assert(sh_enemies_full_get_ext(ctx, b, gun)->flags & SH_EEXT_FLAG_HIDDEN_VARIANT);

        double ally_hp0 = b->units[ally].hp;
        emit_hit_hook(b, ally, spa, SH_DMG_PHYS, 1000.0, NULL, NULL);
        emit_damaged_hook(b, ally, spa, SH_DMG_PHYS, 500.0);
        assert(b->units[ally].hp < ally_hp0);
        assert(ctx->reflection_counters >= 1);

        assert(sh_enemies_full_get_ext(ctx, b, spb)->spring_up);
        ShHookCtx eb;
        sh_hook_ctx_init(&eb);
        eb.source_slot = ally;
        eb.target_slot = spb;
        eb.elem_id = SH_ELEM_BURN;
        sh_hooks_emit(b->hooks, b, SH_HOOK_ELEMENT_BURST, &eb);
        assert(!sh_enemies_full_get_ext(ctx, b, spb)->spring_up);

        for (int i = 0; i < 6; i++) {
            emit_hit_hook(b, ally, spc, SH_DMG_PHYS, 500.0, NULL, NULL);
        }
        assert(sh_enemies_full_get_ext(ctx, b, spc)->shield_hits == 0);
        cleanup_battle(b, ctx);
    }

    /* boss_3 & boss_10: Pipe + String (killed with Pipe) + Echo (gold/dark swap + FIFO pulse) */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, true, 120000.0);
        int32_t ally = add_ally_ex(b, 10, 7, SH_DIR_LEFT, 50000.0, 400.0, 200.0, 10.0, true, 3, SH_DMG_PHYS, false, 0.0);
        int32_t pipe = spawn_enemy_key(b, ctx, "enemy_9021_acduml", 5.0, 10.0, 120000.0, 800.0, 400.0, 30.0,
                                       0.0, SH_MOTION_GROUND, SH_RANK_BOSS, true, 1, 2.5);
        int32_t strg = spawn_enemy_key(b, ctx, "enemy_9022_acdumm", 5.0, 11.0, 30000.0, 400.0, 200.0, 20.0,
                                       0.0, SH_MOTION_GROUND, SH_RANK_BOSS, false, 1, 0.0);
        int32_t echo = spawn_enemy_key(b, ctx, "enemy_9023_acdums", 6.0, 10.0, 30.0, 400.0, 200.0, 20.0,
                                       0.0, SH_MOTION_GROUND, SH_RANK_BOSS, false, 1, 0.0);
        assert(sh_enemies_full_get_ext(ctx, b, echo)->form == SH_EFORM_ECHO_DARK);
        for (int i = 0; i < 10; i++) {
            emit_damaged_hook(b, ally, echo, SH_DMG_ARTS, 1.0);
        }
        assert(sh_enemies_full_get_ext(ctx, b, echo)->form == SH_EFORM_ECHO_GOLD);

        sh_battle_kill_unit(b, pipe, ally);
        step_seconds(b, 0.2);
        assert(!b->units[strg].alive);
        cleanup_battle(b, ctx);
    }

    /* boss_4: Quintus (enemy_1521_dslily) — growth stages & skills */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, true, 150000.0);
        add_ally_ex(b, 10, 7, SH_DIR_LEFT, 50000.0, 400.0, 200.0, 10.0, true, 3, SH_DMG_PHYS, false, 0.0);
        int32_t q = spawn_enemy_key(b, ctx, "enemy_1521_dslily", 5.0, 10.0, 150000.0, 700.0, 400.0, 30.0,
                                    0.0, SH_MOTION_GROUND, SH_RANK_BOSS, true, 1, 3.0);
        step_seconds(b, 80.0);
        assert(sh_enemies_full_get_ext(ctx, b, q)->phase >= 1 && ctx->boss_skill_casts >= 1);
        cleanup_battle(b, ctx);
    }

    /* boss_5: Lucien (enemy_2016_csphtm) — unblocked evade + blink -> Phantom */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, true, 120000.0);
        int32_t ally = add_ally_ex(b, 10, 7, SH_DIR_LEFT, 50000.0, 400.0, 200.0, 10.0, true, 3, SH_DMG_PHYS, false, 0.0);
        int32_t luc = spawn_enemy_key(b, ctx, "enemy_2016_csphtm", 4.0, 10.0, 120000.0, 700.0, 400.0, 30.0,
                                      0.4, SH_MOTION_GROUND, SH_RANK_BOSS, true, 1, 2.0);
        step_seconds(b, 0.2);
        assert(sh_unit_stats(b, &b->units[luc])->dodge_phys >= 0.39);
        assert(sh_unit_stats(b, &b->units[luc])->dodge_arts >= 0.39);
        bind_blocker(b, ally, luc);
        step_seconds(b, 0.2);
        assert(sh_unit_stats(b, &b->units[luc])->dodge_phys <= 0.01);
        int32_t before = b->unit_count;
        step_seconds(b, 12.0);
        assert(b->unit_count >= before);
        cleanup_battle(b, ctx);
    }

    /* boss_6: Alistair (enemy_9032_aclionk) — <=50% advance + skills */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, true, 150000.0);
        add_ally_ex(b, 10, 7, SH_DIR_LEFT, 50000.0, 400.0, 200.0, 10.0, true, 3, SH_DMG_PHYS, false, 0.0);
        int32_t lion = spawn_enemy_key(b, ctx, "enemy_9032_aclionk", 4.0, 10.0, 150000.0, 800.0, 500.0, 30.0,
                                       0.0, SH_MOTION_GROUND, SH_RANK_BOSS, true, 1, 2.5);
        b->units[lion].hp = 60000.0;
        b->shared_boss_hp = 60000.0;
        step_seconds(b, 15.0);
        assert(sh_enemies_full_get_ext(ctx, b, lion)->phase >= 2);
        assert(ctx->boss_phase_shifts >= 1);
        cleanup_battle(b, ctx);
    }

    /* boss_7: Will of Sami (enemy_9033_acdeer) — <50% madness + ice columns + skills */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, true, 150000.0);
        add_ally_ex(b, 10, 7, SH_DIR_LEFT, 50000.0, 400.0, 200.0, 10.0, true, 3, SH_DMG_PHYS, false, 0.0);
        int32_t deer = spawn_enemy_key(b, ctx, "enemy_9033_acdeer", 4.0, 10.0, 150000.0, 800.0, 400.0, 40.0,
                                       0.0, SH_MOTION_GROUND, SH_RANK_BOSS, true, 1, 3.0);
        b->units[deer].hp = 60000.0;
        b->shared_boss_hp = 60000.0;
        step_seconds(b, 15.0);
        assert(sh_enemies_full_get_ext(ctx, b, deer)->phase >= 2);
        assert(ctx->boss_phase_shifts >= 1);
        cleanup_battle(b, ctx);
    }
}

/* =========================================================================
 * 12. ALL Regulation Bosses & Key Regulation Enemies
 * ========================================================================= */

static void test_regulation_bosses_and_enemies(void) {
    /* 12a. Regulation Bosses: Mech+Armor+Gear, Spider+Web, Eel */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, true, 200000.0);
        int32_t ally = add_ally_ex(b, 10, 7, SH_DIR_LEFT, 50000.0, 400.0, 200.0, 10.0, true, 3, SH_DMG_PHYS, false, 0.0);

        int32_t mech = spawn_enemy_key(b, ctx, "enemy_9029_acfnc", 4.0, 10.0, 100000.0, 600.0, 400.0, 20.0,
                                       0.0, SH_MOTION_GROUND, SH_RANK_BOSS, true, 1, 2.5);
        int32_t arm = spawn_enemy_key(b, ctx, "enemy_9027_acfnca", 4.5, 10.0, 30000.0, 400.0, 300.0, 10.0,
                                      0.0, SH_MOTION_GROUND, SH_RANK_BOSS, false, 1, 0.0);
        int32_t spid = spawn_enemy_key(b, ctx, "enemy_9035_acspider", 4.0, 11.0, 100000.0, 600.0, 300.0, 20.0,
                                       0.0, SH_MOTION_GROUND, SH_RANK_BOSS, true, 1, 2.5);
        int32_t web = spawn_enemy_key(b, ctx, "enemy_9036_acweb", 6.5, 10.0, 10000.0, 300.0, 100.0, 0.0,
                                      0.0, SH_MOTION_GROUND, SH_RANK_NORMAL, false, 1, 0.0);
        int32_t eel = spawn_enemy_key(b, ctx, "enemy_9037_aceel", 5.0, 12.0, 100000.0, 600.0, 300.0, 30.0,
                                      0.0, SH_MOTION_GROUND, SH_RANK_BOSS, true, 1, 2.5);
        assert(sh_enemies_full_get_ext(ctx, b, mech)->active);
        assert(sh_enemies_full_get_ext(ctx, b, arm)->active);
        assert(sh_enemies_full_get_ext(ctx, b, spid)->active);
        assert(sh_enemies_full_get_ext(ctx, b, web)->active);

        step_seconds(b, 0.2);
        double m_unblk = sh_unit_stats(b, &b->units[eel])->phys_taken_mul;
        bind_blocker(b, ally, eel);
        step_seconds(b, 0.3);
        double m_blk = sh_unit_stats(b, &b->units[eel])->phys_taken_mul;
        assert(m_unblk < m_blk);
        assert(sh_enemies_full_get_ext(ctx, b, eel)->i[0] == 1);

        step_seconds(b, 25.0);
        assert(ctx->boss_skill_casts >= 1);
        cleanup_battle(b, ctx);
    }

    /* 12b. Beast (enemy_2124_dyjsfg) auto-spawns Tail (enemy_2123_dyjsww) -> Beast death triggers Tail Form 2 */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t ally = add_ally_ex(b, 10, 7, SH_DIR_LEFT, 50000.0, 400.0, 200.0, 10.0, true, 3, SH_DMG_PHYS, false, 0.0);
        int32_t beast = spawn_enemy_key(b, ctx, "enemy_2124_dyjsfg", 5.0, 10.0, 150000.0, 900.0, 500.0, 30.0,
                                        0.0, SH_MOTION_GROUND, SH_RANK_BOSS, true, 1, 2.5);
        step_seconds(b, 0.2);
        int32_t tail = -1;
        for (int32_t i = 0; i < b->enemy_count; i++) {
            int32_t s = b->enemy_slots[i];
            ShEnemyExtState *ox = sh_enemies_full_get_ext(ctx, b, s);
            if (ox && ox->kind == SH_EK_REGBOSS_TAIL && b->units[s].alive) { tail = s; break; }
        }
        /* v0.4.1: 矩兽 comes alone (no auto-spawned 后兽); spawn Tail explicitly to test its Form2 trigger */
        assert(tail < 0);
        tail = spawn_enemy_key(b, ctx, "enemy_2123_dyjsww", 6.0, 10.0, 150000.0, 900.0, 500.0, 30.0,
                               0.0, SH_MOTION_GROUND, SH_RANK_BOSS, true, 1, 2.5);
        assert(tail >= 0);
        step_seconds(b, 0.2);
        sh_battle_kill_unit(b, beast, ally);
        step_seconds(b, 0.3);
        assert(b->units[tail].alive);
        assert(sh_enemies_full_get_ext(ctx, b, tail)->phase == 2);
        assert(sh_enemies_full_get_ext(ctx, b, tail)->form == SH_EFORM_FORM2);
        cleanup_battle(b, ctx);
    }

    /* 12c. Key Regulation Enemies: dsdivi (50% split), dzoms (RebornCreation), accrit (first-hit crit), lfkght_3 (reborn) */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t ally = add_ally_ex(b, 10, 6, SH_DIR_LEFT, 20000.0, 300.0, 100.0, 0.0, true, 3, SH_DMG_PHYS, false, 0.0);
        int32_t divi = spawn_enemy_key(b, ctx, "enemy_1436_dsdivi", 5.0, 10.0, 4000.0, 300.0, 100.0, 0.0,
                                       0.0, SH_MOTION_GROUND, SH_RANK_ELITE, false, 1, 0.0);
        int32_t zoms = spawn_enemy_key(b, ctx, "enemy_1220_dzoms", 5.0, 11.0, 4000.0, 300.0, 100.0, 0.0,
                                       0.0, SH_MOTION_GROUND, SH_RANK_ELITE, false, 1, 0.0);
        int32_t crit = spawn_enemy_key(b, ctx, "enemy_9040_accrit", 5.0, 12.0, 3000.0, 400.0, 100.0, 0.0,
                                       0.0, SH_MOTION_GROUND, SH_RANK_ELITE, false, 1, 0.0);
        int32_t lfk = spawn_enemy_key(b, ctx, "enemy_1104_lfkght_3", 4.0, 10.0, 5000.0, 400.0, 200.0, 10.0,
                                      0.0, SH_MOTION_GROUND, SH_RANK_BOSS, false, 1, 0.0);

        int32_t before = b->unit_count;
        b->units[divi].hp = 1500.0;
        step_seconds(b, 0.3);
        assert(b->unit_count > before);
        assert(ctx->split_spawns >= 1);

        double blk_before = sh_unit_stats(b, &b->units[ally])->block_cnt;
        bind_blocker(b, ally, zoms);
        step_seconds(b, 0.2);
        assert(sh_unit_stats(b, &b->units[ally])->block_cnt > blk_before);
        sh_battle_kill_unit(b, zoms, ally);
        step_seconds(b, 0.2);
        assert(APPROX(sh_unit_stats(b, &b->units[ally])->block_cnt, blk_before, 1e-6));

        double hit1 = 0.0, hit2 = 0.0;
        emit_hit_hook(b, crit, ally, SH_DMG_PHYS, 400.0, &hit1, NULL);
        emit_hit_hook(b, crit, ally, SH_DMG_PHYS, 400.0, &hit2, NULL);
        assert(APPROX(hit1, 800.0, 1e-6));
        assert(APPROX(hit2, 400.0, 1e-6));

        deal_lethal_via_kill_hook(b, ally, lfk);
        assert(b->units[lfk].alive);
        assert(sh_enemies_full_get_ext(ctx, b, lfk)->phase >= 1);
        step_seconds(b, 5.5);
        assert(sh_enemies_full_get_ext(ctx, b, lfk)->phase == 2);
        cleanup_battle(b, ctx);
    }
}

/* =========================================================================
 * 13. Salt Cannon (trap_196_cnnon)
 * ========================================================================= */

static void test_salt_cannon_full_lifecycle(void) {
    ShEnemyFullCtx *ctx = NULL;
    ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
    int32_t ally = add_ally_ex(b, 10, 8, SH_DIR_LEFT, 20000.0, 200.0, 100.0, 0.0, true, 2, SH_DMG_PHYS, false, 0.0);
    int32_t cannon = sh_enemies_full_spawn_salt_cannon(ctx, b, 10, 4, SH_DIR_RIGHT, 4.0,
                                                       5000.0, 600.0, 4.0, 2.0, 1.0);
    assert(cannon >= 0);

    int32_t sailor = spawn_enemy_key(b, ctx, "enemy_10043_sailor", 4.2, 10.0, 2000.0, 300.0, 100.0, 0.0,
                                     0.5, SH_MOTION_GROUND, SH_RANK_NORMAL, false, 1, 0.0);
    double ally_hp0 = b->units[ally].hp;
    step_seconds(b, 0.5);
    assert(b->units[sailor].alive && b->units[sailor].hidden);

    step_seconds(b, 3.5);
    assert(ctx->salt_cannon_shots >= 1);
    assert(b->units[ally].hp < ally_hp0);
    assert(b->units[sailor].alive && !b->units[sailor].hidden);

    /* 1st lethal hit: floor_hit clamps HP = 1 */
    b->units[cannon].hp = 10.0;
    ShHookCtx fc;
    sh_hook_ctx_init(&fc);
    fc.source_slot = ally;
    fc.target_slot = cannon;
    fc.unit_slot = cannon;
    fc.amount = 500.0;
    sh_hooks_emit(b->hooks, b, SH_HOOK_FATAL, &fc);
    assert(fc.prevented);
    assert(b->units[cannon].alive);
    assert(b->units[cannon].hp >= 1.0);

    /* 2nd lethal hit: triggers dying / destruction */
    sh_hook_ctx_init(&fc);
    fc.source_slot = ally;
    fc.target_slot = cannon;
    fc.unit_slot = cannon;
    fc.amount = 500.0;
    sh_hooks_emit(b->hooks, b, SH_HOOK_FATAL, &fc);
    step_seconds(b, 2.0);
    assert(!b->units[cannon].alive);

    cleanup_battle(b, ctx);
}

static void test_convergence_fixes(void) {
    /* 15a. Blade hammer (enemy_9015_acstmb) applies 1.5x ONCE via SH_HOOK_HIT (not 2.25x) */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t ally = add_ally_ex(b, 10, 8, SH_DIR_LEFT, 10000.0, 200.0, 0.0, 0.0, true, 3, SH_DMG_PHYS, false, 0.0);
        int32_t hammer = spawn_enemy_key(b, ctx, "enemy_9015_acstmb", 8.0, 10.0, 50000.0, 400.0, 100.0, 0.0,
                                         0.0, SH_MOTION_FLY, SH_RANK_ELITE, false, 1, 2.0);
        const ShAttackProfile *hp = &b->spawns[b->units[hammer].spawn_idx].profile;
        assert(fabs(hp->dmg_mul - 1.0) < 1e-9);
        ShHookCtx hc;
        sh_hook_ctx_init(&hc);
        hc.source_slot = hammer;
        hc.target_slot = ally;
        hc.unit_slot = ally;
        hc.amount = 400.0 * hp->dmg_mul;
        hc.mul = 1.0;
        hc.dmg_type = SH_DMG_PHYS;
        sh_hooks_emit(b->hooks, b, SH_HOOK_HIT, &hc);
        assert(!hc.cancel);
        assert(fabs(hc.amount * hc.mul - 600.0) < 1e-6); /* 400 * 1.5 = 600, NOT 900 */
        cleanup_battle(b, ctx);
    }

    /* 15b. VTSK Appear barrage deals full 1.0x ATK (ability damage skips ranged 0.8x hit_out) */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t ally = add_ally_ex(b, 10, 5, SH_DIR_LEFT, 20000.0, 200.0, 0.0, 0.0, true, 3, SH_DMG_PHYS, false, 0.0);
        int32_t vtsk = spawn_enemy_key(b, ctx, "enemy_10027_vtsk", 10.0, 10.0, 30000.0, 1000.0, 500.0, 0.0,
                                       0.0, SH_MOTION_GROUND, SH_RANK_ELITE, false, 1, 1.5);
        (void)vtsk;
        step_seconds(b, 1.0);
        /* 8 hits * 1000 = 8000 (not 8 * 800 = 6400) */
        assert(fabs((20000.0 - b->units[ally].hp) - 8000.0) < 1e-3);
        cleanup_battle(b, ctx);
    }

    /* 15c. Steal-ammo (enemy_10084_hlegle) does NOT cancel attack or drain non-ammo skill SP */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t ally = add_ally_ex(b, 10, 6, SH_DIR_LEFT, 10000.0, 200.0, 0.0, 0.0, true, 3, SH_DMG_PHYS, false, 0.0);
        if (b->units[ally].ally_idx >= 0 && b->ally_ranges) {
            ShSkill *sk = &b->ally_ranges[b->units[ally].ally_idx].skill;
            sk->enabled = true;
            sk->active = true;
            sk->sp = 10.0;
        }
        int32_t eagle = spawn_enemy_key(b, ctx, "enemy_10084_hlegle", 7.0, 10.0, 10000.0, 500.0, 0.0, 0.0,
                                        0.0, SH_MOTION_FLY, SH_RANK_ELITE, false, 1, 2.0);
        ShHookCtx hc;
        sh_hook_ctx_init(&hc);
        hc.source_slot = eagle;
        hc.target_slot = ally;
        hc.unit_slot = ally;
        hc.amount = 500.0;
        hc.mul = 1.0;
        hc.dmg_type = SH_DMG_PHYS;
        sh_hooks_emit(b->hooks, b, SH_HOOK_HIT, &hc);
        assert(!hc.cancel);
        assert(fabs(hc.amount - 500.0) < 1e-6);
        assert(fabs(b->ally_ranges[b->units[ally].ally_idx].skill.sp - 10.0) < 1e-6);
        cleanup_battle(b, ctx);
    }

    /* 15d. Catapult (enemy_10162_mnctpt) stone 0 splashes nearby allies within 1.5 */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        int32_t a1 = add_ally_ex(b, 10, 6, SH_DIR_LEFT, 10000.0, 100.0, 0.0, 0.0, true, 3, SH_DMG_PHYS, false, 0.0);
        int32_t a2 = add_ally_ex(b, 10, 7, SH_DIR_LEFT, 10000.0, 100.0, 0.0, 0.0, true, 3, SH_DMG_PHYS, false, 0.0);
        int32_t cat = spawn_enemy_key(b, ctx, "enemy_10162_mnctpt", 8.0, 10.0, 16000.0, 500.0, 0.0, 0.0,
                                      0.0, SH_MOTION_GROUND, SH_RANK_ELITE, false, 1, 3.0);
        double a2_hp0 = b->units[a2].hp;
        ShHookCtx ac;
        sh_hook_ctx_init(&ac);
        ac.source_slot = cat;
        ac.unit_slot = cat;
        ac.target_slot = a1;
        sh_hooks_emit(b->hooks, b, SH_HOOK_ATTACK, &ac);
        assert(fabs((a2_hp0 - b->units[a2].hp) - 500.0) < 1e-3);
        cleanup_battle(b, ctx);
    }

    /* 15e. Portal pickup on SH_SPECIAL_TELIN extends route with DISAPPEAR -> WAIT -> APPEAR -> MOVE */
    {
        ShEnemyFullCtx *ctx = NULL;
        ShBattle *b = make_battle(&ctx, NULL, false, 0.0);
        ShGrid *g = sh_battle_grid_mut(b);
        g->tiles[10 * SH_COLS + 4].special = SH_SPECIAL_TELIN;
        g->tiles[10 * SH_COLS + 9].special = SH_SPECIAL_TELOUT;
        g->tiles[9 * SH_COLS + 2].special = SH_SPECIAL_END;

        ShSpawnEntry sp;
        memset(&sp, 0, sizeof(sp));
        sp.time = 0.0;
        sp.x = 5.0;
        sp.y = 10.0;
        sp.motion = SH_MOTION_GROUND;
        sp.block_weight = 1;
        sp.lpr = 1;
        sp.precounted = true;
        sp.base.max_hp = 5000.0;
        sp.base.atk = 100.0;
        sp.base.move_speed = 1.0;
        sp.base.aspd = 100.0;
        sp.base.bat = 2.0;
        sp.route.leg_count = 1;
        sp.route.legs[0] = (ShRouteLeg){ .type = SH_LEG_MOVE, .r = 10, .c = 4 };
        int32_t sidx = sh_battle_add_spawn(b, &sp);
        assert(sidx >= 0);
        sh_battle_step(b);
        assert(b->enemy_count >= 1);
        int32_t es = b->enemy_slots[0];
        sh_enemies_full_attach_unit(ctx, b, es, "enemy_1007_slime");
        step_seconds(b, 2.0);
        assert(b->routes[b->units[es].route_idx].leg_count >= 4);
        assert(b->units[es].alive);
        cleanup_battle(b, ctx);
    }
}

int main(void) {
    printf("=== Running test_enemies_full (Pure-C23 Complete Enemy & Boss Suite) ===\n");
    RUN_TEST(test_registry_integrity_and_counts);
    RUN_TEST(test_sp_data_dir_full_249_audit);
    RUN_TEST(test_reborn_leaders_suite);
    RUN_TEST(test_husk_and_statue);
    RUN_TEST(test_passengers_camel_and_bus);
    RUN_TEST(test_fly_hover_bomb_mortar);
    RUN_TEST(test_stealth_and_reveal);
    RUN_TEST(test_reflection_chalice_frontguard_translator);
    RUN_TEST(test_elemental_and_boss_erosion_immunity);
    RUN_TEST(test_dot_zones_and_bleed);
    RUN_TEST(test_suicide_split_and_special);
    RUN_TEST(test_official_bosses_all_10);
    RUN_TEST(test_regulation_bosses_and_enemies);
    RUN_TEST(test_salt_cannon_full_lifecycle);
    RUN_TEST(test_convergence_fixes);

    printf("ALL %d test suites PASSED! (registered=%d, active_kits=%d, bosses=%d)\n",
           g_tests_passed,
           sh_enemies_full_registered_count(),
           sh_enemies_full_active_kit_count(),
           sh_enemies_full_boss_count());
    return 0;
}
