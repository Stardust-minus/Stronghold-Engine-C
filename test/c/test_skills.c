/* test/c/test_skills.c — Pure C23 unit tests for sh_skills.h, skills.c & professions.c */

#include "stronghold/sh_skills.h"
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

static bool approx(double a, double b, double eps) {
    return fabs(a - b) <= eps;
}

static ShBattle *make_test_battle(double dp_init) {
    static const char *ROWS[SH_ROWS] = {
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
    ShBattleConfig cfg;
    sh_battle_config_default(&cfg);
    cfg.seed = 42u;
    cfg.dp_init = dp_init;
    cfg.dp_per_sec = 0.0;
    cfg.time_limit = 120.0;

    ShBattle *b = sh_battle_create(&cfg);
    assert(b != NULL);
    assert(sh_battle_reserve(b, 64, 16, 32, 32));
    sh_grid_load_default_rows(sh_battle_grid_mut(b), ROWS, SH_ROWS);
    for (int r = 9; r <= 12; r++) {
        for (int c = 2; c <= 10; c++) {
            sh_grid_set_tile(sh_battle_grid_mut(b), r, c,
                (ShTile){ SH_HEIGHT_LOW, SH_BUILD_ALL, SH_PASS_ALL, SH_TERRAIN_NONE, SH_SPECIAL_NONE, 'r' });
        }
    }
    sh_grid_finalize_tiles(sh_battle_grid_mut(b));
    sh_battle_add_player(b, 0, 0, false, false);
    return b;
}

static int32_t add_test_op(ShBattle *b, int32_t r, int32_t c, double max_hp, double atk,
                           int32_t block_cnt, const int32_t *range_rc, int32_t range_cnt) {
    ShUnitBase base;
    memset(&base, 0, sizeof(base));
    base.max_hp = max_hp;
    base.atk = atk;
    base.def = 100.0;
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

    int32_t def_range[] = { 0, 0, 0, 1 };
    int32_t slot = sh_battle_add_ally(
        b, 0, SH_KIND_OP, r, c, SH_DIR_RIGHT, true,
        &base, &prof, &sk,
        range_rc ? range_rc : def_range,
        range_rc ? range_cnt : 2);
    assert(slot >= 0);
    return slot;
}

static int32_t add_live_enemy(ShBattle *b, double x, double y, double max_hp, double def, double res, bool flying) {
    ShSpawnEntry sp;
    memset(&sp, 0, sizeof(sp));
    sp.time = 0.0;
    sp.player_idx = 0;
    sp.x = x;
    sp.y = y;
    sp.motion = flying ? SH_MOTION_FLY : SH_MOTION_GROUND;
    sp.precounted = true;
    sp.block_weight = 1;
    sp.lpr = 1;
    sp.base.max_hp = max_hp;
    sp.base.atk = 100.0;
    sp.base.def = def;
    sp.base.res = res;
    sp.base.aspd = 100.0;
    sp.base.bat = 1.5;
    sp.base.move_speed = 1.0;
    sp.profile.dmg_type = SH_DMG_PHYS;
    sp.profile.max_targets = 1;
    sp.profile.multi_hit = 1;
    sp.profile.dmg_mul = 1.0;
    sp.profile.splash_mul = 1.0;
    sp.profile.elem_id = -1;
    sp.route.allow_diagonal = true;
    sp.route.leg_count = 1;
    sp.route.legs[0] = (ShRouteLeg){ .type = SH_LEG_MOVE, .r = 9, .c = 2 };

    int32_t sp_idx = sh_battle_add_spawn(b, &sp);
    assert(sp_idx >= 0);

    /* Ensure battle is started so enemy spawns immediately */
    if (!b->started) sh_battle_start(b);

    /* Manually place enemy into unit pool at exact (x, y) for deterministic positioning */
    assert(b->unit_count < b->unit_cap);
    int32_t slot = b->unit_count++;
    ShUnit *e = &b->units[slot];
    sh_unit_init_defaults(e);
    e->slot = (int16_t)slot;
    e->id = b->next_unit_id++;
    e->spawn_seq = ++b->spawn_seq;
    e->side = SH_SIDE_ENEMY;
    e->kind = SH_KIND_ENEMY;
    e->motion = sp.motion;
    e->spawn_idx = (int16_t)sp_idx;
    e->player_idx = 0;
    e->x = x;
    e->y = y;
    e->tile_r = sh_round_half_even_i32(y);
    e->tile_c = sh_round_half_even_i32(x);
    e->alive = true;
    e->deployed = true;
    e->hp = max_hp;
    e->dirty = true;
    sh_unit_stats(b, e);
    b->enemy_slots[b->enemy_count++] = (int16_t)slot;
    return slot;
}

/* =========================================================================
 * Skill Runtime Tests
 * ========================================================================= */

typedef struct SkillCbLog {
    int starts;
    int ends;
    int ticks;
    int attacks;
    int hits;
    ShSkillEndReason last_end_reason;
    bool force_no_ammo;
    double last_dealt;
} SkillCbLog;

static void cb_start(ShSkillRuntime *rt, ShBattle *b, ShUnit *u, void *ud) {
    (void)rt; (void)b; (void)u;
    ((SkillCbLog *)ud)->starts++;
}
static void cb_end(ShSkillRuntime *rt, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)rt; (void)b; (void)u;
    SkillCbLog *log = (SkillCbLog *)ud;
    log->ends++;
    log->last_end_reason = reason;
}
static void cb_tick(ShSkillRuntime *rt, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)rt; (void)b; (void)u; (void)dt;
    ((SkillCbLog *)ud)->ticks++;
}
static void cb_attack(ShSkillRuntime *rt, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)rt; (void)b; (void)u;
    SkillCbLog *log = (SkillCbLog *)ud;
    log->attacks++;
    if (log->force_no_ammo && io_no_ammo) *io_no_ammo = true;
}
static void cb_hit(ShSkillRuntime *rt, ShBattle *b, ShUnit *u, int32_t target_slot, double dealt, void *ud) {
    (void)rt; (void)b; (void)u; (void)target_slot;
    SkillCbLog *log = (SkillCbLog *)ud;
    log->hits++;
    log->last_dealt = dealt;
}

static void test_skill_duration_overdrive_and_cost(void) {
    ShBattle *b = make_test_battle(20.0);
    int32_t slot = add_test_op(b, 9, 5, 2000.0, 500.0, 2, NULL, 0);
    sh_battle_start(b);
    ShUnit *u = &b->units[slot];

    ShSkillRuntime rt;
    SkillCbLog log = { 0 };
    sh_skill_rt_init(&rt, SH_SK_DURATION, SH_TRIG_SP_FULL, SH_SP_TIME, 10.0, 4.0, 10.0, 0, 1);
    rt.on_start = cb_start;
    rt.on_end = cb_end;
    rt.on_tick = cb_tick;
    rt.on_hit = cb_hit;
    rt.user_data = &log;

    /* Test sp_cost_mul & sp_cost_flat + floor 1 */
    assert(approx(sh_skill_rt_effective_cost(&rt, 0.0), 10.0, 1e-9));
    assert(approx(sh_skill_rt_effective_cost(&rt, -3.0), 7.0, 1e-9));
    rt.sp_cost_mul = 0.7;
    assert(approx(sh_skill_rt_effective_cost(&rt, 0.0), 7.0, 1e-9));
    assert(approx(sh_skill_rt_effective_cost(&rt, -20.0), 1.0, 1e-9)); /* floor 1 */
    rt.sp_cost_mul = 1.0;

    /* Attach a skill buff (+50% ATK while active) */
    rt.has_skill_buff = true;
    memset(&rt.skill_buff, 0, sizeof(rt.skill_buff));
    rt.skill_buff.add_mask = (1u << SH_ADD_ATK_PCT);
    rt.skill_buff.add_vals[SH_ADD_ATK_PCT] = 0.5;

    assert(approx(rt.sp, 4.0, 1e-9) && rt.charges == 0);
    assert(!sh_skill_rt_can_cast(&rt, b, u, true, false));

    /* Recover 6.0s of SP in 1/30s ticks (tests 1e-9 FP tolerance) */
    for (int i = 0; i < 180; i++) sh_skill_rt_tick(&rt, b, u, SH_TICK);
    assert(rt.charges == 1);
    assert(sh_skill_rt_can_cast(&rt, b, u, false, false)); /* SP_FULL doesn't need target */

    /* Cast duration skill */
    assert(sh_skill_rt_cast(&rt, b, u));
    assert(rt.active && !rt.overdrive && approx(rt.time_left, 10.0, 1e-9));
    assert(log.starts == 1);
    assert(approx(sh_unit_stats(b, u)->atk, 750.0, 1e-6));

    /* SP gain is blocked while active */
    assert(approx(sh_skill_rt_gain_sp(&rt, b, u, 5.0, SH_SP_REASON_GRANT), 0.0, 1e-9));
    assert(approx(rt.sp, 0.0, 1e-9));

    /* Tick 4.9s -> still not overdrive (time_left = 5.1) */
    sh_skill_rt_tick(&rt, b, u, 4.9);
    assert(rt.active && !rt.overdrive);

    /* Tick 0.1s -> time_left == 5.0 <= duration/2 + 1e-9 -> overdrive triggers! */
    sh_skill_rt_tick(&rt, b, u, 0.1);
    assert(rt.active && rt.overdrive);
    sh_skill_rt_on_hit_dealt(&rt, b, u, 0, 321.0);
    assert(log.hits == 1 && approx(log.last_dealt, 321.0, 1e-9));

    /* Tick remaining 5.0s -> auto-ends, buff removed, overdrive cleared */
    sh_skill_rt_tick(&rt, b, u, 5.0);
    assert(!rt.active && !rt.overdrive);
    assert(log.ends == 1 && log.last_end_reason == SH_SK_END_DURATION);
    assert(approx(sh_unit_stats(b, u)->atk, 500.0, 1e-6));

    /* Stun does NOT stop natural time SP recovery; noSp DOES stop it */
    sh_unit_apply_status(b, u, SH_STATUS_STUN, 5.0, 0.0, -1);
    double sp_before = rt.sp;
    sh_skill_rt_tick(&rt, b, u, 1.0);
    assert(approx(rt.sp, sp_before + 1.0, 1e-9));
    assert(!sh_skill_rt_can_cast(&rt, b, u, true, false)); /* cannot cast while stunned */

    ShBuff nosp = { 0 };
    nosp.key_hash = sh_key_hash("test:nosp");
    nosp.duration = 10.0;
    nosp.flags = SH_FLAG_NO_SP;
    sh_unit_add_buff(b, u, &nosp);
    double sp_locked = rt.sp;
    sh_skill_rt_tick(&rt, b, u, 2.0);
    assert(approx(rt.sp, sp_locked, 1e-9));

    sh_battle_destroy(b);
}

static void test_skill_ammo_depletion(void) {
    ShBattle *b = make_test_battle(20.0);
    int32_t slot = add_test_op(b, 9, 5, 2000.0, 500.0, 1, NULL, 0);
    sh_battle_start(b);
    ShUnit *u = &b->units[slot];

    ShSkillRuntime rt;
    SkillCbLog log = { 0 };
    sh_skill_rt_init(&rt, SH_SK_AMMO, SH_TRIG_AUTO_RANGE, SH_SP_ATTACK, 5.0, 5.0, 0.0, 3, 1);
    rt.on_end = cb_end;
    rt.on_attack = cb_attack;
    rt.user_data = &log;

    assert(rt.charges == 1);
    assert(sh_skill_rt_can_cast(&rt, b, u, true, false));
    assert(!sh_skill_rt_can_cast(&rt, b, u, false, false));

    assert(sh_skill_rt_cast(&rt, b, u));
    assert(rt.active && rt.ammo_left == 3 && rt.ammo_max == 3);

    /* Add 1 extra bullet -> raises ammo_max to 4 */
    sh_skill_rt_add_ammo(&rt, 1);
    assert(rt.ammo_left == 4 && rt.ammo_max == 4);

    /* Attack with no_ammo override spends 0 ammo and gives 0 attack SP */
    log.force_no_ammo = true;
    sh_skill_rt_on_attack(&rt, b, u);
    assert(rt.active && rt.ammo_left == 4 && approx(rt.sp, 0.0, 1e-9));

    /* Consume 4 bullets -> auto-ends on last bullet */
    log.force_no_ammo = false;
    sh_skill_rt_on_attack(&rt, b, u);
    assert(rt.active && rt.ammo_left == 3);
    sh_skill_rt_consume_ammo(&rt, b, u);
    assert(rt.active && rt.ammo_left == 2);
    sh_skill_rt_on_attack(&rt, b, u);
    assert(rt.active && rt.ammo_left == 1);
    sh_skill_rt_on_attack(&rt, b, u);
    assert(!rt.active && rt.ammo_left == 0);
    assert(log.ends == 1 && log.last_end_reason == SH_SK_END_AMMO);
    /* Skill attack that ended ammo gave 0 attack SP */
    assert(approx(rt.sp, 0.0, 1e-9));

    /* Next normal attack DOES recover 1 attack SP */
    sh_skill_rt_on_attack(&rt, b, u);
    assert(approx(rt.sp, 1.0, 1e-9));

    sh_battle_destroy(b);
}

static void test_skill_charges_instant_pending_and_throttle(void) {
    ShBattle *b = make_test_battle(20.0);
    int32_t slot = add_test_op(b, 9, 5, 2000.0, 500.0, 1, NULL, 0);
    sh_battle_start(b);
    ShUnit *u = &b->units[slot];

    /* 1. Multi-charge instant WITH pending attack override */
    ShSkillRuntime rt;
    sh_skill_rt_init(&rt, SH_SK_INSTANT, SH_TRIG_DEFAULT, SH_SP_TIME, 4.0, 0.0, 0.0, 0, 3);
    rt.has_attack_override = true;

    /* Rollover: +10 SP with cost 4 -> 2 charges + 2 SP */
    sh_skill_rt_gain_sp(&rt, b, u, 10.0, SH_SP_REASON_TIME);
    assert(rt.charges == 2 && approx(rt.sp, 2.0, 1e-9));
    assert(approx(sh_skill_rt_sp_total(&rt, b, u), 10.0, 1e-9));

    /* Cap at 3 charges -> sp pinned to cost (4.0) */
    sh_skill_rt_gain_sp(&rt, b, u, 10.0, SH_SP_REASON_TIME);
    assert(rt.charges == 3 && approx(rt.sp, 4.0, 1e-9));

    /* Cast consumes 1 charge (was full -> sp resets to 0), enters pending_attack */
    assert(sh_skill_rt_cast(&rt, b, u));
    assert(rt.active && rt.pending_attack && rt.charges == 2 && approx(rt.sp, 0.0, 1e-9));

    /* Multi-charge with charges < max_charges CAN still gain SP while pending */
    assert(approx(sh_skill_rt_gain_sp(&rt, b, u, 1.5, SH_SP_REASON_TIME), 1.5, 1e-9));
    assert(approx(rt.sp, 1.5, 1e-9));

    /* Cannot cast another charge while pending_attack is true */
    assert(!sh_skill_rt_can_cast(&rt, b, u, true, false));

    /* Attack executes pending strike and clears pending_attack */
    sh_skill_rt_on_attack(&rt, b, u);
    assert(!rt.active && !rt.pending_attack && rt.charges == 2);

    /* 1-charge pending instant blocks SP gain while pending */
    ShSkillRuntime rt1;
    sh_skill_rt_init(&rt1, SH_SK_INSTANT, SH_TRIG_DEFAULT, SH_SP_TIME, 4.0, 4.0, 0.0, 0, 1);
    rt1.has_attack_override = true;
    assert(sh_skill_rt_cast(&rt1, b, u));
    assert(rt1.pending_attack);
    assert(approx(sh_skill_rt_gain_sp(&rt1, b, u, 2.0, SH_SP_REASON_TIME), 0.0, 1e-9));
    sh_skill_rt_on_attack(&rt1, b, u);
    assert(!rt1.pending_attack);

    /* 2. Non-attack instant with 1-interval throttle (next_cast_at) */
    ShSkillRuntime rti;
    sh_skill_rt_init(&rti, SH_SK_INSTANT, SH_TRIG_SP_FULL, SH_SP_TIME, 3.0, 9.0, 0.0, 0, 3);
    rti.has_attack_override = false; /* immediate cast, no next attack */
    b->time = 10.0;
    assert(sh_skill_rt_can_cast(&rti, b, u, false, false));
    assert(sh_skill_rt_cast(&rti, b, u));
    assert(!rti.active && !rti.pending_attack && rti.charges == 2);
    /* interval = 1.0s => next_cast_at == 11.0s */
    assert(approx(rti.next_cast_at, 11.0, 1e-9));
    b->time = 10.5;
    assert(!sh_skill_rt_can_cast(&rti, b, u, false, false));
    b->time = 11.0;
    assert(sh_skill_rt_can_cast(&rti, b, u, false, false));

    sh_battle_destroy(b);
}

static void test_skill_toggle_passive_and_triggers(void) {
    ShBattle *b = make_test_battle(20.0);
    int32_t slot = add_test_op(b, 9, 5, 2000.0, 500.0, 2, NULL, 0);
    sh_battle_start(b);
    ShUnit *u = &b->units[slot];

    /* 1. Toggle without drain (indefinite until toggled off) */
    ShSkillRuntime tog;
    sh_skill_rt_init(&tog, SH_SK_TOGGLE, SH_TRIG_MANUAL, SH_SP_TIME, 5.0, 5.0, 0.0, 0, 1);
    assert(!sh_skill_rt_can_cast(&tog, b, u, true, true)); /* MANUAL never auto-casts */
    assert(sh_skill_rt_toggle(&tog, b, u));
    assert(tog.active);
    sh_skill_rt_tick(&tog, b, u, 30.0);
    assert(tog.active);
    assert(sh_skill_rt_toggle(&tog, b, u));
    assert(!tog.active);

    /* 2. Toggle WITH SP upkeep drain */
    ShSkillRuntime tog_drain;
    sh_skill_rt_init(&tog_drain, SH_SK_TOGGLE, SH_TRIG_SP_FULL, SH_SP_TIME, 6.0, 6.0, 0.0, 0, 1);
    tog_drain.toggle_sp_drain_per_sec = 2.0;
    assert(sh_skill_rt_cast(&tog_drain, b, u));
    assert(tog_drain.active && approx(tog_drain.sp, 6.0, 1e-9));
    sh_skill_rt_tick(&tog_drain, b, u, 2.0);
    assert(tog_drain.active && approx(tog_drain.sp, 2.0, 1e-9));
    sh_skill_rt_tick(&tog_drain, b, u, 1.0);
    assert(!tog_drain.active && approx(tog_drain.sp, 0.0, 1e-9));

    /* 3. Passive skill */
    ShSkillRuntime pas;
    SkillCbLog log = { 0 };
    sh_skill_rt_init(&pas, SH_SK_PASSIVE, SH_TRIG_NEVER, SH_SP_NONE, 10.0, 5.0, 0.0, 0, 1);
    pas.on_tick = cb_tick;
    pas.user_data = &log;
    assert(pas.active && approx(pas.sp_cost, 0.0, 1e-9));
    assert(approx(sh_skill_rt_gain_sp(&pas, b, u, 10.0, SH_SP_REASON_GRANT), 0.0, 1e-9));
    sh_skill_rt_tick(&pas, b, u, 1.0);
    assert(log.ticks == 1);
    assert(!sh_skill_rt_end(&pas, b, u, SH_SK_END_MANUAL));
    assert(pas.active);
    assert(sh_skill_rt_end(&pas, b, u, SH_SK_END_DEATH));
    assert(!pas.active);

    /* 4. TAKE_DAMAGE trigger + SH_SP_HIT */
    ShSkillRuntime td;
    sh_skill_rt_init(&td, SH_SK_DURATION, SH_TRIG_TAKE_DAMAGE, SH_SP_HIT, 3.0, 2.0, 5.0, 0, 1);
    assert(!sh_skill_rt_can_cast(&td, b, u, true, true)); /* TAKE_DAMAGE doesn't auto-cast on tick */
    /* 1 hit fills 2 -> 3 SP and immediately casts on TAKE_DAMAGE! */
    assert(sh_skill_rt_on_hit_taken(&td, b, u));
    assert(td.active && approx(td.time_left, 5.0, 1e-9));

    /* 5. ALLY_LOW_HP trigger + SKILL_RANGE manual cooldown (3.0s) */
    ShSkillRuntime heal_sk;
    sh_skill_rt_init(&heal_sk, SH_SK_INSTANT, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME, 4.0, 4.0, 0.0, 0, 2);
    assert(!sh_skill_rt_can_cast(&heal_sk, b, u, true, false));
    assert(sh_skill_rt_can_cast(&heal_sk, b, u, false, true));

    ShSkillRuntime man_sk;
    sh_skill_rt_init(&man_sk, SH_SK_INSTANT, SH_TRIG_SKILL_RANGE, SH_SP_TIME, 4.0, 8.0, 0.0, 0, 2);
    b->time = 5.0;
    assert(man_sk.manual);
    assert(sh_skill_rt_cast(&man_sk, b, u));
    assert(approx(man_sk.op_ready_at, 8.0, 1e-9)); /* 5.0 + 3.0s AUTO_OP_COOLDOWN */
    b->time = 7.0;
    assert(!sh_skill_rt_can_cast(&man_sk, b, u, true, false));
    b->time = 8.0;
    assert(sh_skill_rt_can_cast(&man_sk, b, u, true, false));

    /* 6. ACTIVE_RANGE trigger keys with/without no_range_extend */
    ShBuff re = { 0 };
    re.key_hash = sh_key_hash("perm:range");
    re.duration = INFINITY;
    re.persist = true;
    re.add_mask = (1u << SH_ADD_RANGE_EXTEND);
    re.add_vals[SH_ADD_RANGE_EXTEND] = 1.0;
    sh_unit_add_buff(b, u, &re);
    sh_unit_stats(b, u);

    ShSkillRuntime ar;
    sh_skill_rt_init(&ar, SH_SK_DURATION, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME, 5.0, 0.0, 5.0, 0, 1);
    ar.has_range_override = true;
    ar.range_override_rc[0] = 0; ar.range_override_rc[1] = 0;
    ar.range_override_rc[2] = 0; ar.range_override_rc[3] = 1;
    ar.range_override_count = 2;
    int32_t keys[16];
    int32_t k_ext = sh_skill_rt_trigger_keys(&ar, b, u, keys, 16);
    assert(k_ext == 3); /* extended by +1 tile */
    ar.no_range_extend = true;
    int32_t k_noext = sh_skill_rt_trigger_keys(&ar, b, u, keys, 16);
    assert(k_noext == 2); /* ignores rangeExtend */

    sh_battle_destroy(b);
}

/* =========================================================================
 * Profession Mechanics Tests (All 10 Archetypes)
 * ========================================================================= */

static void test_prof_1_boomerang_round_trip(void) {
    ShBattle *b = make_test_battle(20.0);
    int32_t op_slot = add_test_op(b, 10, 3, 1500.0, 300.0, 1, NULL, 0);
    int32_t en_slot = add_live_enemy(b, 6.0, 10.0, 1000.0, 0.0, 0.0, false);

    ShBoomerangPool pool;
    sh_boomerang_pool_init(&pool);
    assert(sh_boomerang_can_attack(&pool, op_slot));

    /* Throw 3.0 tiles outbound at 15.0 tiles/s => 0.2s outbound; 3.0 / 3.75 = 0.8s return */
    int32_t bid = sh_boomerang_throw(&pool, b, op_slot, en_slot, 300.0, SH_DMG_PHYS, 1.0, SH_BOOMERANG_OUT_SPEED);
    assert(bid >= 0);
    assert(!sh_boomerang_can_attack(&pool, op_slot));
    assert(pool.boomerangs_out[op_slot] == 1);

    /* After 0.1s: still flying out, no damage yet */
    assert(sh_boomerang_tick(&pool, b, 0.1) == 0);
    assert(approx(b->units[en_slot].hp, 1000.0, 1e-6));
    assert(!pool.items[bid].returning);

    /* After another 0.1s: hits target and starts return flight at 3.75 tiles/s */
    assert(sh_boomerang_tick(&pool, b, 0.1) == 0);
    assert(approx(b->units[en_slot].hp, 700.0, 1e-6));
    assert(pool.items[bid].active && pool.items[bid].returning);
    assert(!sh_boomerang_can_attack(&pool, op_slot)); /* STILL locked until caught! */

    /* After 0.4s return: halfway back, still locked */
    assert(sh_boomerang_tick(&pool, b, 0.4) == 0);
    assert(!sh_boomerang_can_attack(&pool, op_slot));

    /* After final 0.4s return: caught! Attack lock released! */
    assert(sh_boomerang_tick(&pool, b, 0.4) == 1);
    assert(sh_boomerang_can_attack(&pool, op_slot));
    assert(pool.boomerangs_out[op_slot] == 0 && pool.count == 0);

    sh_battle_destroy(b);
}

static void test_prof_2_chain_attack_and_chain_heal(void) {
    ShBattle *b = make_test_battle(20.0);
    int32_t caster = add_test_op(b, 10, 3, 1500.0, 200.0, 1, NULL, 0);
    int32_t medic = add_test_op(b, 9, 2, 1500.0, 400.0, 1, NULL, 0);
    int32_t a0 = add_test_op(b, 9, 4, 2000.0, 100.0, 2, NULL, 0);
    int32_t a1 = add_test_op(b, 9, 5, 2000.0, 100.0, 2, NULL, 0);
    int32_t a2 = add_test_op(b, 9, 6, 2000.0, 100.0, 2, NULL, 0);
    /* Place 4 enemies: e0 at (5,10), e1 at (6,10) [d=1.0], e2 at (7,10) [d=1.0 from e1], e3 far at (10,10) [d=3.0] */
    int32_t e0 = add_live_enemy(b, 5.0, 10.0, 1000.0, 0.0, 0.0, false);
    int32_t e1 = add_live_enemy(b, 6.0, 10.0, 1000.0, 0.0, 0.0, false);
    int32_t e2 = add_live_enemy(b, 7.0, 10.0, 1000.0, 0.0, 0.0, false);
    int32_t e3 = add_live_enemy(b, 10.0, 10.0, 1000.0, 0.0, 0.0, false);

    ShChainConfig cfg = {
        .max_targets = 3,
        .bounce_mul = 0.85,
        .radius = SH_CHAIN_RADIUS,
        .sluggish_dur = 0.5,
        .slow_status = SH_STATUS_SLUGGISH,
        .can_hit_fly = true
    };
    int32_t hit_slots[8];
    int32_t hit_count = 0;
    double dealt = sh_prof_chain_attack(b, caster, e0, 200.0, SH_DMG_ARTS, &cfg, hit_slots, &hit_count);

    /* Hit e0 (200), e1 (170), e2 (144.5); never revisited; e3 untouched */
    assert(hit_count == 3);
    assert(hit_slots[0] == e0 && hit_slots[1] == e1 && hit_slots[2] == e2);
    assert(approx(b->units[e0].hp, 1000.0 - 200.0, 1e-6));
    assert(approx(b->units[e1].hp, 1000.0 - 170.0, 1e-6));
    assert(approx(b->units[e2].hp, 1000.0 - 144.5, 1e-6));
    assert(approx(b->units[e3].hp, 1000.0, 1e-6));
    assert(approx(dealt, 514.5, 1e-6));

    /* Sluggish (0.2x move speed) applied to struck enemies */
    assert(approx(sh_unit_stats(b, &b->units[e0])->move_speed, 0.2, 1e-6));
    assert(approx(sh_unit_stats(b, &b->units[e1])->move_speed, 0.2, 1e-6));
    assert(approx(sh_unit_stats(b, &b->units[e2])->move_speed, 0.2, 1e-6));
    assert(approx(sh_unit_stats(b, &b->units[e3])->move_speed, 1.0, 1e-6));

    /* Chain Heal: 3 allies in adjacent 3x3 tiles, 25% falloff (0.75x) */
    b->units[a0].hp = 1000.0;
    b->units[a1].hp = 1000.0;
    b->units[a2].hp = 1000.0;

    int32_t healed_slots[8];
    int32_t healed_cnt = 0;
    double htot = sh_prof_chain_heal(b, medic, a0, 400.0, 3, 0.75, NULL, NULL, healed_slots, &healed_cnt);
    assert(healed_cnt == 3);
    assert(healed_slots[0] == a0 && healed_slots[1] == a1 && healed_slots[2] == a2);
    assert(approx(b->units[a0].hp, 1400.0, 1e-6));
    assert(approx(b->units[a1].hp, 1300.0, 1e-6));
    assert(approx(b->units[a2].hp, 1225.0, 1e-6));
    assert(approx(htot, 925.0, 1e-6));

    sh_battle_destroy(b);
}

static bool heal_through_match_slot(const ShUnit *healer, const ShUnit *ally, void *ctx) {
    (void)healer;
    return ally->slot == *(const int32_t *)ctx;
}

static void test_prof_3_medic_modes(void) {
    ShBattle *b = make_test_battle(20.0);
    int32_t wide_range[] = { 0,0, 0,1, 0,2, 0,3, 0,4, 1,1, 1,2 };
    int32_t med = add_test_op(b, 9, 2, 1500.0, 400.0, 1, wide_range, 7);
    int32_t near_ally = add_test_op(b, 9, 4, 2000.0, 100.0, 2, NULL, 0); /* dist 2 */
    int32_t far_ally  = add_test_op(b, 9, 6, 2000.0, 100.0, 2, NULL, 0); /* dist 4 > 2 */
    int32_t mon3tr    = add_test_op(b, 10, 3, 2000.0, 100.0, 2, NULL, 0);
    sh_battle_start(b);

    /* 1. Wide-range medic far_mul (0.8 beyond Chebyshev distance 2) */
    b->units[near_ally].hp = 1000.0;
    b->units[far_ally].hp = 1000.0;
    ShHealSpec wide_sp = { .mode = SH_HEAL_SINGLE, .far_mul = 0.8, .near_dist = 2 };
    double h1 = sh_prof_heal_execute(b, med, near_ally, 400.0, &wide_sp, NULL, NULL);
    double h2 = sh_prof_heal_execute(b, med, far_ally, 400.0, &wide_sp, NULL, NULL);
    assert(approx(h1, 400.0, 1e-6));
    assert(approx(h2, 320.0, 1e-6));

    /* 2. Wandering medic element_heal_ratio = 0.5 */
    b->units[near_ally].elem[SH_ELEM_BURN] = 350.0;
    b->units[near_ally].elem[SH_ELEM_NEURAL] = 100.0;
    ShHealSpec wander_sp = { .mode = SH_HEAL_SINGLE, .element_heal_ratio = 0.5 };
    sh_prof_heal_execute(b, med, near_ally, 400.0, &wander_sp, NULL, NULL);
    /* atk=400 * 0.5 = 200 element recovery on EVERY gauge */
    assert(approx(b->units[near_ally].elem[SH_ELEM_BURN], 150.0, 1e-6));
    assert(approx(b->units[near_ally].elem[SH_ELEM_NEURAL], 0.0, 1e-6));

    /* 3. Overheal converts excess to shield (capped at max_hp) */
    b->units[near_ally].hp = 1900.0;
    ShHealSpec over_sp = { .mode = SH_HEAL_SINGLE, .overheal = true, .overheal_duration = 10.0 };
    double h_over = sh_prof_heal_execute(b, med, near_ally, 400.0, &over_sp, NULL, NULL);
    assert(approx(h_over, 100.0, 1e-6));
    assert(approx(b->units[near_ally].hp, 2000.0, 1e-6));
    assert(approx(sh_unit_stats(b, &b->units[near_ally])->shield, 300.0, 1e-6));

    /* 4. heal_through bypasses SH_FLAG_NO_HEAL / SH_FLAG_HEAL_FREE */
    ShBuff noh = { 0 };
    noh.key_hash = sh_key_hash("test:noheal");
    noh.duration = INFINITY;
    noh.flags = SH_FLAG_NO_HEAL | SH_FLAG_HEAL_FREE;
    sh_unit_add_buff(b, &b->units[mon3tr], &noh);
    b->units[mon3tr].hp = 1000.0;

    ShHealSpec plain_sp = { .mode = SH_HEAL_SINGLE };
    assert(approx(sh_prof_heal_execute(b, med, mon3tr, 400.0, &plain_sp, NULL, NULL), 0.0, 1e-9));

    ShHealSpec ht_sp = { .mode = SH_HEAL_SINGLE, .heal_through = heal_through_match_slot, .heal_through_ctx = &mon3tr };
    assert(approx(sh_prof_heal_execute(b, med, mon3tr, 400.0, &ht_sp, NULL, NULL), 400.0, 1e-6));
    assert(approx(b->units[mon3tr].hp, 1400.0, 1e-6));

    /* 5. Multi-target (Ring Healer, count=3) selects lowest HP ratio injured allies */
    b->units[near_ally].hp = 1200.0;
    b->units[far_ally].hp = 1500.0;
    ShHealSpec multi_sp = { .mode = SH_HEAL_MULTI, .count = 3, .heal_through = heal_through_match_slot, .heal_through_ctx = &mon3tr };
    int32_t out_t[4];
    int32_t out_n = 0;
    sh_prof_heal_execute(b, med, -1, 200.0, &multi_sp, out_t, &out_n);
    assert(out_n == 3);
    assert(out_t[0] == near_ally); /* 1200/2000 = 0.60 lowest */
    assert(out_t[1] == mon3tr);    /* 1400/2000 = 0.70 second */
    assert(out_t[2] == far_ally);  /* 1500/2000 = 0.75 third */

    sh_battle_destroy(b);
}

static void test_prof_4_funnel_drone_ramp(void) {
    ShFunnelState st;
    sh_funnel_init(&st, SH_FUNNEL_INIT_DEFAULT, SH_FUNNEL_DELTA_DEFAULT, SH_FUNNEL_MAX_DEFAULT);

    /* Exact ramp on target 101: 0.20, 0.35, 0.50, 0.65, 0.80, 0.95, 1.10, 1.10 */
    const double expected[] = { 0.20, 0.35, 0.50, 0.65, 0.80, 0.95, 1.10, 1.10 };
    for (int i = 0; i < 8; i++) {
        double s = sh_funnel_step(&st, 101);
        assert(approx(s, expected[i], 1e-12));
    }
    /* Target switch to 202 resets immediately to 0.20 */
    assert(approx(sh_funnel_step(&st, 202), 0.20, 1e-12));
    assert(st.hits == 0 && st.target_id == 202);
    assert(approx(sh_funnel_step(&st, 202), 0.35, 1e-12));

    /* Explicit reset clears target lock */
    sh_funnel_reset(&st);
    assert(st.target_id == -1 && st.hits == 0 && approx(st.cur_scale, 0.20, 1e-12));
}

static void test_prof_5_mystic_caster(void) {
    ShBattle *b = make_test_battle(20.0);
    int32_t caster = add_test_op(b, 10, 3, 1500.0, 300.0, 1, NULL, 0);
    int32_t enemy  = add_live_enemy(b, 5.0, 10.0, 2000.0, 0.0, 0.0, false);

    ShMysticState st;
    sh_mystic_init(&st, 3);
    assert(sh_mystic_store(&st));
    assert(sh_mystic_store(&st));
    assert(sh_mystic_store(&st));
    assert(!sh_mystic_store(&st)); /* capped at store_max = 3 */
    assert(st.stored == 3);

    int32_t hits = 0;
    double dealt = sh_prof_mystic_attack(&st, b, caster, enemy, 300.0, SH_DMG_ARTS, &hits);
    assert(hits == 4); /* 1 base + 3 stored */
    assert(st.stored == 0);
    assert(approx(dealt, 1200.0, 1e-6));
    assert(approx(b->units[enemy].hp, 800.0, 1e-6));

    sh_battle_destroy(b);
}

static void test_prof_6_dollkeeper_swap_and_restore(void) {
    ShBattle *b = make_test_battle(20.0);
    int32_t op_slot = add_test_op(b, 10, 4, 2000.0, 500.0, 2, NULL, 0);
    int32_t en_slot = add_live_enemy(b, 4.0, 10.0, 1000.0, 0.0, 0.0, false);
    ShUnit *u = &b->units[op_slot];
    ShUnit *e = &b->units[en_slot];

    /* Simulate op blocking enemy and suffering stun */
    b->ally_ranges[u->ally_idx].blocking[0] = (int16_t)en_slot;
    u->blocking_count = 1;
    u->block_used = 1;
    e->blocked_by = (int16_t)op_slot;
    sh_unit_apply_status(b, u, SH_STATUS_STUN, 5.0, 0.0, -1);

    ShDollState doll;
    sh_doll_init(&doll, 20.0, 1.0, true);

    /* Fatal blow prevented -> swaps into substitute */
    u->hp = 0.0;
    assert(sh_doll_on_fatal(&doll, b, u));
    assert(doll.in_doll && doll.switching && doll.swap_count == 1);
    assert(u->alive && approx(u->hp, 2000.0, 1e-6));
    assert(u->blocking_count == 0 && e->blocked_by == -1);
    assert(sh_unit_stats(b, u)->block_cnt == 0);
    assert((sh_unit_stats(b, u)->flags & (SH_FLAG_NO_SP | SH_FLAG_DISARM | SH_FLAG_SILENCE)) != 0u);
    assert((sh_unit_stats(b, u)->flags & SH_FLAG_STUN) == 0u); /* status cleared on switch */

    /* During 1.0s switch animation: fatal blow is prevented (undying) */
    assert(sh_doll_on_fatal(&doll, b, u));

    /* Advance past 1.0s switch animation -> now vulnerable substitute */
    assert(!sh_doll_tick(&doll, b, u, 1.0));
    assert(doll.in_doll && !doll.switching);
    /* Fatal blow on substitute is NOT prevented */
    assert(!sh_doll_on_fatal(&doll, b, u));

    /* Advance 20.0s -> substitute expires, original operator restored */
    assert(sh_doll_tick(&doll, b, u, 20.0));
    assert(!doll.in_doll && doll.switching);
    assert(!sh_doll_tick(&doll, b, u, 1.0));
    assert(!doll.switching);
    assert(sh_unit_stats(b, u)->block_cnt == 2);
    assert(approx(u->hp, 2000.0, 1e-6));

    sh_battle_destroy(b);
}

static void test_prof_7_musha_reaper_juggernaut_and_hit_all_blocked(void) {
    ShBattle *b = make_test_battle(20.0);
    int32_t musha  = add_test_op(b, 10, 3, 2000.0, 500.0, 1, NULL, 0);
    int32_t reaper = add_test_op(b, 10, 4, 2000.0, 500.0, 2, NULL, 0);
    int32_t jugg   = add_test_op(b, 10, 5, 3000.0, 400.0, 3, NULL, 0);
    int32_t medic  = add_test_op(b, 9, 4, 1500.0, 400.0, 1, NULL, 0);
    sh_battle_start(b);

    /* Apply noHeal + healFree on musha/reaper/juggernaut */
    ShBuff nh = { 0 };
    nh.key_hash = sh_key_hash("trait:noheal");
    nh.duration = INFINITY;
    nh.flags = SH_FLAG_NO_HEAL | SH_FLAG_HEAL_FREE;
    sh_unit_add_buff(b, &b->units[musha], &nh);
    sh_unit_add_buff(b, &b->units[reaper], &nh);
    sh_unit_add_buff(b, &b->units[jugg], &nh);

    /* Juggernaut cannot be healed by medic */
    b->units[jugg].hp = 1000.0;
    assert(approx(sh_prof_heal_single_with_opts(b, medic, jugg, 500.0, false, INFINITY, false, false), 0.0, 1e-9));

    /* Musha self-heals 70 HP per hit ignoring noHeal & healFree */
    b->units[musha].hp = 1000.0;
    assert(approx(sh_prof_musha_on_hit(b, musha, 70.0), 70.0, 1e-6));
    assert(approx(b->units[musha].hp, 1070.0, 1e-6));

    /* Reaper AoE hit: hit 5 enemies, capped by block_cnt (2) => 2 * 50 = 100 HP */
    b->units[reaper].hp = 1000.0;
    assert(approx(sh_prof_reaper_on_aoe_hit(b, reaper, 5, 50.0), 100.0, 1e-6));
    assert(approx(b->units[reaper].hp, 1100.0, 1e-6));

    /* Reaper exact queue (0.05s window capped at block_cnt=2, delivered every 0.12s) */
    ShReaperQueue rq;
    sh_reaper_queue_init(&rq);
    b->time = 1.0;
    assert(sh_reaper_queue_record_hit(&rq, b, &b->units[reaper], 50.0));
    assert(sh_reaper_queue_record_hit(&rq, b, &b->units[reaper], 50.0));
    assert(!sh_reaper_queue_record_hit(&rq, b, &b->units[reaper], 50.0)); /* 3rd rejected in window */
    assert(approx(sh_reaper_queue_tick(&rq, b, &b->units[reaper]), 50.0, 1e-6));
    b->time = 1.06;
    assert(approx(sh_reaper_queue_tick(&rq, b, &b->units[reaper]), 0.0, 1e-9));
    b->time = 1.12;
    assert(approx(sh_reaper_queue_tick(&rq, b, &b->units[reaper]), 50.0, 1e-6));
    assert(approx(b->units[reaper].hp, 1200.0, 1e-6));

    /* hit_all_blocked: max(1, block_cnt) */
    assert(sh_prof_hit_all_blocked_count(b, &b->units[jugg], 0) == 3);
    assert(sh_prof_hit_all_blocked_count(b, &b->units[jugg], 1) == 4);

    sh_battle_destroy(b);
}

static void test_prof_8_merchant_dp_drain_and_retreat(void) {
    ShBattle *b = make_test_battle(7.0); /* 7 DP: pays 3 twice (leaves 1), then retreats on 3rd */
    int32_t merch_slot = add_test_op(b, 10, 4, 1500.0, 400.0, 1, NULL, 0);
    sh_battle_start(b);
    ShUnit *u = &b->units[merch_slot];

    ShMerchantState st;
    sh_merchant_init(&st, 3.0, 3.0);

    /* At t=2.0s: no drain yet */
    assert(sh_prof_merchant_tick(&st, b, u, 2.0) == 0);
    assert(approx(b->players[0].dp, 7.0, 1e-9));

    /* At t=3.0s: drains 3 DP -> 4 DP */
    assert(sh_prof_merchant_tick(&st, b, u, 1.0) == 1);
    assert(approx(b->players[0].dp, 4.0, 1e-9) && st.payments == 1 && u->alive);

    /* At t=6.0s: drains 3 DP -> 1 DP */
    assert(sh_prof_merchant_tick(&st, b, u, 3.0) == 1);
    assert(approx(b->players[0].dp, 1.0, 1e-9) && st.payments == 2 && u->alive);

    /* At t=9.0s: only 1 DP < 3 DP -> retreats! */
    assert(sh_prof_merchant_tick(&st, b, u, 3.0) == -1);
    assert(st.retreated && !u->alive && !u->deployed && u->removed);
    assert(b->occ[10 * SH_COLS + 4] == -1);

    sh_battle_destroy(b);
}

static void test_prof_9_bard_aura_regen(void) {
    ShBattle *b = make_test_battle(20.0);
    int32_t bard_range[] = { 0,0, 0,1, 0,-1, 1,0, -1,0 };
    int32_t bard1 = add_test_op(b, 10, 4, 1500.0, 300.0, 1, bard_range, 5);
    int32_t bard2 = add_test_op(b, 10, 5, 1500.0, 200.0, 1, bard_range, 5);
    int32_t in_ally  = add_test_op(b, 10, 3, 2000.0, 400.0, 2, NULL, 0); /* in bard1 range */
    int32_t out_ally = add_test_op(b, 10, 9, 2000.0, 400.0, 2, NULL, 0); /* outside both */
    sh_battle_start(b);

    /* Even while stunned, bard aura keeps running! */
    sh_unit_apply_status(b, &b->units[bard1], SH_STATUS_STUN, 10.0, 0.0, -1);

    ShBardState bs1, bs2;
    sh_bard_init(&bs1, 0.10); /* 300 * 0.10 = 30 HP/s */
    sh_bard_init(&bs2, 0.10); /* 200 * 0.10 = 20 HP/s */

    int32_t n1 = sh_prof_bard_tick(&bs1, b, &b->units[bard1], 0.25);
    assert(n1 == 3); /* bard1, bard2 (at 10,5), in_ally (at 10,3) */
    assert(approx(sh_unit_stats(b, &b->units[in_ally])->hp_regen, 30.0, 1e-6));
    assert(approx(sh_unit_stats(b, &b->units[out_ally])->hp_regen, 0.0, 1e-6));

    /* Second bard stacks additively on overlapping allies (bard1 & bard2 overlap at (10,4) & (10,5)) */
    sh_prof_bard_tick(&bs2, b, &b->units[bard2], 0.25);
    assert(approx(sh_unit_stats(b, &b->units[bard1])->hp_regen, 50.0, 1e-6));
    assert(approx(sh_unit_stats(b, &b->units[in_ally])->hp_regen, 30.0, 1e-6));

    sh_battle_destroy(b);
}

static void test_prof_10_fortress_melee_ranged_switch(void) {
    ShBattle *b = make_test_battle(20.0);
    /* Fortress range: 2..4 tiles ahead (blind spot at 0,0 and 0,1) */
    int32_t fort_range[] = { 0,2, 0,3, 0,4 };
    int32_t fort_slot = add_test_op(b, 10, 3, 3000.0, 800.0, 3, fort_range, 3);
    int32_t far_en = add_live_enemy(b, 6.0, 10.0, 2000.0, 0.0, 0.0, false); /* in ranged artillery grid */
    ShUnit *fort = &b->units[fort_slot];

    ShAttackProfile base = {
        .dmg_type = SH_DMG_PHYS, .ranged = true, .can_hit_fly = true,
        .max_targets = 1, .multi_hit = 1, .dmg_mul = 1.0,
        .splash_radius = 1.0, .splash_mul = 1.0, .projectile_speed = 8.0, .elem_id = -1
    };
    ShAttackProfile eff;
    ShFortressMode mode;

    /* Unblocked with enemy in ranged grid -> RANGED SPLASH ARTILLERY (ground-only) */
    sh_prof_fortress_effective_profile(b, fort, &base, &eff, &mode);
    assert(mode == SH_FORTRESS_RANGED_ARTILLERY);
    assert(eff.ranged && eff.ground_only && !eff.can_hit_fly && approx(eff.splash_radius, 1.0, 1e-9));

    /* Blocking >= 1 enemy -> switches cleanly to MELEE (no splash, no projectile) */
    b->ally_ranges[fort->ally_idx].blocking[0] = (int16_t)far_en;
    fort->blocking_count = 1;
    sh_prof_fortress_effective_profile(b, fort, &base, &eff, &mode);
    assert(mode == SH_FORTRESS_MELEE);
    assert(!eff.ranged && approx(eff.splash_radius, 0.0, 1e-9) && approx(eff.projectile_speed, 0.0, 1e-9));

    /* Unblocked again -> back to RANGED ARTILLERY */
    fort->blocking_count = 0;
    assert(sh_prof_fortress_mode(b, fort) == SH_FORTRESS_RANGED_ARTILLERY);

    /* Own-tile unblockable enemy fallback when ranged grid is empty -> MELEE */
    b->units[far_en].alive = false;
    (void)add_live_enemy(b, 3.0, 10.0, 1000.0, 0.0, 0.0, false);
    assert(sh_prof_fortress_mode(b, fort) == SH_FORTRESS_MELEE);

    sh_battle_destroy(b);
}

int main(void) {
    printf("=== Running sh_skills & professions C23 test suite ===\n");
    RUN_TEST(test_skill_duration_overdrive_and_cost);
    RUN_TEST(test_skill_ammo_depletion);
    RUN_TEST(test_skill_charges_instant_pending_and_throttle);
    RUN_TEST(test_skill_toggle_passive_and_triggers);
    RUN_TEST(test_prof_1_boomerang_round_trip);
    RUN_TEST(test_prof_2_chain_attack_and_chain_heal);
    RUN_TEST(test_prof_3_medic_modes);
    RUN_TEST(test_prof_4_funnel_drone_ramp);
    RUN_TEST(test_prof_5_mystic_caster);
    RUN_TEST(test_prof_6_dollkeeper_swap_and_restore);
    RUN_TEST(test_prof_7_musha_reaper_juggernaut_and_hit_all_blocked);
    RUN_TEST(test_prof_8_merchant_dp_drain_and_retreat);
    RUN_TEST(test_prof_9_bard_aura_regen);
    RUN_TEST(test_prof_10_fortress_melee_ranged_switch);
    printf("=== ALL %d/14 SKILL & PROFESSION TESTS PASSED ===\n", g_tests_passed);
    return 0;
}
