#ifndef STRONGHOLD_SH_CONTENT_H
#define STRONGHOLD_SH_CONTENT_H

#include "sh_sim.h"
#include "sh_hooks.h"
#include "sh_skills.h"
#include "sh_mechanics.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Sentinel Tag for DSL-Originating Hook Emissions (anti-reentrancy guard)
 * ========================================================================= */

SH_API extern const uint32_t SH_HOOK_TAG_DSL_MAGIC;
#define SH_HOOK_TAG_DSL ((void *)&SH_HOOK_TAG_DSL_MAGIC)

/* =========================================================================
 * Part 1: Stage Devices System (content_core.c)
 * Matches server/sim/content/{devices,saltCannon}.js
 * ========================================================================= */

#define SH_MAX_STAGE_DEVICES   64
#define SH_MAX_DEVICE_TILES    32
#define SH_MAX_CANNON_FLIGHTS  32

typedef enum ShDeviceType {
    SH_DEV_AIRFLOW = 0,     /* Directional wind lane buff + optional periodic push */
    SH_DEV_CRATE,           /* Destructible crate device with HP + SH_OB_CRATE */
    SH_DEV_TURRET,          /* Periodic directional ranged arts/phys shooter */
    SH_DEV_SALT_CANNON,     /* Periodic charged blast cannon with optional boarding */
    SH_DEV_MOUND,           /* Elevates low ground tile to high ground platform */
    SH_DEV_COUNT
} ShDeviceType;

typedef enum ShAirflowRelation {
    SH_AIRFLOW_EQUAL = 0,
    SH_AIRFLOW_OPPOSITE = 1,
    SH_AIRFLOW_VERTICAL = 2
} ShAirflowRelation;

typedef struct ShTilePos {
    int16_t r;
    int16_t c;
} ShTilePos;

typedef struct ShStageDeviceSpec {
    ShDeviceType type;
    int32_t player_idx;          /* Owner player index (default 0) */
    int32_t row;
    int32_t col;
    ShDir dir;
    bool active;                 /* Default true; false = hidden/disabled by override */

    /* Explicit lane/range tiles (optional; if tile_count == 0, synthesized from dir & lane_length) */
    ShTilePos tiles[SH_MAX_DEVICE_TILES];
    int32_t tile_count;
    int32_t lane_length;         /* Auto-generated ray length when tile_count == 0 */

    /* SH_DEV_AIRFLOW parameters */
    double char_equal_atk;       /* Ally ATK% when facing with wind */
    double char_opp_atk;         /* Ally ATK% when facing against wind */
    double char_vert_atk;        /* Ally ATK% when facing perpendicular to wind */
    double enemy_equal_move;     /* Enemy move speed multiplier moving with wind (e.g. 1.5; 0 = 1.0) */
    double enemy_opp_move;       /* Enemy move speed multiplier moving against wind (e.g. 0.5; 0 = 1.0) */
    double push_interval;        /* Periodic directional push interval in sec (0 = buff only) */
    int32_t push_force;          /* Push strength (-1..5) for periodic wind gust */
    bool push_effect;            /* Use PUSH_TILES_EFFECT table if true */

    /* SH_DEV_CRATE parameters */
    double crate_hp;             /* Default 100.0 */

    /* SH_DEV_TURRET parameters */
    double turret_hp;            /* Default 100.0 */
    double turret_atk;           /* Default 200.0 */
    double turret_bat;           /* Default 1.0 */
    double turret_aspd;          /* Default 100.0 */
    ShDmgType turret_dmg_type;   /* Default SH_DMG_ARTS */
    double turret_fragile_dur;   /* Fragile duration on hit (0 = none) */
    double turret_fragile_val;   /* Fragile strength (e.g. 0.25 for +25% dmg taken) */
    double turret_aspd_per_layer;
    double turret_aspd_max;
    double turret_frag_per_layer;
    double turret_frag_max;
    int32_t turret_bond_layers;  /* Bond layers scaling turret ASPD & fragile */

    /* SH_DEV_SALT_CANNON parameters */
    double cannon_hp;            /* Default 1000.0 */
    double cannon_atk;           /* Blast damage (default 500.0) */
    ShDmgType cannon_dmg_type;   /* Default SH_DMG_PHYS */
    double cannon_sp_cost;       /* Charge threshold (default 6.0) */
    double cannon_init_sp;       /* Starting SP (default 0.0) */
    double cannon_sp_recovery;   /* SP/sec (default 1.0) */
    double cannon_distance;      /* Tiles along dir (used if !has_target_tile) */
    bool cannon_has_target_tile;
    int32_t cannon_target_r;
    int32_t cannon_target_c;
    double cannon_blast_radius;  /* Default 1.5 */
    double cannon_shot_speed;    /* Tiles/sec (default 5.0; <= 0 = instant blast) */
    bool cannon_hit_allies;      /* Damage allies in blast (default true) */
    bool cannon_hit_enemies;     /* Damage enemies in blast (default false) */
    bool cannon_enable_boarding; /* Board nearby ground enemy with weight <= 3 */

    /* SH_DEV_MOUND parameters */
    bool mound_blocks_ground;    /* Mark tile SH_OB_BLOCK for ground enemies (default true) */
} ShStageDeviceSpec;

typedef struct ShCannonFlight {
    bool active;
    int32_t dev_idx;
    double time_left;
    double target_x;
    double target_y;
    int32_t passenger_slot;
} ShCannonFlight;

typedef struct ShDeviceRuntime {
    ShStageDeviceSpec spec;
    bool spawned;
    bool destroyed;
    int32_t unit_slot;           /* Crate or turret unit slot (-1 if none) */
    double cd;                   /* Turret attack cooldown */
    double gust_acc;             /* Airflow periodic gust accumulator */
    double sp;                   /* Salt cannon SP */
    int32_t passenger_slot;      /* Salt cannon boarded enemy slot (-1 if none) */
    uint32_t shots_fired;
    uint32_t impacts;
    uint32_t gusts_fired;
    uint32_t total_pushed;
    double total_damage;
} ShDeviceRuntime;

typedef struct ShDeviceManager {
    ShDeviceRuntime devices[SH_MAX_STAGE_DEVICES];
    int32_t device_count;
    bool enable_terrains;        /* Enable sh_battle_enable_terrains on battleStart (default true) */
    bool started;
    bool has_airflow;

    /* Per-tile airflow device index (-1 = no airflow on tile) */
    int8_t flow_dev[SH_TILES];

    /* Per-unit airflow tracking */
    double ally_air_atk[SH_MAX_UNITS];
    double enemy_air_mul[SH_MAX_UNITS];
    double enemy_air_px[SH_MAX_UNITS];
    double enemy_air_py[SH_MAX_UNITS];
    bool enemy_air_has_prev[SH_MAX_UNITS];
    int32_t unit_ids[SH_MAX_UNITS];

    /* In-flight salt cannon projectiles */
    ShCannonFlight flights[SH_MAX_CANNON_FLIGHTS];

    /* Registered hook handles */
    ShBattle *battle;
    ShHookBus *bus;
    uint32_t h_battle_start;
    uint32_t h_tick;
    uint32_t h_blocked;
} ShDeviceManager;

SH_API ShAirflowRelation sh_airflow_relation(ShDir unit_dir, ShDir flow_dir);
SH_API void sh_device_spec_init(ShStageDeviceSpec *spec, ShDeviceType type, int32_t row, int32_t col, ShDir dir);
SH_API void sh_devices_init(ShDeviceManager *mgr);
SH_API int32_t sh_devices_add(ShDeviceManager *mgr, const ShStageDeviceSpec *spec);
SH_API bool sh_devices_install(ShDeviceManager *mgr, ShBattle *b, ShHookBus *bus);
SH_API void sh_devices_activate(ShDeviceManager *mgr, ShBattle *b);
SH_API void sh_devices_uninstall(ShDeviceManager *mgr);

/* =========================================================================
 * Part 2: Data-Driven Blackboard, genericKit & genericTalents (content_core.c)
 * Matches server/sim/content/generic.js
 * ========================================================================= */

#define SH_MAX_BB_ENTRIES 64

typedef struct ShBbEntry {
    const char *key;
    double value;
} ShBbEntry;

typedef struct ShBlackboard {
    ShBbEntry entries[SH_MAX_BB_ENTRIES];
    int32_t count;
} ShBlackboard;

SH_API void sh_bb_init(ShBlackboard *bb);
SH_API bool sh_bb_set(ShBlackboard *bb, const char *key, double value);
SH_API bool sh_bb_get(const ShBlackboard *bb, const char *key, double *out_val);
SH_API double sh_bb_get_or(const ShBlackboard *bb, const char *key, double fallback);
/* Plain key first, then attack@<key>, then skill@<key> (generic.js getter) */
SH_API bool sh_bb_get_stat(const ShBlackboard *bb, const char *key, double *out_val);
/* attack@<key> first, then plain key, then skill@<key> (generic.js attackGetter) */
SH_API bool sh_bb_get_attack(const ShBlackboard *bb, const char *key, double *out_val);

typedef enum ShSubProf {
    SH_SUBPROF_NONE = 0,
    SH_SUBPROF_BOOMERANG,
    SH_SUBPROF_CHAIN,
    SH_SUBPROF_CHAIN_MEDIC,
    SH_SUBPROF_MEDIC,
    SH_SUBPROF_DRONE,
    SH_SUBPROF_MYSTIC,
    SH_SUBPROF_DOLLKEEPER,
    SH_SUBPROF_MUSHA,
    SH_SUBPROF_REAPER,
    SH_SUBPROF_MERCHANT,
    SH_SUBPROF_BARD,
    SH_SUBPROF_FORTRESS,
    SH_SUBPROF_PUSHER,
    SH_SUBPROF_HOOKMASTER,
    SH_SUBPROF_COUNT
} ShSubProf;

SH_API ShSubProf sh_subprof_from_name(const char *name);
SH_API const char *sh_subprof_name(ShSubProf sp);

typedef enum ShGenericSkillKind {
    SH_GSK_AUTO = -1,
    SH_GSK_DURATION = 0,
    SH_GSK_AMMO,
    SH_GSK_CHARGES,
    SH_GSK_INSTANT,
    SH_GSK_TOGGLE,
    SH_GSK_PASSIVE
} ShGenericSkillKind;

typedef struct ShGenericSkillMeta {
    ShGenericSkillKind kind_override; /* SH_GSK_AUTO (-1) = auto-infer from meta + bb */
    ShSkillTrigger trigger;           /* Default SH_TRIG_DEFAULT */
    ShSkillSpType sp_type;            /* Default SH_SP_TIME */
    double sp_cost;                   /* Fallback if bb has no sp_cost */
    double init_sp;                   /* Fallback if bb has no init_sp */
    double duration;                  /* Fallback if bb has no duration */
    int32_t max_charges;              /* Fallback if bb has no charges */
    bool is_passive;
    bool is_ammo;
    bool is_toggle;
    bool stop_attack;                 /* Skill pauses normal attacks while active */
    bool is_pull;                     /* Displacement pulls instead of pushes */
    bool is_directional_push;         /* Directional push along facing instead of radial */
    bool push_effect;                 /* Use PUSH_TILES_EFFECT */
    int32_t dmg_type_override;        /* -1 = use bb dmg_type / base */
    int32_t elem_id;                  /* -1 = auto (SH_ELEM_BURN when elem_ratio > 0) */
    bool elem_of_damage;              /* true = elem_ratio * dealt; false = elem_ratio * atk */
    bool ally_heal;                   /* Non-medic skill heals injured ally on hit */
    bool ally_heal_all;               /* Heals all injured allies in range */
    bool ally_heal_others_only;
    bool shield_decays;               /* Shield decays linearly over duration */
    double self_heal_ratio;           /* Self heal on skill start (fraction of max_hp) */
    double self_hp_loss_ratio;        /* Self HP loss on skill start (fraction of hp) */
    double self_stun_on_end;          /* Stun self when skill ends */
    ShStatusId hit_status;            /* Optional on-hit status */
    double hit_status_dur;
    double hit_status_prob;           /* 0 or >=1 = 100% */
    ShStatusId start_status;          /* Optional start AoE status */
    double start_status_dur;
    /* Optional counter-damage while skill is active */
    bool has_counter;
    double counter_scale;
    bool counter_use_def;
    ShDmgType counter_dmg_type;
    bool counter_around;
    bool counter_ground_only;
    double counter_cd;
    /* Profession tuning overrides (0 = official default) */
    double musha_self_heal;
    double reaper_self_heal;
    double merchant_interval;
    double merchant_cost;
    double bard_aura_ratio;
    double doll_swap_dur;
    double doll_hp_mul;
    bool doll_no_attack;
    int32_t mystic_store_max;
    double funnel_init_scale;
    double funnel_delta_scale;
    double funnel_max_scale;
    int32_t chain_max_targets;
    double chain_bounce_mul;
    double medic_far_mul;
    double medic_elem_heal_ratio;
    int32_t medic_multi_count;
} ShGenericSkillMeta;

SH_API void sh_generic_meta_init(ShGenericSkillMeta *meta);

typedef struct ShGenericKit {
    ShSubProf subprof;
    ShGenericSkillKind generic_kind;
    ShBlackboard bb;
    ShGenericSkillMeta meta;
    ShSkillRuntime skill_rt;

    /* Synthesized attack/effect parameters */
    double atk_scale;
    double heal_scale;
    bool has_dmg_type;
    ShDmgType dmg_type;
    double splash_radius;
    int32_t max_targets;
    int32_t multi_hit;
    int32_t range_extend;
    bool no_attack;
    double def_ignore_flat;
    double def_ignore_pct;
    double res_ignore_flat;
    double res_ignore_pct;
    int32_t elem_id;
    double elem_ratio;
    bool has_force;
    int32_t force_level;
    bool is_pull;
    bool is_directional_push;
    bool push_effect;
    double shield_val;
    bool shield_is_ratio;
    double shield_duration;
    double dp_gain;

    /* Runtime state when installed on a unit */
    ShBattle *battle;
    ShHookBus *bus;
    int32_t unit_slot;
    bool installed;
    bool passive_applied;
    bool saved_profile_valid;
    ShAttackProfile saved_profile;
    int32_t last_stat_attacks;
    double counter_ready_at;
    double shield_decay_acc;
    double shield_decay_total;

    /* Profession runtime state */
    union {
        ShBoomerangPool boomerang;
        ShChainConfig chain;
        ShHealSpec medic;
        ShFunnelState drone;
        ShMysticState mystic;
        ShDollState doll;
        ShReaperQueue reaper;
        ShMerchantState merchant;
        ShBardState bard;
    } prof_state;
    ShFortressMode fortress_mode;

    /* Hook handles */
    uint32_t h_tick;
    uint32_t h_attack;
    uint32_t h_hit;
    uint32_t h_damaged;
    uint32_t h_fatal;
} ShGenericKit;

SH_API ShGenericSkillKind sh_generic_infer_kind(const ShBlackboard *bb, const ShGenericSkillMeta *meta);
SH_API bool sh_generic_kit_build(ShGenericKit *kit, ShSubProf subprof,
                                 const ShBlackboard *bb, const ShGenericSkillMeta *meta);
SH_API bool sh_generic_kit_install(ShGenericKit *kit, ShBattle *b, ShHookBus *bus, int32_t unit_slot);
SH_API void sh_generic_kit_uninstall(ShGenericKit *kit);

/* genericTalents: unconditional stat talents -> persistent talent buff */
SH_API bool sh_generic_talent_from_bb(const ShBlackboard *bb, int32_t talent_idx, ShBuff *out_buff);
SH_API int32_t sh_generic_talents_install(ShBattle *b, int32_t unit_slot,
                                          const ShBlackboard *talents, int32_t talent_count);

/* =========================================================================
 * Part 3: Full Zero-JS Plugin DSL Sandbox VM (content_dsl.c)
 * Exact port of server/sim/content/dsl/{validate,bounds,budget,vocab,compile}.js
 * ========================================================================= */

#define SH_DSL_VERSION            1
#define SH_DSL_DEFAULT_BUDGET     8000
#define SH_DSL_BUDGET_MAX         10000000
#define SH_DSL_TIMES_MAX          8
#define SH_DSL_VALUE_CAP          64
#define SH_DSL_MAX_THEN_DEPTH     4
#define SH_DSL_BOUND_FLOOR        64.0
#define SH_DSL_MAX_PLUGIN_ID      65
#define SH_DSL_MAX_RULES          32
#define SH_DSL_MAX_CONDS_PER_RULE 8
#define SH_DSL_MAX_ACTIONS        64
#define SH_DSL_MAX_VAL_NODES      128
#define SH_DSL_MAX_BUFF_MODS      8
#define SH_DSL_MAX_TRACKED_BUFFS  32
#define SH_DSL_MAX_LAYERS         16

/* Closed Vocabulary: 12 Triggers */
typedef enum ShDslTrigger {
    SH_DSL_TRIG_BATTLE_START = 0,
    SH_DSL_TRIG_DEPLOY,
    SH_DSL_TRIG_TICK,
    SH_DSL_TRIG_ATTACK,
    SH_DSL_TRIG_HIT,
    SH_DSL_TRIG_DAMAGED,
    SH_DSL_TRIG_HEAL,
    SH_DSL_TRIG_KILL,
    SH_DSL_TRIG_DEATH,
    SH_DSL_TRIG_SKILL_START,
    SH_DSL_TRIG_SKILL_END,
    SH_DSL_TRIG_STATUS_APPLIED,
    SH_DSL_TRIG_COUNT
} ShDslTrigger;

/* Closed Vocabulary: 6 Conditions */
typedef enum ShDslCondOp {
    SH_DSL_COND_HP_BELOW = 0,
    SH_DSL_COND_HP_ABOVE,
    SH_DSL_COND_IN_SKILL,
    SH_DSL_COND_IS_BLOCKED,
    SH_DSL_COND_CHANCE,
    SH_DSL_COND_TARGET_KIND,
    SH_DSL_COND_COUNT
} ShDslCondOp;

/* Closed Vocabulary: 12 Actions */
typedef enum ShDslActionOp {
    SH_DSL_ACT_DEAL_DAMAGE = 0,
    SH_DSL_ACT_HEAL,
    SH_DSL_ACT_ADD_BUFF,
    SH_DSL_ACT_APPLY_STATUS,
    SH_DSL_ACT_GAIN_SP,
    SH_DSL_ACT_APPLY_ELEMENT,
    SH_DSL_ACT_PUSH,
    SH_DSL_ACT_PULL,
    SH_DSL_ACT_ADD_SHIELD,
    SH_DSL_ACT_MODIFY_DMG,
    SH_DSL_ACT_SET_FLAG,
    SH_DSL_ACT_ADD_LAYER,
    SH_DSL_ACT_COUNT
} ShDslActionOp;

/* Closed Vocabulary: 8 Target Selectors */
typedef enum ShDslTargetSel {
    SH_DSL_TGT_SELF = 0,
    SH_DSL_TGT_TARGET,
    SH_DSL_TGT_SOURCE,
    SH_DSL_TGT_ALL_ENEMIES_IN_RANGE,
    SH_DSL_TGT_NEAREST_ENEMY,
    SH_DSL_TGT_LOWEST_HP_ALLY,
    SH_DSL_TGT_ALL_ALLIES_IN_RANGE,
    SH_DSL_TGT_BLOCKED_ENEMIES,
    SH_DSL_TGT_COUNT
} ShDslTargetSel;

/* Closed Vocabulary: 11 Value Ops */
typedef enum ShDslValOp {
    SH_DSL_VAL_CONST = 0,
    SH_DSL_VAL_BB,
    SH_DSL_VAL_STAT,
    SH_DSL_VAL_MUL,
    SH_DSL_VAL_ADD,
    SH_DSL_VAL_SUB,
    SH_DSL_VAL_DIV,
    SH_DSL_VAL_MIN,
    SH_DSL_VAL_MAX,
    SH_DSL_VAL_CLAMP,
    SH_DSL_VAL_STACKS,
    SH_DSL_VAL_COUNT
} ShDslValOp;

typedef enum ShDslStatId {
    SH_DSL_STAT_ATK = 0,
    SH_DSL_STAT_MAX_HP,
    SH_DSL_STAT_HP,
    SH_DSL_STAT_DEF,
    SH_DSL_STAT_RES,
    SH_DSL_STAT_ASPD,
    SH_DSL_STAT_HP_RATIO,
    SH_DSL_STAT_COUNT
} ShDslStatId;

typedef enum ShDslUnitRef {
    SH_DSL_REF_SELF = 0,
    SH_DSL_REF_TARGET,
    SH_DSL_REF_SOURCE
} ShDslUnitRef;

typedef enum ShDslBoundKind {
    SH_DSL_BOUND_NONE = 0,
    SH_DSL_BOUND_ATK_PCT,
    SH_DSL_BOUND_ATK_FLAT,
    SH_DSL_BOUND_DEF_PCT,
    SH_DSL_BOUND_DEF_FLAT,
    SH_DSL_BOUND_HP_PCT,
    SH_DSL_BOUND_HP_FLAT,
    SH_DSL_BOUND_RES_FLAT,
    SH_DSL_BOUND_ASPD,
    SH_DSL_BOUND_ATK_SCALE,
    SH_DSL_BOUND_SPLASH_RADIUS,
    SH_DSL_BOUND_MAX_TARGETS,
    SH_DSL_BOUND_AMMO,
    SH_DSL_BOUND_SP_COST,
    SH_DSL_BOUND_CHARGES,
    SH_DSL_BOUND_FORCE,
    SH_DSL_BOUND_COUNT
} ShDslBoundKind;

typedef enum ShDslErrorCode {
    SH_DSL_OK = 0,
    SH_DSL_ERR_SHAPE,
    SH_DSL_ERR_VERSION,
    SH_DSL_ERR_PLUGIN_ID,
    SH_DSL_ERR_BUDGET,
    SH_DSL_ERR_LOOP,
    SH_DSL_ERR_TRIGGER,
    SH_DSL_ERR_CONDITION,
    SH_DSL_ERR_ACTION,
    SH_DSL_ERR_TARGET,
    SH_DSL_ERR_EVERY,
    SH_DSL_ERR_NUMBER,
    SH_DSL_ERR_DIV0,
    SH_DSL_ERR_VALUE,
    SH_DSL_ERR_BOUND
} ShDslErrorCode;

typedef struct ShDslValidationResult {
    bool ok;
    ShDslErrorCode code;
    int32_t rule_idx;
    int32_t item_idx;
    char message[160];
} ShDslValidationResult;

typedef struct ShDslValNode {
    ShDslValOp op;
    double const_val;            /* SH_DSL_VAL_CONST or fallback default for SH_DSL_VAL_BB */
    const char *bb_key;          /* SH_DSL_VAL_BB */
    ShDslStatId stat_id;         /* SH_DSL_VAL_STAT */
    ShDslUnitRef unit_ref;       /* SH_DSL_VAL_STAT / SH_DSL_VAL_STACKS */
    uint32_t key_hash;           /* SH_DSL_VAL_STACKS (buff or layer key hash) */
    int16_t a;                   /* child index 0 (-1 = none) */
    int16_t b;                   /* child index 1 (-1 = none) */
    int16_t c;                   /* child index 2 for clamp (-1 = none) */
} ShDslValNode;

typedef struct ShDslCond {
    ShDslCondOp op;
    ShDslUnitRef subject;        /* SELF or TARGET for hpBelow/hpAbove/isBlocked */
    int16_t val_idx;             /* Expression index for hpBelow/hpAbove/chance (-1 = none) */
    ShUnitKind expected_kind;    /* SH_DSL_COND_TARGET_KIND */
    bool negate;
} ShDslCond;

typedef struct ShDslBuffModSpec {
    bool is_mul;                 /* false = ShAddMod, true = ShMulMod */
    int32_t mod_id;              /* ShAddMod or ShMulMod */
    int16_t val_idx;             /* Value node index */
} ShDslBuffModSpec;

typedef struct ShDslAction {
    ShDslActionOp op;
    ShDslTargetSel target;
    double target_radius;        /* Optional radius cap for nearestEnemy */

    int16_t amount_val;          /* Value node index for damage/heal/sp/elem/force/shield/modifyDmg/layers */
    int16_t duration_val;        /* Value node index for buff/status/shield/setFlag duration (-1 = default) */
    int16_t extra_val;           /* Value node index for status value / min_remain (-1 = none) */

    /* Damage options */
    ShDmgType dmg_type;
    int32_t times;               /* 1..SH_DSL_TIMES_MAX (0 defaults to 1) */
    bool lose_hp;                /* Call sh_deal_hp_lose instead of sh_deal_damage */
    bool modify_is_mul;          /* SH_DSL_ACT_MODIFY_DMG: true = multiply ctx->mul, false = add to ctx->amount */

    /* Buff / Shield / Status / Element / Push / Flag / Layer options */
    uint32_t key_hash;           /* Buff / shield / layer key hash */
    bool persist;
    int32_t max_stacks;          /* Default 1; >1 enables stacking */
    ShRefreshMode refresh;
    ShStatusId status_id;
    ShElemId elem_id;
    bool push_directional;
    bool push_effect;
    uint64_t flag_bits;          /* SH_DSL_ACT_SET_FLAG */
    bool flag_clear;             /* false = set flag via buff, true = remove flag buff */
    int32_t mod_count;
    ShDslBuffModSpec mods[SH_DSL_MAX_BUFF_MODS];

    /* Optional follow-up actions (sequencing, max depth SH_DSL_MAX_THEN_DEPTH = 4) */
    int16_t then_start;          /* Index into program.actions[] (-1 = none) */
    int16_t then_count;
} ShDslAction;

typedef struct ShDslRule {
    ShDslTrigger trigger;
    double cooldown;             /* Seconds between fires (0 = none) */
    double interval;             /* For SH_DSL_TRIG_TICK: periodic interval >= SH_TICK (0 = every tick) */
    bool once;

    int32_t cond_count;
    ShDslCond conds[SH_DSL_MAX_CONDS_PER_RULE];

    int16_t action_start;        /* First action index in program.actions[] */
    int16_t action_count;        /* Number of top-level actions for this rule */
} ShDslRule;

typedef struct ShDslProgram {
    int32_t dsl_version;         /* Must be SH_DSL_VERSION (1) */
    char plugin_id[SH_DSL_MAX_PLUGIN_ID];
    int32_t budget;              /* 0 = SH_DSL_DEFAULT_BUDGET (8000), else 1..SH_DSL_BUDGET_MAX */

    int32_t rule_count;
    ShDslRule rules[SH_DSL_MAX_RULES];

    int32_t action_count;
    ShDslAction actions[SH_DSL_MAX_ACTIONS];

    int32_t val_count;
    ShDslValNode vals[SH_DSL_MAX_VAL_NODES];
} ShDslProgram;

typedef struct ShDslCompiled {
    bool valid;
    ShDslProgram program;
    ShBlackboard bb;
} ShDslCompiled;

typedef struct ShDslLayerEntry {
    uint32_t key_hash;
    int32_t count;
} ShDslLayerEntry;

typedef struct ShDslRuleState {
    int32_t deploy_seq;
    double last_fire_at;
    double tick_acc;
    bool fired_once;
} ShDslRuleState;

typedef struct ShDslRuntime {
    const ShDslCompiled *compiled;
    ShDslCompiled owned_compiled;
    bool owns_compiled;

    ShBattle *battle;
    ShHookBus *bus;
    int32_t unit_slot;
    ShSkillRuntime *skill_rt;    /* Optional attached ShSkillRuntime for inSkill / gainSp */

    /* Per-plugin execution budget */
    int32_t budget_limit;
    int32_t budget_used;
    bool budget_disabled;

    /* Diagnostics & safety counters */
    uint32_t actions_executed;
    uint32_t evals_executed;
    uint32_t reentrancy_blocked;
    uint32_t rules_fired;

    /* Per-rule cooldown/interval latches */
    ShDslRuleState rule_state[SH_DSL_MAX_RULES];

    /* Buff keys applied by this plugin (stripped on budget cutoff) */
    uint32_t tracked_buff_keys[SH_DSL_MAX_TRACKED_BUFFS];
    int32_t tracked_buff_count;

    /* Plugin layers */
    ShDslLayerEntry layers[SH_DSL_MAX_LAYERS];
    int32_t layer_count;

    /* Registered hook handles (one per trigger installed on bus) */
    uint32_t hook_handles[SH_DSL_TRIG_COUNT];
    bool installed;
} ShDslRuntime;

/* Closed vocabulary name lookup helpers */
SH_API int32_t sh_dsl_trigger_from_name(const char *name);
SH_API const char *sh_dsl_trigger_name(ShDslTrigger trig);
SH_API int32_t sh_dsl_cond_from_name(const char *name);
SH_API const char *sh_dsl_cond_name(ShDslCondOp cond);
SH_API int32_t sh_dsl_action_from_name(const char *name);
SH_API const char *sh_dsl_action_name(ShDslActionOp act);
SH_API int32_t sh_dsl_target_from_name(const char *name);
SH_API const char *sh_dsl_target_name(ShDslTargetSel tgt);
SH_API int32_t sh_dsl_val_op_from_name(const char *name);
SH_API const char *sh_dsl_val_op_name(ShDslValOp op);
SH_API const char *sh_dsl_error_code_name(ShDslErrorCode code);

/* Bounds clamping (bounds.js) */
SH_API double sh_dsl_bound_cap(ShDslBoundKind kind);
SH_API double sh_dsl_clamp_bound(ShDslBoundKind kind, double value);

/* Program construction helpers */
SH_API void sh_dsl_program_init(ShDslProgram *prog, const char *plugin_id);
SH_API int16_t sh_dsl_val_const(ShDslProgram *prog, double v);
SH_API int16_t sh_dsl_val_bb(ShDslProgram *prog, const char *key, double fallback);
SH_API int16_t sh_dsl_val_stat(ShDslProgram *prog, ShDslStatId stat_id, ShDslUnitRef ref);
SH_API int16_t sh_dsl_val_binop(ShDslProgram *prog, ShDslValOp op, int16_t a, int16_t b);
SH_API int16_t sh_dsl_val_clamp(ShDslProgram *prog, int16_t v, int16_t lo, int16_t hi);
SH_API int16_t sh_dsl_val_stacks(ShDslProgram *prog, uint32_t key_hash, ShDslUnitRef ref);
SH_API int16_t sh_dsl_add_action(ShDslProgram *prog, const ShDslAction *act);
SH_API int32_t sh_dsl_add_rule(ShDslProgram *prog, const ShDslRule *rule);

/* Validation, compilation, installation, evaluation & budget queries */
SH_API bool sh_dsl_validate(const ShDslProgram *prog, bool check_bounds, ShDslValidationResult *out);
SH_API bool sh_dsl_compile(const ShDslProgram *src, const ShBlackboard *bb,
                           ShDslCompiled *out, ShDslValidationResult *out_err);
SH_API bool sh_dsl_install(ShDslRuntime *rt, const ShDslCompiled *compiled,
                           ShBattle *b, ShHookBus *bus, int32_t unit_slot,
                           ShSkillRuntime *opt_skill_rt);
SH_API bool sh_dsl_install_program(ShDslRuntime *rt, const ShDslProgram *prog,
                                   const ShBlackboard *bb, ShBattle *b, ShHookBus *bus,
                                   int32_t unit_slot, ShSkillRuntime *opt_skill_rt,
                                   ShDslValidationResult *out_err);
SH_API void sh_dsl_uninstall(ShDslRuntime *rt);

SH_API double sh_dsl_eval_value(ShDslRuntime *rt, int16_t val_idx,
                                int32_t target_slot, int32_t source_slot);
SH_API int32_t sh_dsl_budget_used(const ShDslRuntime *rt);
SH_API int32_t sh_dsl_budget_remaining(const ShDslRuntime *rt);
SH_API bool sh_dsl_budget_disabled(const ShDslRuntime *rt);
SH_API int32_t sh_dsl_get_layers(const ShDslRuntime *rt, uint32_t key_hash);

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_CONTENT_H */
