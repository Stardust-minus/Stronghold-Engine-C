/* test/c/test_hooks.c — Unit tests for priority hook bus, deterministic scheduler,
 * injury reduction groups, HP loss, element bursts, and status semantics */

#include "stronghold/sh_hooks.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_tests_passed = 0;

#define RUN_TEST(fn) do { fn(); g_tests_passed++; } while (0)

/* =========================================================================
 * Helper battle builder for unit-level combat/status tests
 * ========================================================================= */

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

static ShBattle *make_test_battle(void) {
    ShBattleConfig cfg;
    sh_battle_config_default(&cfg);
    cfg.seed = 42u;
    cfg.time_limit = 120.0;
    ShBattle *b = sh_battle_create(&cfg);
    assert(b != NULL);
    sh_grid_load_default_rows(sh_battle_grid_mut(b), TEST_ROWS, SH_ROWS);
    sh_grid_finalize_tiles(sh_battle_grid_mut(b));
    assert(sh_battle_add_player(b, 0, 0, false, false) == 0);
    return b;
}

static int32_t add_test_ally(ShBattle *b, int32_t r, int32_t c, double hp, double atk, double def, double res,
                             bool with_skill, double init_sp) {
    ShUnitBase ub = {
        .max_hp = hp, .atk = atk, .def = def, .res = res,
        .aspd = 100.0, .bat = 1.0, .block_cnt = 2.0, .sp_recovery = 1.0,
        .cost = 10.0, .respawn_time = 15.0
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
        sk.duration = 5.0;
    }
    int32_t range_rc[] = { 0, 0, 0, 1 };
    return sh_battle_add_ally(b, 0, SH_KIND_OP, r, c, SH_DIR_RIGHT, true, &ub, &prof,
                              with_skill ? &sk : NULL, range_rc, 2);
}

static int32_t add_test_enemy(ShBattle *b, double hp, double atk, double def, double res,
                              double ep_res, double mass, ShMotion motion, uint32_t immunities) {
    ShSpawnEntry sp;
    memset(&sp, 0, sizeof(sp));
    sp.time = 0.0;
    sp.player_idx = 0;
    sp.x = 10.0;
    sp.y = 10.0;
    sp.motion = (uint8_t)motion;
    sp.precounted = true;
    sp.block_weight = 1;
    sp.lpr = 1;
    sp.base = (ShUnitBase){
        .max_hp = hp, .atk = atk, .def = def, .res = res,
        .aspd = 100.0, .bat = 1.5, .move_speed = 1.0,
        .mass_level = mass, .ep_damage_resistance = ep_res,
        .immunities = immunities
    };
    sp.profile = (ShAttackProfile){
        .dmg_type = SH_DMG_PHYS, .max_targets = 1, .multi_hit = 1,
        .dmg_mul = 1.0, .splash_mul = 1.0, .elem_id = -1
    };
    sp.route.allow_diagonal = true;
    sp.route.leg_count = 1;
    sp.route.legs[0] = (ShRouteLeg){ .type = SH_LEG_MOVE, .r = 9, .c = 2 };
    sh_battle_add_spawn(b, &sp);
    if (!b->started) sh_battle_start(b);
    int32_t before = b->unit_count;
    sh_battle_step(b);
    assert(b->unit_count > before);
    return b->unit_count - 1;
}

/* =========================================================================
 * 1. Hook Bus Tests
 * ========================================================================= */

typedef struct OrderLog {
    int ids[64];
    int n;
} OrderLog;

static void record_id_cb(ShBattle *b, ShHookCtx *ctx, void *uctx) {
    (void)b; (void)ctx;
    intptr_t packed = (intptr_t)uctx;
    /* uctx points to struct { OrderLog *log; int id; } */
    struct { OrderLog *log; int id; } *p = (void *)packed;
    if (p->log->n < 64) p->log->ids[p->log->n++] = p->id;
}

static void stop_prop_cb(ShBattle *b, ShHookCtx *ctx, void *uctx) {
    record_id_cb(b, ctx, uctx);
    ctx->stop_propagation = true;
}

static void test_hook_priority_fifo_once_stop(void) {
    ShHookBus bus;
    sh_hooks_init(&bus);

    OrderLog log = { .n = 0 };
    struct { OrderLog *log; int id; } p1 = { &log, 1 };
    struct { OrderLog *log; int id; } p2 = { &log, 2 };
    struct { OrderLog *log; int id; } p3 = { &log, 3 };
    struct { OrderLog *log; int id; } p4 = { &log, 4 };
    struct { OrderLog *log; int id; } p5 = { &log, 5 };

    assert(!sh_hooks_has(&bus, SH_HOOK_HIT));
    /* Emit with no listeners still increments emit_counts */
    ShHookCtx ctx;
    sh_hook_ctx_init(&ctx);
    sh_hooks_emit(&bus, NULL, SH_HOOK_HIT, &ctx);
    assert(bus.emit_counts[SH_HOOK_HIT] == 1u);

    /* Register out-of-order priorities + FIFO tie at priority 10 */
    uint32_t h1 = sh_hooks_on(&bus, SH_HOOK_HIT, record_id_cb, &p1, 0, -1, false);
    uint32_t h2 = sh_hooks_on(&bus, SH_HOOK_HIT, record_id_cb, &p2, 10, -1, false);
    uint32_t h3 = sh_hooks_on(&bus, SH_HOOK_HIT, record_id_cb, &p3, 10, -1, true);  /* once, FIFO after h2 */
    uint32_t h4 = sh_hooks_on(&bus, SH_HOOK_HIT, record_id_cb, &p4, -5, -1, false);
    uint32_t h5 = sh_hooks_on(&bus, SH_HOOK_HIT, record_id_cb, &p5, 50, -1, false);
    assert(h1 && h2 && h3 && h4 && h5);
    assert(sh_hooks_has(&bus, SH_HOOK_HIT));

    sh_hooks_emit(&bus, NULL, SH_HOOK_HIT, &ctx);
    assert(bus.emit_counts[SH_HOOK_HIT] == 2u);
    assert(log.n == 5);
    assert(log.ids[0] == 5 && log.ids[1] == 2 && log.ids[2] == 3 && log.ids[3] == 1 && log.ids[4] == 4);

    /* Second emit: h3 was `once`, so it must be auto-removed */
    log.n = 0;
    sh_hooks_emit(&bus, NULL, SH_HOOK_HIT, &ctx);
    assert(log.n == 4);
    assert(log.ids[0] == 5 && log.ids[1] == 2 && log.ids[2] == 1 && log.ids[3] == 4);
    assert(!sh_hooks_off(&bus, h3)); /* already removed */

    /* stop_propagation at priority 10 prevents 0 and -5 from running */
    struct { OrderLog *log; int id; } pstop = { &log, 99 };
    sh_hooks_on(&bus, SH_HOOK_HIT, stop_prop_cb, &pstop, 10, -1, true);
    log.n = 0;
    sh_hook_ctx_init(&ctx);
    sh_hooks_emit(&bus, NULL, SH_HOOK_HIT, &ctx);
    assert(ctx.stop_propagation == true);
    assert(log.n == 3);
    assert(log.ids[0] == 5 && log.ids[1] == 2 && log.ids[2] == 99);

    /* Single-listener fast path + once removal */
    log.n = 0;
    sh_hooks_on(&bus, SH_HOOK_HEAL, record_id_cb, &p1, 0, -1, true);
    assert(sh_hooks_has(&bus, SH_HOOK_HEAL));
    sh_hooks_emit(&bus, NULL, SH_HOOK_HEAL, &ctx);
    assert(log.n == 1 && log.ids[0] == 1);
    assert(!sh_hooks_has(&bus, SH_HOOK_HEAL));

    sh_hooks_destroy(&bus);
}

typedef struct RecurseState {
    ShHookBus *bus;
    int calls;
} RecurseState;

static void recurse_cb(ShBattle *b, ShHookCtx *ctx, void *uctx) {
    RecurseState *rs = (RecurseState *)uctx;
    rs->calls++;
    sh_hooks_emit(rs->bus, b, SH_HOOK_DAMAGED, ctx);
}

static void test_hook_depth_guard(void) {
    ShHookBus bus;
    sh_hooks_init(&bus);
    RecurseState rs = { .bus = &bus, .calls = 0 };
    sh_hooks_on(&bus, SH_HOOK_DAMAGED, recurse_cb, &rs, 0, -1, false);

    ShHookCtx ctx;
    sh_hook_ctx_init(&ctx);
    sh_hooks_emit(&bus, NULL, SH_HOOK_DAMAGED, &ctx);

    assert(rs.calls == SH_MAX_HOOK_DEPTH);
    assert(bus.depth_overflows == 1u);
    assert(bus.emit_depth == 0);
    assert(bus.emit_counts[SH_HOOK_DAMAGED] == (uint64_t)SH_MAX_HOOK_DEPTH);

    sh_hooks_destroy(&bus);
}

typedef struct MidEmitState {
    ShHookBus *bus;
    uint32_t victim_handle;
    OrderLog *log;
    struct { OrderLog *log; int id; } added_payload;
} MidEmitState;

static void mid_emit_mutator_cb(ShBattle *b, ShHookCtx *ctx, void *uctx) {
    (void)b; (void)ctx;
    MidEmitState *ms = (MidEmitState *)uctx;
    ms->log->ids[ms->log->n++] = 10;
    /* Remove a later snapshotted listener AND immediately allocate a new one (reusing its pool slot!) */
    assert(sh_hooks_off(ms->bus, ms->victim_handle));
    ms->added_payload.log = ms->log;
    ms->added_payload.id = 30;
    sh_hooks_on(ms->bus, SH_HOOK_ATTACK, record_id_cb, &ms->added_payload, 5, -1, false);
}

static void test_hook_mid_emit_safety(void) {
    ShHookBus bus;
    sh_hooks_init(&bus);
    OrderLog log = { .n = 0 };
    struct { OrderLog *log; int id; } p_victim = { &log, 20 };
    struct { OrderLog *log; int id; } p_tail = { &log, 40 };

    MidEmitState ms = { .bus = &bus, .victim_handle = 0u, .log = &log };
    sh_hooks_on(&bus, SH_HOOK_ATTACK, mid_emit_mutator_cb, &ms, 100, -1, true);
    ms.victim_handle = sh_hooks_on(&bus, SH_HOOK_ATTACK, record_id_cb, &p_victim, 50, -1, false);
    sh_hooks_on(&bus, SH_HOOK_ATTACK, record_id_cb, &p_tail, 0, -1, false);

    ShHookCtx ctx;
    sh_hook_ctx_init(&ctx);
    sh_hooks_emit(&bus, NULL, SH_HOOK_ATTACK, &ctx);
    /* Victim (20) must NOT run; newly added (30) must NOT run during this emit; tail (40) MUST run */
    assert(log.n == 2 && log.ids[0] == 10 && log.ids[1] == 40);

    /* Next emit: newly added (30) and tail (40) both run */
    log.n = 0;
    sh_hooks_emit(&bus, NULL, SH_HOOK_ATTACK, &ctx);
    assert(log.n == 2 && log.ids[0] == 30 && log.ids[1] == 40);

    sh_hooks_destroy(&bus);
}

/* =========================================================================
 * 2. Owner Cleanup & Deterministic Timer Scheduler Tests
 * ========================================================================= */

static void sched_log_cb(ShBattle *b, uint32_t sid, int32_t fire_count, void *uctx) {
    (void)b; (void)sid; (void)fire_count;
    struct { OrderLog *log; int id; } *p = (void *)uctx;
    if (p->log->n < 64) p->log->ids[p->log->n++] = p->id;
}

static void test_off_owner_vs_release_removed(void) {
    ShHookBus bus;
    sh_hooks_init(&bus);
    OrderLog log = { .n = 0 };
    struct { OrderLog *log; int id; } h_owner1 = { &log, 1 };
    struct { OrderLog *log; int id; } h_owner2 = { &log, 2 };
    struct { OrderLog *log; int id; } h_global = { &log, 3 };
    struct { OrderLog *log; int id; } t_after1 = { &log, 11 };
    struct { OrderLog *log; int id; } t_every1 = { &log, 12 };
    struct { OrderLog *log; int id; } t_after2 = { &log, 21 };
    struct { OrderLog *log; int id; } t_every2 = { &log, 22 };

    sh_hooks_on(&bus, SH_HOOK_TICK, record_id_cb, &h_owner1, 0, 1, false);
    sh_hooks_on(&bus, SH_HOOK_TICK, record_id_cb, &h_owner2, 0, 2, false);
    sh_hooks_on(&bus, SH_HOOK_TICK, record_id_cb, &h_global, 0, -1, false);

    sh_sched_after(&bus, 0.0, 1.0, sched_log_cb, &t_after1, 1, false);
    sh_sched_every(&bus, 0.0, 1.0, sched_log_cb, &t_every1, 1, false);
    sh_sched_after(&bus, 0.0, 1.0, sched_log_cb, &t_after2, 2, false);
    sh_sched_every(&bus, 0.0, 1.0, sched_log_cb, &t_every2, 2, false);

    /* off_owner(1): removes hooks AND cancels BOTH after & every timers for owner 1 */
    sh_hooks_off_owner(&bus, 1);
    /* release_removed(2): removes hooks AND cancels ONLY every timer for owner 2, PRESERVING after! */
    sh_hooks_release_removed(&bus, 2);

    ShHookCtx ctx;
    sh_hook_ctx_init(&ctx);
    sh_hooks_emit(&bus, NULL, SH_HOOK_TICK, &ctx);
    assert(log.n == 1 && log.ids[0] == 3); /* only global hook remains */

    log.n = 0;
    sh_sched_run(&bus, NULL, 1.0);
    /* Owner 1's after & every both cancelled; owner 2's every cancelled, owner 2's after PRESERVED! */
    assert(log.n == 1 && log.ids[0] == 21);

    sh_hooks_destroy(&bus);
}

typedef struct CatchupState {
    int fires;
    int last_count;
} CatchupState;

static void catchup_cb(ShBattle *b, uint32_t sid, int32_t fire_count, void *uctx) {
    (void)b; (void)sid;
    CatchupState *cs = (CatchupState *)uctx;
    cs->fires++;
    cs->last_count = fire_count;
}

static void test_scheduler_order_catchup_and_holds_battle(void) {
    ShHookBus bus;
    sh_hooks_init(&bus);
    OrderLog log = { .n = 0 };
    struct { OrderLog *log; int id; } a = { &log, 1 };
    struct { OrderLog *log; int id; } b_ev = { &log, 2 };
    struct { OrderLog *log; int id; } c = { &log, 3 };
    struct { OrderLog *log; int id; } d = { &log, 4 };

    /* holdsBattle tracking */
    assert(!sh_sched_holds_battle(&bus));
    uint32_t hold_id = sh_sched_after(&bus, 0.0, 5.0, sched_log_cb, &d, 0, true);
    assert(sh_sched_holds_battle(&bus));
    assert(sh_sched_cancel(&bus, hold_id));
    assert(!sh_sched_holds_battle(&bus));

    /* Register out of due order + tie at due=2.0 (seq order must win!) */
    sh_sched_after(&bus, 0.0, 2.0, sched_log_cb, &b_ev, -1, false); /* due=2.0, seq earlier */
    sh_sched_after(&bus, 0.0, 1.0, sched_log_cb, &a, -1, false);    /* due=1.0 */
    sh_sched_after(&bus, 0.0, 2.0, sched_log_cb, &c, -1, false);    /* due=2.0, seq later */
    sh_sched_after(&bus, 0.0, 3.0, sched_log_cb, &d, -1, true);     /* due=3.0, holdsBattle */
    assert(sh_sched_holds_battle(&bus));

    sh_sched_run(&bus, NULL, 2.5);
    assert(log.n == 3 && log.ids[0] == 1 && log.ids[1] == 2 && log.ids[2] == 3);
    assert(sh_sched_holds_battle(&bus)); /* d still pending at 3.0 */

    log.n = 0;
    sh_sched_run(&bus, NULL, 3.0);
    assert(log.n == 1 && log.ids[0] == 4);
    assert(!sh_sched_holds_battle(&bus)); /* d fired & compacted */
    assert(bus.sched_count == 0);

    /* Periodic 8-catchup cap + due clamp to now + interval */
    CatchupState cs = { 0, 0 };
    sh_sched_every(&bus, 0.0, 0.5, catchup_cb, &cs, -1, false); /* due=0.5, iv=0.5 */
    /* Jump straight to t=10.0 (20 intervals behind): must cap at 8 fires and clamp due to 10.5 */
    sh_sched_run(&bus, NULL, 10.0);
    assert(cs.fires == 8 && cs.last_count == 8);
    assert(bus.sched_count == 1);
    assert(fabs(bus.scheds[0].due - 10.5) < 1e-9);

    /* Next run at 10.4 does not fire; at 10.5 fires #9 */
    sh_sched_run(&bus, NULL, 10.4);
    assert(cs.fires == 8);
    sh_sched_run(&bus, NULL, 10.5);
    assert(cs.fires == 9 && cs.last_count == 9);

    /* Zero-malloc reset preserves capacity while clearing state */
    int32_t scap = bus.sched_cap;
    sh_hooks_reset(&bus);
    assert(bus.sched_count == 0 && bus.sched_cap == scap && bus.active_mask == 0u);

    sh_hooks_destroy(&bus);
}

/* =========================================================================
 * 3. Injury Reduction Groups & HP Loss Tests
 * ========================================================================= */

static void test_reduction_groups_and_hp_lose(void) {
    ShBattle *b = make_test_battle();
    int32_t ally = add_test_ally(b, 9, 5, 10000.0, 100.0, 0.0, 0.0, true, 0.0);
    int32_t enemy = add_test_enemy(b, 10000.0, 100.0, 0.0, 0.0, 0.0, 1.0, SH_MOTION_GROUND, 0u);
    ShUnit *eu = &b->units[enemy];
    ShUnit *au = &b->units[ally];

    /* Group 100: 0.2 and 0.4 -> max is 0.4 (factor 0.6)
     * Group 200: 0.25 -> factor 0.75
     * Ungrouped (0): 0.1 -> factor 0.9
     * Combined multiplier: 0.6 * 0.75 * 0.9 = 0.405 */
    ShBuff b1 = { .key_hash = 1001u, .duration = INFINITY, .stacks = 1, .max_stacks = 1,
                  .refresh = SH_REFRESH_REPLACE, .damage_reduction = 0.2, .reduction_group = 100u };
    ShBuff b2 = { .key_hash = 1002u, .duration = INFINITY, .stacks = 1, .max_stacks = 1,
                  .refresh = SH_REFRESH_REPLACE, .damage_reduction = 0.4, .reduction_group = 100u };
    ShBuff b3 = { .key_hash = 1003u, .duration = INFINITY, .stacks = 1, .max_stacks = 1,
                  .refresh = SH_REFRESH_REPLACE, .damage_reduction = 0.25, .reduction_group = 200u };
    ShBuff b4 = { .key_hash = 1004u, .duration = INFINITY, .stacks = 1, .max_stacks = 1,
                  .refresh = SH_REFRESH_REPLACE, .damage_reduction = 0.1, .reduction_group = 0u };
    assert(sh_unit_add_buff(b, eu, &b1));
    assert(sh_unit_add_buff(b, eu, &b2));
    assert(sh_unit_add_buff(b, eu, &b3));
    assert(sh_unit_add_buff(b, eu, &b4));

    double dealt = sh_deal_damage(b, ally, enemy, 1000.0, SH_DMG_TRUE, 1.0, 0, 0, 0, 0, true);
    assert(fabs(dealt - 405.0) < 1e-9);
    assert(fabs(eu->hp - (10000.0 - 405.0)) < 1e-9);

    /* sh_deal_hp_lose bypasses shields, shield_hits, 100% dodge, invulnerability, and mitigation */
    ShBuff inv = { .key_hash = 2001u, .duration = INFINITY, .stacks = 1, .max_stacks = 1,
                   .refresh = SH_REFRESH_REPLACE, .shield = 5000.0, .shield_hits = 3,
                   .flags = SH_FLAG_INVULNERABLE,
                   .add_mask = (1u << SH_ADD_DODGE_PHYS) | (1u << SH_ADD_DODGE_ARTS) };
    inv.add_vals[SH_ADD_DODGE_PHYS] = 1.0;
    inv.add_vals[SH_ADD_DODGE_ARTS] = 1.0;
    assert(sh_unit_add_buff(b, au, &inv));

    /* Normal damage is completely blocked by invulnerability */
    assert(sh_deal_damage(b, enemy, ally, 500.0, SH_DMG_TRUE, 1.0, 0, 0, 0, 0, true) == 0.0);
    assert(au->hp == 10000.0);

    /* HP loss bypasses everything and removes exact HP without touching shields or self-side stat_dmg */
    double lost = sh_deal_hp_lose(b, ally, ally, 300.0);
    assert(fabs(lost - 300.0) < 1e-9);
    assert(fabs(au->hp - 9700.0) < 1e-9);
    assert(fabs(au->stat_dmg - 405.0) < 1e-9); /* self-loss must NOT add to stat_dmg */
    assert(sh_unit_stats(b, au)->shield == 5000.0);

    /* Enemy-sourced HP loss credits enemy stat_dmg and kills at 0 HP */
    double kill_lost = sh_deal_hp_lose(b, enemy, ally, 20000.0);
    assert(fabs(kill_lost - 9700.0) < 1e-9);
    assert(!au->alive && au->hp == 0.0);

    sh_battle_destroy(b);
}

/* =========================================================================
 * 4. Element Resistance, Recovery, Recursion Guard & Full Bursts Tests
 * ========================================================================= */

static void test_element_resistance_heal_and_bursts(void) {
    ShBattle *b = make_test_battle();
    int32_t ally = add_test_ally(b, 9, 5, 5000.0, 500.0, 300.0, 20.0, true, 10.0);
    /* Enemy with 10% ep_damage_resistance */
    int32_t e_res10 = add_test_enemy(b, 50000.0, 400.0, 500.0, 30.0, 10.0, 1.0, SH_MOTION_GROUND, 0u);
    /* Enemy with 100% ep_damage_resistance -> 5% floor! */
    int32_t e_res100 = add_test_enemy(b, 50000.0, 400.0, 500.0, 30.0, 100.0, 1.0, SH_MOTION_GROUND, 0u);

    ShUnit *er10 = &b->units[e_res10];
    ShUnit *er100 = &b->units[e_res100];
    ShUnit *au = &b->units[ally];

    /* 10% ep_damage_resistance -> 0.9 factor */
    sh_apply_element(b, ally, e_res10, SH_ELEM_BURN, 500.0);
    assert(fabs(er10->elem[SH_ELEM_BURN] - 450.0) < 1e-9);

    /* 100% ep_damage_resistance -> clamped to 0.05 floor */
    sh_apply_element(b, ally, e_res100, SH_ELEM_BURN, 1000.0);
    assert(fabs(er100->elem[SH_ELEM_BURN] - 50.0) < 1e-9);

    /* burst_pending_mask recursion guard blocks gauge accumulation */
    er10->burst_pending_mask = 1u;
    sh_apply_element(b, ally, e_res10, SH_ELEM_BURN, 500.0);
    assert(fabs(er10->elem[SH_ELEM_BURN] - 450.0) < 1e-9);
    assert(sh_heal_element(b, e_res10, SH_ELEM_BURN, 100.0) == 0.0);
    er10->burst_pending_mask = 0u;

    /* Element healing (single and all-element) */
    sh_apply_element(b, ally, e_res10, SH_ELEM_NEURAL, 200.0); /* +180 */
    assert(fabs(sh_heal_element(b, e_res10, SH_ELEM_BURN, 100.0) - 100.0) < 1e-9);
    assert(fabs(er10->elem[SH_ELEM_BURN] - 350.0) < 1e-9);
    double all_healed = sh_heal_element(b, e_res10, SH_ELEM_COUNT, 1000.0);
    assert(fabs(all_healed - (350.0 + 180.0)) < 1e-9);
    assert(er10->elem[SH_ELEM_BURN] == 0.0 && er10->elem[SH_ELEM_NEURAL] == 0.0);

    /* ---- APOPTOSIS on ENEMY: 15s lock, 50% weaken recovering over burst + 800 elem DoT/s ---- */
    int32_t e_apop = add_test_enemy(b, 50000.0, 400.0, 200.0, 0.0, 0.0, 1.0, SH_MOTION_GROUND, 0u);
    ShUnit *ea = &b->units[e_apop];
    sh_apply_element(b, ally, e_apop, SH_ELEM_APOPTOSIS, 1000.0);
    assert((sh_unit_stats(b, ea)->flags & SH_FLAG_BURST_LOCK) != 0u);
    assert(fabs(sh_unit_stats(b, ea)->atk - 200.0) < 1e-9); /* 50% weaken: 400 * 0.5 = 200 */
    assert(ea->elem[SH_ELEM_APOPTOSIS] == SH_ELEMENT_GAUGE_MAX);
    /* Blocked during burst cooldown */
    sh_apply_element(b, ally, e_apop, SH_ELEM_BURN, 500.0);
    assert(ea->elem[SH_ELEM_BURN] == 0.0);

    /* Tick 1s -> 800 elemental DoT */
    sh_tick_elem_bursts(b, 1.0);
    assert(fabs(ea->hp - (50000.0 - 800.0)) < 1e-9);
    /* Tick another 6.5s (7.5s elapsed -> remaining weakens linearly toward 400) */
    sh_tick_elem_bursts(b, 6.5);
    assert(sh_unit_stats(b, ea)->atk > 250.0 && sh_unit_stats(b, ea)->atk < 350.0);
    /* Tick past 15s -> burst lock expires and all gauges reset to 0 */
    sh_tick_elem_bursts(b, 8.0);
    assert((sh_unit_stats(b, ea)->flags & SH_FLAG_BURST_LOCK) == 0u);
    assert(ea->elem[SH_ELEM_APOPTOSIS] == 0.0);
    assert(fabs(sh_unit_stats(b, ea)->atk - 400.0) < 1e-9);

    /* ---- APOPTOSIS on ALLY: 15s silence + noSp, -1 SP/s, 100 arts DoT/s ---- */
    b->ally_ranges[au->ally_idx].skill.sp = 10.0;
    sh_apply_element(b, e_apop, ally, SH_ELEM_APOPTOSIS, 1000.0);
    const ShUnitStats *aus = sh_unit_stats(b, au);
    assert((aus->flags & (SH_FLAG_BURST_LOCK | SH_FLAG_SILENCE | SH_FLAG_NO_SP)) ==
           (SH_FLAG_BURST_LOCK | SH_FLAG_SILENCE | SH_FLAG_NO_SP));
    double hp_before = au->hp;
    sh_tick_elem_bursts(b, 1.0);
    /* 100 arts against 20 RES = 80 HP lost, SP 10 -> 9 */
    assert(fabs((hp_before - au->hp) - 80.0) < 1e-9);
    assert(fabs(b->ally_ranges[au->ally_idx].skill.sp - 9.0) < 1e-9);
    /* Expire ally apoptosis */
    sh_tick_elem_bursts(b, 15.0);
    assert((sh_unit_stats(b, au)->flags & SH_FLAG_BURST_LOCK) == 0u);

    /* ---- EROSION on ENEMY (-120 DEF permanent stack + 5000 elem) & ALLY (-100 DEF permanent stack + 800 phys) ---- */
    int32_t e_ero = add_test_enemy(b, 50000.0, 100.0, 500.0, 0.0, 0.0, 1.0, SH_MOTION_GROUND, 0u);
    ShUnit *ee = &b->units[e_ero];
    sh_apply_element(b, ally, e_ero, SH_ELEM_EROSION, 1000.0);
    assert(fabs(sh_unit_stats(b, ee)->def - 380.0) < 1e-9);
    assert(fabs(ee->hp - (50000.0 - 5000.0)) < 1e-9);
    /* Expire 8s cooldown -> permanent DEF cut remains, second erosion stacks to -240 DEF! */
    sh_tick_elem_bursts(b, 8.5);
    assert(fabs(sh_unit_stats(b, ee)->def - 380.0) < 1e-9);
    sh_apply_element(b, ally, e_ero, SH_ELEM_EROSION, 1000.0);
    assert(fabs(sh_unit_stats(b, ee)->def - 260.0) < 1e-9);

    /* Ally erosion: base DEF 300 -> -100 = 200 BEFORE 800 phys -> deals 600 damage! */
    au->hp = 5000.0;
    sh_apply_element(b, e_ero, ally, SH_ELEM_EROSION, 1000.0);
    assert(fabs(sh_unit_stats(b, au)->def - 200.0) < 1e-9);
    assert(fabs(au->hp - (5000.0 - 600.0)) < 1e-9);
    sh_tick_elem_bursts(b, 10.5);
    assert(fabs(sh_unit_stats(b, au)->def - 200.0) < 1e-9); /* permanent */

    /* ---- NECROSIS: 12s, ATK -20%, 100 true dmg/s ---- */
    int32_t e_nec = add_test_enemy(b, 10000.0, 500.0, 999.0, 90.0, 0.0, 1.0, SH_MOTION_GROUND, 0u);
    ShUnit *en = &b->units[e_nec];
    sh_apply_element(b, ally, e_nec, SH_ELEM_NECROSIS, 1000.0);
    assert(fabs(sh_unit_stats(b, en)->atk - 400.0) < 1e-9); /* -20% */
    sh_tick_elem_bursts(b, 3.0);
    assert(fabs(en->hp - (10000.0 - 300.0)) < 1e-9); /* 3 * 100 true dmg ignores DEF/RES */

    /* ---- BURN: enemy 7000 elem + -20 RES; ally 1200 arts with -20 RES applied first ---- */
    int32_t e_burn = add_test_enemy(b, 20000.0, 100.0, 100.0, 50.0, 0.0, 1.0, SH_MOTION_GROUND, 0u);
    ShUnit *eb = &b->units[e_burn];
    sh_apply_element(b, ally, e_burn, SH_ELEM_BURN, 1000.0);
    assert(fabs(sh_unit_stats(b, eb)->res - 30.0) < 1e-9);
    assert(fabs(eb->hp - (20000.0 - 7000.0)) < 1e-9);

    /* Ally has base RES 20 -> -20 = 0 RES BEFORE 1200 arts -> full 1200 dmg! */
    au->hp = 5000.0;
    sh_apply_element(b, e_burn, ally, SH_ELEM_BURN, 1000.0);
    assert(fabs(sh_unit_stats(b, au)->res - 0.0) < 1e-9);
    assert(fabs(au->hp - (5000.0 - 1200.0)) < 1e-9);
    sh_tick_elem_bursts(b, 10.5);
    assert(fabs(sh_unit_stats(b, au)->res - 20.0) < 1e-9);

    /* ---- NEURAL: enemy 3 palsy + 6000 elem; ally 10s stun + 1000 true ---- */
    int32_t e_neu = add_test_enemy(b, 20000.0, 100.0, 100.0, 50.0, 0.0, 1.0, SH_MOTION_GROUND, 0u);
    ShUnit *enu = &b->units[e_neu];
    sh_apply_element(b, ally, e_neu, SH_ELEM_NEURAL, 1000.0);
    int32_t pidx = sh_unit_find_buff(b, enu, 0x57A70000u + (uint32_t)SH_STATUS_PALSY);
    assert(pidx >= 0 && b->buff_pool[enu->buff_ids[pidx]].stacks == 3);
    assert(fabs(enu->hp - (20000.0 - 6000.0)) < 1e-9);

    au->hp = 5000.0;
    sh_apply_element(b, e_neu, ally, SH_ELEM_NEURAL, 1000.0);
    assert((sh_unit_stats(b, au)->flags & SH_FLAG_STUN) != 0u);
    assert(fabs(au->hp - (5000.0 - 1000.0)) < 1e-9);

    sh_battle_destroy(b);
}

/* =========================================================================
 * 5. Status Semantics: COLD->FREEZE, LEVITATE, applyStrongest Tests
 * ========================================================================= */

static void test_cold_freeze_ally_vs_enemy_and_resist(void) {
    ShBattle *b = make_test_battle();
    int32_t ally = add_test_ally(b, 9, 5, 5000.0, 100.0, 100.0, 30.0, false, 0.0);
    int32_t enemy = add_test_enemy(b, 5000.0, 100.0, 100.0, 30.0, 0.0, 1.0, SH_MOTION_GROUND, 0u);
    int32_t enemy_imm = add_test_enemy(b, 5000.0, 100.0, 100.0, 30.0, 0.0, 1.0, SH_MOTION_GROUND, SH_IMMUNE_FROZEN);

    ShUnit *au = &b->units[ally];
    ShUnit *eu = &b->units[enemy];
    ShUnit *eiu = &b->units[enemy_imm];

    /* Give both enemy and ally RESIST 0.5 */
    assert(sh_unit_apply_status(b, eu, SH_STATUS_RESIST, 30.0, 0.5, -1));
    assert(sh_unit_apply_status(b, au, SH_STATUS_RESIST, 30.0, 0.5, -1));

    /* Enemy: COLD(4s) -> 2s, then COLD(6s) -> 3s => FREEZE(3s, NOT 1.5s!) and COLD cleared! */
    assert(sh_unit_apply_status(b, eu, SH_STATUS_COLD, 4.0, 0.0, ally));
    int32_t ecidx = sh_unit_find_buff(b, eu, 0x57A70000u + (uint32_t)SH_STATUS_COLD);
    assert(ecidx >= 0 && fabs(b->buff_pool[eu->buff_ids[ecidx]].time_left - 2.0) < 1e-9);

    assert(sh_unit_apply_status(b, eu, SH_STATUS_COLD, 6.0, 0.0, ally));
    assert(sh_unit_find_buff(b, eu, 0x57A70000u + (uint32_t)SH_STATUS_COLD) < 0); /* enemy clears cold */
    int32_t efidx = sh_unit_find_buff(b, eu, 0x57A70000u + (uint32_t)SH_STATUS_FREEZE);
    assert(efidx >= 0 && fabs(b->buff_pool[eu->buff_ids[efidx]].time_left - 3.0) < 1e-9); /* no double resist */
    assert(fabs(sh_unit_stats(b, eu)->res - 15.0) < 1e-9); /* enemy freeze RES -15 */

    /* Ally: COLD(4s) -> 2s, then COLD(6s) -> 3s => FREEZE(3s, no double resist) AND COLD kept & extended to 3s! */
    assert(sh_unit_apply_status(b, au, SH_STATUS_COLD, 4.0, 0.0, enemy));
    assert(sh_unit_apply_status(b, au, SH_STATUS_COLD, 6.0, 0.0, enemy));
    int32_t acidx = sh_unit_find_buff(b, au, 0x57A70000u + (uint32_t)SH_STATUS_COLD);
    int32_t afidx = sh_unit_find_buff(b, au, 0x57A70000u + (uint32_t)SH_STATUS_FREEZE);
    assert(acidx >= 0 && fabs(b->buff_pool[au->buff_ids[acidx]].time_left - 3.0) < 1e-9);
    assert(afidx >= 0 && fabs(b->buff_pool[au->buff_ids[afidx]].time_left - 3.0) < 1e-9);
    assert(fabs(sh_unit_stats(b, au)->res - 30.0) < 1e-9); /* ally freeze does NOT cut RES */

    /* Freeze-immune enemy keeps & extends COLD without freezing */
    assert(sh_unit_apply_status(b, eiu, SH_STATUS_COLD, 4.0, 0.0, ally));
    assert(sh_unit_apply_status(b, eiu, SH_STATUS_COLD, 6.0, 0.0, ally));
    int32_t eicidx = sh_unit_find_buff(b, eiu, 0x57A70000u + (uint32_t)SH_STATUS_COLD);
    assert(eicidx >= 0 && fabs(b->buff_pool[eiu->buff_ids[eicidx]].time_left - 6.0) < 1e-9);
    assert(sh_unit_find_buff(b, eiu, 0x57A70000u + (uint32_t)SH_STATUS_FREEZE) < 0);

    sh_battle_destroy(b);
}

static void test_levitate_and_apply_strongest(void) {
    ShBattle *b = make_test_battle();
    int32_t e_fly = add_test_enemy(b, 5000.0, 100.0, 100.0, 0.0, 0.0, 2.0, SH_MOTION_FLY, 0u);
    int32_t e_heavy = add_test_enemy(b, 5000.0, 100.0, 100.0, 0.0, 0.0, 4.0, SH_MOTION_GROUND, 0u);

    ShUnit *ef = &b->units[e_fly];
    ShUnit *eh = &b->units[e_heavy];

    /* Naturally flying unit without GROUNDBIND refuses LEVITATE */
    assert(!sh_unit_apply_status(b, ef, SH_STATUS_LEVITATE, 4.0, 0.0, -1));
    assert((sh_unit_stats(b, ef)->flags & SH_FLAG_LEVITATE) == 0u);

    /* With GROUNDBIND, naturally flying unit CAN be levitated */
    assert(sh_unit_apply_status(b, ef, SH_STATUS_GROUNDBIND, 5.0, 0.0, -1));
    assert(sh_unit_apply_status(b, ef, SH_STATUS_LEVITATE, 4.0, 0.0, -1));
    assert((sh_unit_stats(b, ef)->flags & SH_FLAG_LEVITATE) != 0u);
    /* Already levitated unit refuses a second LEVITATE */
    assert(!sh_unit_apply_status(b, ef, SH_STATUS_LEVITATE, 10.0, 0.0, -1));

    /* Heavy unit (mass > 3) gets halved levitate duration AND clears unbalance_until */
    eh->unbalance_until = b->time + 2.0;
    eh->move_hold_until = b->time + 2.0;
    assert(sh_unit_apply_status(b, eh, SH_STATUS_LEVITATE, 6.0, 0.0, -1));
    int32_t lidx = sh_unit_find_buff(b, eh, 0x57A70000u + (uint32_t)SH_STATUS_LEVITATE);
    assert(lidx >= 0 && fabs(b->buff_pool[eh->buff_ids[lidx]].time_left - 3.0) < 1e-9);
    assert(eh->unbalance_until <= 0.0);

    /* applyStrongest for valued statuses: FRAGILE, SLOW, WEAKEN, PROTECT */
    assert(sh_unit_apply_status(b, eh, SH_STATUS_FRAGILE, 5.0, 0.5, -1));
    assert(fabs(sh_unit_stats(b, eh)->dmg_taken_mul - 1.5) < 1e-9);
    /* Weaker FRAGILE (0.2) must NOT overwrite 0.5 */
    assert(sh_unit_apply_status(b, eh, SH_STATUS_FRAGILE, 10.0, 0.2, -1));
    assert(fabs(sh_unit_stats(b, eh)->dmg_taken_mul - 1.5) < 1e-9);
    /* Stronger FRAGILE (0.7) upgrades */
    assert(sh_unit_apply_status(b, eh, SH_STATUS_FRAGILE, 4.0, 0.7, -1));
    assert(fabs(sh_unit_stats(b, eh)->dmg_taken_mul - 1.7) < 1e-9);

    /* SLOW: stronger (0.8) kept over weaker (0.3) */
    assert(sh_unit_apply_status(b, eh, SH_STATUS_SLOW, 5.0, 0.8, -1));
    assert(sh_unit_apply_status(b, eh, SH_STATUS_SLOW, 8.0, 0.3, -1));
    assert(fabs(sh_unit_stats(b, eh)->move_speed - 0.2) < 1e-9);

    /* WEAKEN: stronger (0.5) kept over weaker (0.2) */
    assert(sh_unit_apply_status(b, eh, SH_STATUS_WEAKEN, 5.0, 0.5, -1));
    assert(sh_unit_apply_status(b, eh, SH_STATUS_WEAKEN, 8.0, 0.2, -1));
    assert(fabs(sh_unit_stats(b, eh)->atk - 50.0) < 1e-9);

    /* PROTECT (custom strongest buff via sh_unit_apply_strongest) */
    uint32_t pk = sh_key_hash("protect");
    ShBuff p50 = { .key_hash = pk, .duration = 5.0, .stacks = 1, .max_stacks = 1,
                   .damage_reduction = 0.5, .value = 0.5 };
    ShBuff p20 = { .key_hash = pk, .duration = 10.0, .stacks = 1, .max_stacks = 1,
                   .damage_reduction = 0.2, .value = 0.2 };
    ShBuff p50_ext = { .key_hash = pk, .duration = 9.0, .stacks = 1, .max_stacks = 1,
                       .damage_reduction = 0.5, .value = 0.5 };
    assert(sh_unit_apply_strongest(b, eh, &p50));
    assert(sh_unit_apply_strongest(b, eh, &p20));
    int32_t pidx = sh_unit_find_buff(b, eh, pk);
    assert(pidx >= 0 && fabs(b->buff_pool[eh->buff_ids[pidx]].damage_reduction - 0.5) < 1e-9);
    /* Equal strength extends duration */
    assert(sh_unit_apply_strongest(b, eh, &p50_ext));
    assert(fabs(b->buff_pool[eh->buff_ids[pidx]].time_left - 9.0) < 1e-9);

    sh_battle_destroy(b);
}

int main(void) {
    RUN_TEST(test_hook_priority_fifo_once_stop);
    RUN_TEST(test_hook_depth_guard);
    RUN_TEST(test_hook_mid_emit_safety);
    RUN_TEST(test_off_owner_vs_release_removed);
    RUN_TEST(test_scheduler_order_catchup_and_holds_battle);
    RUN_TEST(test_reduction_groups_and_hp_lose);
    RUN_TEST(test_element_resistance_heal_and_bursts);
    RUN_TEST(test_cold_freeze_ally_vs_enemy_and_resist);
    RUN_TEST(test_levitate_and_apply_strongest);
    printf("[test_hooks] ALL %d HOOK/INJURY/ELEMENT/STATUS TEST SUITES PASSED\n", g_tests_passed);
    return 0;
}
