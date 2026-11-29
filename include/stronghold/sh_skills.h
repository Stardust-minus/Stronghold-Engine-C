#ifndef STRONGHOLD_SH_SKILLS_H
#define STRONGHOLD_SH_SKILLS_H

#include "sh_sim.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Part A: Full Skill Runtime (exact port of server/sim/skills.js)
 * ========================================================================= */

typedef enum ShSkillKind {
    SH_SK_DURATION = 0,
    SH_SK_AMMO     = 1,
    SH_SK_INSTANT  = 2,
    SH_SK_PASSIVE  = 3,
    SH_SK_TOGGLE   = 4
} ShSkillKind;

typedef enum ShSkillTrigger {
    SH_TRIG_DEFAULT       = 0,
    SH_TRIG_AUTO_RANGE    = 1,
    SH_TRIG_SKILL_RANGE   = 2,
    SH_TRIG_ACTIVE_RANGE  = 3,
    SH_TRIG_SP_FULL       = 4,
    SH_TRIG_TAKE_DAMAGE   = 5,
    SH_TRIG_MANUAL        = 6,
    SH_TRIG_NEVER         = 7,
    SH_TRIG_ALLY_LOW_HP   = 8,
    SH_TRIG_SEARCH        = 9,
    SH_TRIG_CUSTOM_RANGE  = 10,
    SH_TRIG_GDGLOW_SKILL_2 = 11,
    SH_TRIG_AUTO_STOP     = 12
} ShSkillTrigger;

typedef enum ShSkillSpType {
    SH_SP_TIME   = 0,
    SH_SP_ATTACK = 1,
    SH_SP_HIT    = 2,
    SH_SP_NONE   = 3
} ShSkillSpType;

typedef enum ShSpGainReason {
    SH_SP_REASON_TIME        = 0,
    SH_SP_REASON_ATTACK      = 1,
    SH_SP_REASON_HIT         = 2,
    SH_SP_REASON_INIT        = 3,
    SH_SP_REASON_GRANT       = 4,
    SH_SP_REASON_IGNORE_LOCK = 5
} ShSpGainReason;

typedef enum ShSkillEndReason {
    SH_SK_END_DURATION   = 0,
    SH_SK_END_AMMO       = 1,
    SH_SK_END_INSTANT    = 2,
    SH_SK_END_MANUAL     = 3,
    SH_SK_END_DEATH      = 4,
    SH_SK_END_TOGGLE_OFF = 5,
    SH_SK_END_WITHDRAWN  = 6,
    SH_SK_END_SUBSTITUTE = 7
} ShSkillEndReason;

typedef struct ShSkillRuntime ShSkillRuntime;

typedef void (*ShSkillStartFn)(ShSkillRuntime *rt, ShBattle *b, ShUnit *u, void *user_data);
typedef void (*ShSkillEndFn)(ShSkillRuntime *rt, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data);
typedef void (*ShSkillTickFn)(ShSkillRuntime *rt, ShBattle *b, ShUnit *u, double dt, void *user_data);
typedef void (*ShSkillAttackFn)(ShSkillRuntime *rt, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *user_data);
typedef void (*ShSkillHitFn)(ShSkillRuntime *rt, ShBattle *b, ShUnit *u, int32_t target_slot, double dealt, void *user_data);

struct ShSkillRuntime {
    ShSkillKind kind;
    ShSkillTrigger trigger;
    ShSkillSpType sp_type;

    double sp;
    double sp_cost;
    double sp_cost_mul;
    double init_sp;
    double duration;
    double time_left;

    int32_t ammo_left;
    int32_t ammo_max;
    int32_t charges;
    int32_t max_charges;

    bool overdrive;           /* true while active & time_left <= duration / 2 + 1e-9 */
    bool pending_attack;      /* instant/charges: next attack consumes skill override */
    bool has_attack_override; /* instant/charges: true if cast queues a pending next-attack */
    bool manual;              /* MANUAL skill waits SH_AUTO_OP_COOLDOWN (3.0s) between auto-casts */
    bool active;
    bool no_range_extend;
    bool has_range_override;

    double next_cast_at;      /* 1-interval throttle for non-attack instant/charge casts */
    double op_ready_at;       /* AUTO_OP_COOLDOWN deadline */
    double last_start_at;
    double toggle_sp_drain_per_sec; /* optional SP/s upkeep for toggle skills (0 = infinite) */
    double ally_hp_threshold; /* HP ratio threshold for SH_TRIG_ALLY_LOW_HP (default 1.0) */
    uint32_t activations;

    int8_t range_override_rc[SH_MAX_RANGE_CELLS * 2];
    int32_t range_override_count;

    bool has_skill_buff;
    uint32_t buff_key_hash;
    ShBuff skill_buff;

    ShSkillStartFn  on_start;
    ShSkillEndFn    on_end;
    ShSkillTickFn   on_tick;
    ShSkillAttackFn on_attack;
    ShSkillHitFn    on_hit;
    void *user_data;
};

/* Skill runtime lifecycle & execution */
SH_API void sh_skill_rt_init(ShSkillRuntime *rt, ShSkillKind kind, ShSkillTrigger trigger,
                             ShSkillSpType sp_type, double sp_cost, double init_sp,
                             double duration, int32_t ammo_max, int32_t max_charges);
SH_API void sh_skill_rt_reset(ShSkillRuntime *rt, ShBattle *b, ShUnit *u, double carry_sp);
SH_API double sh_skill_rt_effective_cost(const ShSkillRuntime *rt, double sp_cost_flat);
SH_API void sh_skill_rt_set_cost_mul(ShSkillRuntime *rt, const ShBattle *b, ShUnit *u, double mul);
SH_API void sh_skill_rt_normalize(ShSkillRuntime *rt, const ShBattle *b, ShUnit *u);
SH_API double sh_skill_rt_sp_total(const ShSkillRuntime *rt, const ShBattle *b, ShUnit *u);
SH_API double sh_skill_rt_gain_sp(ShSkillRuntime *rt, ShBattle *b, ShUnit *u,
                                  double amount, ShSpGainReason reason);
SH_API void sh_skill_rt_tick(ShSkillRuntime *rt, ShBattle *b, ShUnit *u, double dt);
SH_API bool sh_skill_rt_can_cast(const ShSkillRuntime *rt, const ShBattle *b, ShUnit *u,
                                 bool has_target, bool ally_low_hp);
SH_API bool sh_skill_rt_cast(ShSkillRuntime *rt, ShBattle *b, ShUnit *u);
SH_API bool sh_skill_rt_end(ShSkillRuntime *rt, ShBattle *b, ShUnit *u, ShSkillEndReason reason);
SH_API bool sh_skill_rt_toggle(ShSkillRuntime *rt, ShBattle *b, ShUnit *u);
SH_API bool sh_skill_rt_consume_ammo(ShSkillRuntime *rt, ShBattle *b, ShUnit *u);
SH_API void sh_skill_rt_on_attack(ShSkillRuntime *rt, ShBattle *b, ShUnit *u);
SH_API bool sh_skill_rt_on_hit_taken(ShSkillRuntime *rt, ShBattle *b, ShUnit *u);
SH_API void sh_skill_rt_on_hit_dealt(ShSkillRuntime *rt, ShBattle *b, ShUnit *u,
                                     int32_t target_slot, double dealt);
SH_API void sh_skill_rt_add_ammo(ShSkillRuntime *rt, int32_t delta);
SH_API void sh_skill_rt_extend(ShSkillRuntime *rt, double seconds);
SH_API void sh_skill_rt_add_charge(ShSkillRuntime *rt, const ShBattle *b, ShUnit *u, int32_t delta);
SH_API int32_t sh_skill_rt_trigger_keys(const ShSkillRuntime *rt, const ShBattle *b, ShUnit *u,
                                        int32_t *out_keys, int32_t max_keys);

/* =========================================================================
 * Part B: Complete Profession Mechanics (exact port of server/sim/professions.js)
 * ========================================================================= */

/* 1. Boomerang (Loopshooter) */
#define SH_BOOMERANG_OUT_SPEED 15.0
#define SH_MAX_BOOMERANGS      64

typedef struct ShBoomerang {
    bool active;
    bool returning;
    int32_t thrower_slot;
    int32_t thrower_deploy_seq;
    int32_t target_slot;
    int32_t target_deploy_seq;
    double x;
    double y;
    double tx;
    double ty;
    double out_speed;
    double return_speed;
    double amount;
    double mul;
    uint8_t dmg_type;
    double splash_radius;
    double splash_mul;
} ShBoomerang;

typedef struct ShBoomerangPool {
    ShBoomerang items[SH_MAX_BOOMERANGS];
    int32_t count;
    int32_t boomerangs_out[SH_MAX_UNITS];
} ShBoomerangPool;

SH_API void sh_boomerang_pool_init(ShBoomerangPool *pool);
SH_API bool sh_boomerang_can_attack(const ShBoomerangPool *pool, int32_t thrower_slot);
SH_API int32_t sh_boomerang_throw(ShBoomerangPool *pool, ShBattle *b,
                                  int32_t thrower_slot, int32_t target_slot,
                                  double amount, ShDmgType dmg_type, double mul,
                                  double out_speed);
SH_API int32_t sh_boomerang_tick(ShBoomerangPool *pool, ShBattle *b, double dt);
SH_API void sh_boomerang_reset_unit(ShBoomerangPool *pool, int32_t thrower_slot);

/* 2. Chain Caster / Chain Medic */
typedef struct ShChainConfig {
    int32_t max_targets;     /* primary + bounces (default 3) */
    double bounce_mul;       /* per-bounce multiplier (e.g. 0.85 for 15% falloff, 0.75 for 25% falloff) */
    double radius;           /* enemy chain radius (default SH_CHAIN_RADIUS = 1.7) */
    double sluggish_dur;     /* sluggish duration on hits (default 0.5; 0 = disabled) */
    ShStatusId slow_status;  /* SH_STATUS_SLUGGISH (default if 0) or SH_STATUS_SLOW */
    double slow_value;       /* value for SH_STATUS_SLOW (ignored for SLUGGISH) */
    bool can_hit_fly;        /* default true for casters */
} ShChainConfig;

SH_API double sh_prof_chain_attack(ShBattle *b, int32_t src_slot, int32_t primary_target_slot,
                                   double amount, ShDmgType dmg_type,
                                   const ShChainConfig *cfg,
                                   int32_t *out_hit_slots, int32_t *out_hit_count);

typedef bool (*ShHealThroughFn)(const ShUnit *healer, const ShUnit *ally, void *ctx);

SH_API double sh_prof_chain_heal(ShBattle *b, int32_t healer_slot, int32_t primary_ally_slot,
                                 double amount, int32_t max_targets, double bounce_mul,
                                 ShHealThroughFn heal_through, void *ht_ctx,
                                 int32_t *out_healed_slots, int32_t *out_healed_count);

/* 3. Medic / Healer Modes */
typedef enum ShHealMode {
    SH_HEAL_SINGLE = 0,
    SH_HEAL_MULTI  = 1,
    SH_HEAL_CHAIN  = 2
} ShHealMode;

typedef struct ShHealSpec {
    ShHealMode mode;
    int32_t count;             /* multi/chain target count (default 3) */
    double bounce_mul;         /* chain falloff multiplier (default 0.75 = 25% falloff) */
    double far_mul;            /* wide-range medic penalty (default 1.0; healer branch 0.8) */
    int32_t near_dist;         /* Chebyshev distance threshold for far_mul (default 2) */
    double element_heal_ratio; /* wandering medic element gauge recovery = atk * ratio (default 0.0) */
    bool overheal;             /* excess heal converts to shield capped at max_hp */
    double overheal_duration;  /* overheal shield duration (default INFINITY) */
    double hp_at_most;         /* optional HP ratio filter (0 = any injured) */
    ShHealThroughFn heal_through;
    void *heal_through_ctx;
} ShHealSpec;

SH_API double sh_prof_heal_element(ShUnit *target, double amount, int32_t elem_id);
SH_API double sh_prof_heal_single_with_opts(ShBattle *b, int32_t healer_slot, int32_t target_slot,
                                            double amount, bool overheal, double overheal_duration,
                                            bool ignore_heal_free, bool heal_through);
SH_API double sh_prof_heal_execute(ShBattle *b, int32_t healer_slot, int32_t primary_target_slot,
                                   double base_amount, const ShHealSpec *spec,
                                   int32_t *out_targets, int32_t *out_count);

/* 4. Drone / Mech-Accord Caster (Funnel) */
#define SH_FUNNEL_INIT_DEFAULT  0.2
#define SH_FUNNEL_DELTA_DEFAULT 0.15
#define SH_FUNNEL_MAX_DEFAULT   1.1

typedef struct ShFunnelState {
    int32_t target_id;
    int32_t hits;
    double init_scale;
    double delta_scale;
    double max_scale;
    double cur_scale;
} ShFunnelState;

SH_API void sh_funnel_init(ShFunnelState *st, double init_scale, double delta_scale, double max_scale);
SH_API void sh_funnel_reset(ShFunnelState *st);
SH_API double sh_funnel_step(ShFunnelState *st, int32_t target_id);

/* 5. Mystic Caster */
typedef struct ShMysticState {
    int32_t stored;
    int32_t store_max; /* default 3 */
} ShMysticState;

SH_API void sh_mystic_init(ShMysticState *st, int32_t store_max);
SH_API void sh_mystic_reset(ShMysticState *st);
SH_API bool sh_mystic_store(ShMysticState *st);
SH_API int32_t sh_mystic_release(ShMysticState *st);
SH_API double sh_prof_mystic_attack(ShMysticState *st, ShBattle *b, int32_t src_slot,
                                    int32_t target_slot, double atk_amount, ShDmgType dmg_type,
                                    int32_t *out_hits);

/* 6. Dollkeeper */
#define SH_DOLL_SWITCH_DUR   1.0
#define SH_DOLL_SWAP_DEFAULT 20.0

typedef struct ShDollState {
    bool in_doll;
    bool switching;
    bool doll_no_attack;
    double swap_dur;
    double switch_dur;
    double swap_left;
    double switch_left;
    double doll_hp_mul;
    int32_t swap_count;
} ShDollState;

SH_API void sh_doll_init(ShDollState *st, double swap_dur, double doll_hp_mul, bool doll_no_attack);
SH_API bool sh_doll_on_fatal(ShDollState *st, ShBattle *b, ShUnit *u);
SH_API bool sh_doll_tick(ShDollState *st, ShBattle *b, ShUnit *u, double dt);

/* 7. Musha / Reaper / Juggernaut / Hit-All-Blocked */
#define SH_REAPER_WINDOW_DUR   0.05
#define SH_REAPER_DELIVERY_IV  0.12
#define SH_REAPER_QUEUE_CAP    64

typedef struct ShReaperQueue {
    double window_end;
    double next_heal_at;
    int32_t accepted;
    int32_t limit;
    int32_t head;
    int32_t count;
    double amounts[SH_REAPER_QUEUE_CAP];
} ShReaperQueue;

SH_API double sh_prof_musha_on_hit(ShBattle *b, int32_t unit_slot, double self_heal);
SH_API double sh_prof_reaper_on_aoe_hit(ShBattle *b, int32_t unit_slot, int32_t targets_hit, double self_heal);
SH_API void sh_reaper_queue_init(ShReaperQueue *q);
SH_API bool sh_reaper_queue_record_hit(ShReaperQueue *q, const ShBattle *b, ShUnit *u, double self_heal);
SH_API double sh_reaper_queue_tick(ShReaperQueue *q, ShBattle *b, ShUnit *u);
SH_API int32_t sh_prof_hit_all_blocked_count(const ShBattle *b, ShUnit *u, int32_t extra_max_targets);

/* 8. Merchant */
#define SH_MERCHANT_INTERVAL_DEFAULT 3.0
#define SH_MERCHANT_COST_DEFAULT     3.0

typedef struct ShMerchantState {
    double interval;
    double cost;
    double acc;
    int32_t payments;
    bool retreated;
} ShMerchantState;

SH_API void sh_merchant_init(ShMerchantState *st, double interval, double cost);
/* Returns 1 on DP payment, -1 on retreat (insufficient DP), 0 otherwise. */
SH_API int32_t sh_prof_merchant_tick(ShMerchantState *st, ShBattle *b, ShUnit *u, double dt);

/* 9. Bard */
#define SH_BARD_REGEN_IV    0.25
#define SH_BARD_REGEN_DUR   0.5
#define SH_BARD_AURA_RATIO  0.10

typedef struct ShBardState {
    double aura_ratio;
    double interval;
    double buff_dur;
    double acc;
} ShBardState;

SH_API void sh_bard_init(ShBardState *st, double aura_ratio);
/* Returns number of allies refreshed with the bard hp_regen aura buff. */
SH_API int32_t sh_prof_bard_tick(ShBardState *st, ShBattle *b, ShUnit *bard, double dt);

/* 10. Fortress Defender */
typedef enum ShFortressMode {
    SH_FORTRESS_RANGED_ARTILLERY = 0,
    SH_FORTRESS_MELEE            = 1
} ShFortressMode;

SH_API ShFortressMode sh_prof_fortress_mode(const ShBattle *b, const ShUnit *u);
SH_API void sh_prof_fortress_effective_profile(const ShBattle *b, const ShUnit *u,
                                               const ShAttackProfile *base,
                                               ShAttackProfile *out,
                                               ShFortressMode *out_mode);

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_SKILLS_H */
