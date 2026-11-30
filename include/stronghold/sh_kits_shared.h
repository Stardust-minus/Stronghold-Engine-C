#ifndef STRONGHOLD_SH_KITS_SHARED_H
#define STRONGHOLD_SH_KITS_SHARED_H

#include "sh_kits.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Stronghold Engine C23 — Shared Operator Kit Runtime
 *
 * Pure-C23 zero-per-tick-malloc runtime mirroring the shared operator kit
 * helper layers (tier1..tier6, borrow, injury, lord, summoner, version,
 * traitMods, and extensible operator kit registry).
 *
 * Designed so modular operator kit shard files (e.g. kits_6star_a.c, ...)
 * translate cleanly 1:1 onto this API without touching core simulation
 * internals or performing heap allocations during battle ticks.
 * ========================================================================= */

/* =========================================================================
 * Capacities & Constants
 * ========================================================================= */

#define SH_OPKIT_FLOAT_SLOTS      16
#define SH_OPKIT_INT_SLOTS        16
#define SH_OPKIT_MAX_LINKED       8
#define SH_OPKIT_MAX_TALENTS      4
#define SH_OPKIT_MAX_HOOKS        16
#define SH_OPKIT_MAX_AURAS        64
#define SH_OPKIT_MAX_ZONES        32
#define SH_OPKIT_MAX_TRAIT_MODS   64
#define SH_OPKIT_MAX_DECKS        32
#define SH_OPKIT_MAX_FEAR_TRACK   64
#define SH_OPKIT_MAX_ONCE_KEYS    64
#define SH_OPKIT_MAX_BSTATE_KV    64
#define SH_OPKIT_MAX_FUNNEL_SLOTS 8
#define SH_OPKIT_ID_MAX           48
#define SH_OPKIT_REG_CAP          1024 /* Power-of-2 FNV-1a open-addressed table */
#define SH_OPKIT_REG_MAX_BUCKETS  (SH_OPKIT_REG_CAP)

#define SH_KIT_RING1_RADIUS       1.5  /* Chebyshev ring 1 (8 neighbours) */
#define SH_KIT_AURA_INTERVAL      0.25 /* Standard aura refresh period (s) */
#define SH_KIT_AURA_DURATION      0.50 /* Standard aura buff lifetime (s) */
#define SH_KIT_DECK_RETRY         0.25 /* Summoner deck redeploy retry (s) */
#define SH_KIT_HALF_HP            0.50
#define SH_KIT_PROTECT_TICK_HOLD  (1.5 * SH_TICK)

/* Extended status sentinel for sh_kit_apply_status (maps to SH_FLAG_UNTARGETABLE) */
#define SH_STATUS_KIT_UNTARGETABLE ((ShStatusId)SH_STATUS_COUNT)

/* Standard per-unit ShOpKitState.flags bit definitions */
#define SH_KIT_ST_FLAG_ACTIVE        (UINT32_C(1) << 0)
#define SH_KIT_ST_FLAG_TRIGGERED     (UINT32_C(1) << 1)
#define SH_KIT_ST_FLAG_OVERDRIVE     (UINT32_C(1) << 2)
#define SH_KIT_ST_FLAG_STEALTH       (UINT32_C(1) << 3)
#define SH_KIT_ST_FLAG_TOGGLED       (UINT32_C(1) << 4)
#define SH_KIT_ST_FLAG_NO_INSPIRE    (UINT32_C(1) << 5)
#define SH_KIT_ST_FLAG_CHARGED       (UINT32_C(1) << 6)
#define SH_KIT_ST_FLAG_FIRST_RETREAT (UINT32_C(1) << 7)
#define SH_KIT_ST_FLAG_FORM_ALT      (UINT32_C(1) << 8)
#define SH_KIT_ST_FLAG_LEADER_TAG0   (UINT32_C(1) << 9)
#define SH_KIT_ST_FLAG_LEADER_TAG1   (UINT32_C(1) << 10)
#define SH_KIT_ST_FLAG_USER_BASE     (UINT32_C(1) << 16)

/* Standard relative offset grids (flattened [dr, dc] pairs) */
SH_API extern const int32_t SH_KIT_GRID_AROUND8[16]; /* 8 neighbours */
SH_API extern const int32_t SH_KIT_GRID_NINE[18];    /* self + 8 neighbours */
SH_API extern const int32_t SH_KIT_GRID_X5[10];      /* self + 4 cardinal neighbours */
SH_API extern const int32_t SH_KIT_GRID_N4[8];       /* 4 cardinal neighbours */

/* Forward declarations */
typedef struct ShKitRuntime ShKitRuntime;
typedef struct ShOpKitState ShOpKitState;
typedef struct ShOpKitCtx ShOpKitCtx;
typedef struct ShOpKitRegistry ShOpKitRegistry;

/* =========================================================================
 * Part 1: Per-Unit Zero-Malloc Kit State & Auxiliary Pools
 * ========================================================================= */

typedef struct ShKitFunnelSlot {
    int32_t target_id;
    double scale;
    double last_time;
} ShKitFunnelSlot;

typedef struct ShKitDpGen {
    bool active;
    double acc;
    double interval;
    int32_t got;
    int32_t packets;
    double per_packet;
} ShKitDpGen;

typedef struct ShKitBattleKV {
    uint32_t key_hash;
    double value;
    int32_t i_value;
} ShKitBattleKV;

typedef void (*ShKitOverdriveFn)(ShSkillRuntime *rt, ShBattle *b, ShUnit *u, void *user_data);

/* Compact per-unit state indexed directly by unit slot inside ShKitRuntime.states[SH_MAX_UNITS] */
struct ShOpKitState {
    bool active;
    bool using_generic;
    int32_t unit_slot;
    int32_t unit_id;
    int32_t deploy_seq;
    int16_t ally_data_idx; /* index into ShKitRuntime.ally_data[], or -1 */

    /* General-purpose per-unit scratch registers */
    double f[SH_OPKIT_FLOAT_SLOTS];
    int32_t i[SH_OPKIT_INT_SLOTS];
    uint32_t flags;

    /* Linked summons, drones, mines, clones (unit slots) */
    int32_t linked_units[SH_OPKIT_MAX_LINKED];
    int32_t linked_count;

    /* Module & Skill loadout selector */
    int32_t skill_idx;
    const char *module_id;
    int32_t module_stage;
    int32_t potential;
    bool golden;

    /* Safe string backing buffers */
    char char_id[SH_OPKIT_ID_MAX];
    char chess_id[SH_OPKIT_ID_MAX];
    char skill_id[SH_OPKIT_ID_MAX];
    char default_skill_id[SH_OPKIT_ID_MAX];
    char module_id_buf[SH_OPKIT_ID_MAX];
    ShSubProf subprof;
};

/* Ally-only owned storage (fixed pool of SH_MAX_ALLIES inside ShKitRuntime, zero malloc) */
typedef struct ShAllyKitData {
    bool in_use;
    int32_t unit_slot;

    ShBlackboard skill_bb;
    ShBlackboard trait_bb;
    ShBlackboard module_bb;
    ShBlackboard talent_bb[SH_OPKIT_MAX_TALENTS];
    int32_t talent_bb_count;

    bool has_skill_rt;
    ShSkillRuntime skill_rt;
    bool overdrive_enabled;
    bool overdrive_fired;
    ShKitOverdriveFn on_overdrive;
    void *overdrive_user_data;

    bool has_generic_kit;
    ShGenericKit generic_kit;

    /* Gradual DP generator (beginDp / tickDp / endDp) */
    ShKitDpGen dp_gen;

    /* Per-target funnel ramp map (tier3 funnelMap) */
    ShKitFunnelSlot funnel_map[SH_OPKIT_MAX_FUNNEL_SLOTS];
    int32_t funnel_count;

    /* Attack/kill edge trackers for automatic skill & trait integration */
    int32_t last_stat_attacks;
    int32_t last_stat_kills;
    bool was_alive;

    /* Hook handles owned by this kit for deterministic teardown */
    uint32_t hook_handles[SH_OPKIT_MAX_HOOKS];
    int32_t hook_count;
} ShAllyKitData;

/* =========================================================================
 * Part 2: Buff Specification, Auras & Lingering Zones
 * ========================================================================= */

typedef struct ShKitBuffSpec {
    double atk_flat;
    double atk_pct;
    double atk_final;
    double def_flat;
    double def_pct;
    double hp_flat;
    double hp_pct;
    double res_flat;
    double aspd;
    double bat_pct;
    double block_cnt;
    double range_extend;
    double arts_attack_addition;
    double def_ignore_flat;
    double def_ignore_pct;
    double res_ignore_flat;
    double res_ignore_pct;
    double dodge_phys;
    double dodge_arts;
    double sp_recovery_flat;
    double max_targets;
    double taunt;
    double hp_regen;
    double hp_regen_ratio;
    double sp_cost_flat;
    double move_flat;
    double mass_flat;
    double block_radius_scale;

    /* Multiplicative modifiers (0.0 means "unused / 1.0"; pass negative or explicit mask if 0x desired) */
    double atk_mul;
    double def_mul;
    double hp_mul;
    double res_mul;
    double move_mul;
    double dmg_dealt_mul;
    double dmg_taken_mul;
    double phys_taken_mul;
    double arts_taken_mul;
    double true_taken_mul;
    double elem_taken_mul;
    double elemental_taken_mul;
    double healing_dealt_mul;
    double healing_taken_mul;
    double sp_recovery_mul;
    double redeploy_mul;
    double atk_scale_mul;
    double phys_dealt_mul;
    double arts_dealt_mul;
    double cost_mul;

    /* Flags, shields, reduction, stacking & lifetime options */
    uint64_t flags;
    double duration;       /* <= 0 or NaN treated as INFINITY for sh_kit_add_buff */
    double shield;
    int32_t shield_hits;
    uint8_t shield_type_mask;
    double damage_reduction;
    uint32_t reduction_group;
    double value;          /* strength for strongest-wins comparison */
    int32_t stacks;
    int32_t max_stacks;
    ShRefreshMode refresh;
    bool persist;
    bool keep_empty_shield;
    bool visible;
    bool zero_move_mul;    /* explicitly set move_mul = 0.0 */
} ShKitBuffSpec;

typedef enum ShKitAuraArea {
    SH_AURA_AREA_RANGE = 0, /* source unit's current range tiles */
    SH_AURA_AREA_RADIUS,    /* Euclidean radius around source */
    SH_AURA_AREA_GLOBAL,    /* all matching units of target side */
    SH_AURA_AREA_CUSTOM     /* custom relative offsets rotated by source->dir */
} ShKitAuraArea;

typedef bool (*ShKitUnitFilterFn)(const ShBattle *b, const ShUnit *src, const ShUnit *target, void *user_ctx);
typedef bool (*ShKitAuraModsFn)(const ShBattle *b, const ShUnit *src, const ShUnit *target,
                                ShKitBuffSpec *out_spec, void *user_ctx);

typedef struct ShKitAuraCfg {
    const char *key;             /* buff key string */
    ShSide target_side;          /* SH_SIDE_ALLY or SH_SIDE_ENEMY */
    ShKitAuraArea area;
    double radius;               /* used for SH_AURA_AREA_RADIUS */
    const int32_t *rel_offsets;  /* flattened [dr,dc] for SH_AURA_AREA_CUSTOM */
    int32_t rel_count;
    double interval;             /* refresh interval (default SH_KIT_AURA_INTERVAL) */
    double buff_duration;        /* default max(interval * 2, 0.1) + 0.05 */
    bool include_self;           /* for ally auras */
    bool ops_only;               /* skip tokens/devices on ally side */
    bool only_while_skill;       /* active only while source's skill is active */
    bool strongest_only;         /* non-stacking: keep highest spec.value across sources */
    bool reveal_stealth;         /* reveal stealthed enemies covered by aura */
    ShKitBuffSpec spec;          /* static buff spec (used if mods_fn == NULL) */
    ShKitUnitFilterFn filter_fn; /* optional predicate */
    ShKitAuraModsFn mods_fn;     /* optional dynamic per-target buff spec builder */
    void *user_ctx;
} ShKitAuraCfg;

typedef struct ShKitAura {
    bool active;
    int32_t src_slot;
    int32_t src_id;
    uint32_t key_hash;
    ShSide target_side;
    ShKitAuraArea area;
    double radius;
    int32_t rel_offsets[SH_MAX_RANGE_CELLS * 2];
    int32_t rel_count;
    double interval;
    double buff_duration;
    double acc;
    bool include_self;
    bool ops_only;
    bool only_while_skill;
    bool strongest_only;
    bool reveal_stealth;
    ShKitBuffSpec spec;
    ShKitUnitFilterFn filter_fn;
    ShKitAuraModsFn mods_fn;
    void *user_ctx;
    /* Bitset of unit slots currently holding this aura's buff for instant exit cleanup */
    uint64_t covered_bits[(SH_MAX_UNITS + 63) / 64];
} ShKitAura;

typedef void (*ShKitZonePulseFn)(ShBattle *b, int32_t caster_slot, double x, double y,
                                 double radius, int32_t pulse_idx, void *user_ctx);
typedef void (*ShKitZoneEndFn)(ShBattle *b, int32_t caster_slot, double x, double y,
                               double radius, void *user_ctx);

typedef struct ShKitZoneCfg {
    double x;
    double y;
    double radius;
    double duration;
    double interval; /* default 1.0 */
    bool stop_on_caster_death;
    ShKitZonePulseFn on_pulse;
    ShKitZoneEndFn on_end;
    void *user_ctx;
} ShKitZoneCfg;

typedef struct ShKitZone {
    bool active;
    int32_t caster_slot;
    int32_t caster_id;
    double x;
    double y;
    double radius;
    double interval;
    double acc;
    int32_t pulses_done;
    int32_t pulses_total;
    bool stop_on_caster_death;
    ShKitZonePulseFn on_pulse;
    ShKitZoneEndFn on_end;
    void *user_ctx;
} ShKitZone;

/* =========================================================================
 * Part 3: Damage, Targeting, Elemental, TraitMod & SummonDeck Types
 * ========================================================================= */

typedef struct ShKitDmgOpts {
    ShDmgType dmg_type;
    double atk_scale;          /* if > 0 and flat_amount <= 0: amount = src->s.atk * atk_scale */
    double flat_amount;        /* explicit amount (overrides atk_scale if > 0) */
    double mul;                /* additional multiplier (default 1.0) */
    double def_ignore_flat;
    double def_ignore_pct;
    double res_ignore_flat;
    double res_ignore_pct;
    double crit_chance;        /* 0..1 deterministic RNG crit roll */
    double crit_mul;           /* default 1.0 if <= 0 */
    bool bypass_dodge;         /* ignore target phys/arts dodge */
    bool ignore_select;        /* ignore liftoff/selection guard */
    bool is_attack;
    bool is_skill;
    bool is_talent;
    bool is_dot;
    bool is_splash;
    bool is_chain;
    bool lose_hp;              /* bypass shields/mitigation via sh_deal_hp_lose */
    bool emit_hooks;           /* emit hook bus events if battle->hooks != NULL */
    int32_t elem_id;           /* -1 = none, else ShElemId */
    double elem_amount;        /* fixed elemental injury rider */
    double elem_ratio_of_dealt;/* elemental injury = dealt * ratio */
} ShKitDmgOpts;

typedef enum ShKitSortMode {
    SH_SORT_NEAREST_GOAL = 0,  /* standard TD: blocked by src -> taunt -> shortest remaining path */
    SH_SORT_HIGHEST_ATK,
    SH_SORT_HIGHEST_HP,
    SH_SORT_LOWEST_HP,
    SH_SORT_LOWEST_HP_RATIO,
    SH_SORT_HIGHEST_DEF,
    SH_SORT_LOWEST_DEF,
    SH_SORT_HIGHEST_WEIGHT,
    SH_SORT_FLYING_FIRST,
    SH_SORT_UNBLOCKED_FIRST,
    SH_SORT_BLOCKED_FIRST,
    SH_SORT_ELITE_FIRST,
    SH_SORT_NEAREST_SRC,
    SH_SORT_FARTHEST_SRC
} ShKitSortMode;

typedef enum ShKitInspireStat {
    SH_INSPIRE_ATK = 0,
    SH_INSPIRE_DEF = 1,
    SH_INSPIRE_HP  = 2
} ShKitInspireStat;

/* Trait Modifier Engine (traitMods.js + full operator trait modifier catalog) */
typedef enum ShTraitRuleReason {
    SH_TRAIT_REASON_NONE = 0,
    SH_TRAIT_REASON_OK,
    SH_TRAIT_REASON_KIT_OWNED,
    SH_TRAIT_REASON_MODE_SPECIFIC,
    SH_TRAIT_REASON_UNKNOWN,
    SH_TRAIT_REASON_NO_TEXT
} ShTraitRuleReason;

typedef enum ShTraitCondKind {
    SH_TRAIT_COND_NONE = 0,
    SH_TRAIT_COND_CROWD_IN_RANGE /* >= min_count targetable enemies in unit range (REA-Y) */
} ShTraitCondKind;

typedef struct ShTraitAspdRule {
    double value;
    ShTraitCondKind cond;
    int32_t min_count;
    ShTraitRuleReason reason;
} ShTraitAspdRule;

typedef enum ShTraitModKind {
    SH_TRAIT_MOD_NONE = 0,
    SH_TRAIT_MOD_CROWD_ASPD,        /* +aspd while >= min_count enemies in range (REA-Y) */
    SH_TRAIT_MOD_GROUND_ASPD,       /* +aspd while >= min_count ground enemies in range (MAR-Y) */
    SH_TRAIT_MOD_UNBLOCKED_ASPD,    /* +aspd while blocking 0 enemies (AFT-X / FOR-Y) */
    SH_TRAIT_MOD_HIGH_HP_ASPD,      /* +aspd while hp_ratio > threshold (FGT-Y) */
    SH_TRAIT_MOD_MULTI_SHOT,        /* extra hits per attack (extra_hits, scale) */
    SH_TRAIT_MOD_SPLASH,            /* splash AoE on hit (radius, scale, can_hit_fly) */
    SH_TRAIT_MOD_REBOUND,           /* chain bounce on hit (max_targets, bounce_mul, radius, sluggish_dur) */
    SH_TRAIT_MOD_HEAL_ON_HIT,       /* heal self or lowest-HP ally on hit (flat or ratio of dealt) */
    SH_TRAIT_MOD_DP_ON_KILL,        /* +dp_amount on kill */
    SH_TRAIT_MOD_RANGE_EXPAND,      /* permanent range_extend or custom range grid (SPC-X / RIN-X) */
    SH_TRAIT_MOD_TRUE_DMG_ON_BLOCK, /* bonus true damage vs enemies blocked by unit (atk_scale) */
    SH_TRAIT_MOD_BURST_DMG_UP,      /* damage * mul vs enemies in element burst (PRI-X) */
    SH_TRAIT_MOD_BURST_SP_UP,       /* +sp/s while an enemy in range is in element burst (PRI-Y) */
    SH_TRAIT_MOD_LOW_HP_HEAL_UP,    /* heal * scale when ally HP ratio < (or <=) threshold (PHY-X / GUA-X) */
    SH_TRAIT_MOD_LORD_ARTS_RIDER,   /* bonus arts hit = atk * scale on damage (LOR-X, recursion-safe) */
    SH_TRAIT_MOD_RANGE_SLOW,        /* continuous slow aura on enemies in range */
    SH_TRAIT_MOD_BLOCK_FRAGILE,     /* continuous fragile/arts_fragile on blocked enemies (AFT-Y) */
    SH_TRAIT_MOD_COUNT
} ShTraitModKind;

typedef struct ShTraitModSpec {
    ShTraitModKind kind;
    double value;          /* primary value (aspd, atk_scale, dp, mul, slow, fragile, etc.) */
    double secondary;      /* secondary value (threshold, bounce_mul, radius, duration) */
    double tertiary;       /* tertiary value (sluggish_dur, heal_flat) */
    int32_t count;         /* min_count / extra_hits / max_targets / range_extend */
    ShStatusId status_id;  /* for BLOCK_FRAGILE (default SH_STATUS_ARTS_FRAGILE) */
    ShDmgType dmg_type;    /* for SPLASH / REBOUND */
    bool flag_a;           /* e.g. at_or_below for LOW_HP_HEAL_UP, can_hit_fly for SPLASH, self_only for HEAL_ON_HIT */
    const int32_t *custom_range_rc;
    int32_t custom_range_count;
} ShTraitModSpec;

typedef struct ShTraitModInst {
    bool active;
    int32_t unit_slot;
    int32_t unit_id;
    uint32_t buff_key_hash;
    ShTraitModSpec spec;
    double acc;
    bool in_rider; /* anti-recursion guard for LORD_ARTS_RIDER */
} ShTraitModInst;

/* Summoner Deck (summoner.js: holding, charge on deploy, recall, maxDeployed) */
typedef struct ShSummonDeck {
    bool active;
    int32_t owner_slot;
    int32_t owner_id;
    char token_id[SH_OPKIT_ID_MAX];
    int32_t held;
    int32_t cap;
    int32_t charge;
    int32_t max_deployed;
    double retry_acc;
} ShSummonDeck;

/* Tracked Fear / Attract runtime entry (connects sh_kit_apply_fear/attract to sh_fear_step/sh_attract_step) */
typedef struct ShKitFearEntry {
    bool active;
    int32_t unit_slot;
    int32_t unit_id;
    ShFearState fs;
} ShKitFearEntry;

/* =========================================================================
 * Part 4: Extensible Operator Kit Registry & Master Runtime
 * ========================================================================= */

struct ShOpKitCtx {
    ShKitRuntime *rt;
    ShOpKitState *st;
    ShBattle *b;
    ShUnit *u;
    ShHookBus *bus;
    ShTokenManager *tokens;
    const ShBlackboard *skill_bb;
    const ShBlackboard *trait_bb;
    const ShBlackboard *module_bb;
    const ShBlackboard *talent_bb[SH_OPKIT_MAX_TALENTS];
    int32_t talent_bb_count;
    ShSubProf subprof;
    int32_t skill_idx;
    const char *skill_id;
    const char *module_id;
    int32_t module_stage;
    int32_t potential;
    bool golden;
};

typedef bool (*ShOpKitFn)(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx);

typedef struct ShOpKitEntry {
    const char *char_id;
    const char *chess_id;         /* optional tier chess_id (e.g. "chess_char_6_11" or "_a") */
    int32_t tier;                 /* 1..6, or 0 for DIY/stand-in/version */
    ShOpKitFn fn;
    const char *default_skill_id; /* optional */
} ShOpKitEntry;

typedef struct ShOpKitRegSlot {
    bool occupied;
    uint32_t hash;
    char key[SH_OPKIT_ID_MAX];
    ShOpKitEntry entry;
} ShOpKitRegSlot;

struct ShOpKitRegistry {
    ShOpKitRegSlot char_slots[SH_OPKIT_REG_CAP];
    ShOpKitRegSlot chess_slots[SH_OPKIT_REG_CAP];
    int32_t count;
};

struct ShKitRuntime {
    ShBattle *battle;
    ShHookBus *bus;
    const ShOpKitRegistry *registry;
    bool installed;

    /* Per-unit fixed state pool indexed directly by unit slot */
    ShOpKitState states[SH_MAX_UNITS];
    /* Ally-only owned data pool (zero per-tick malloc) */
    ShAllyKitData ally_data[SH_MAX_ALLIES];

    /* Subsystems */
    ShTokenManager tokens;
    ShKitAura auras[SH_OPKIT_MAX_AURAS];
    int32_t aura_count;
    ShKitZone zones[SH_OPKIT_MAX_ZONES];
    int32_t zone_count;
    ShTraitModInst trait_mods[SH_OPKIT_MAX_TRAIT_MODS];
    int32_t trait_mod_count;
    ShSummonDeck decks[SH_OPKIT_MAX_DECKS];
    int32_t deck_count;
    ShKitFearEntry fears[SH_OPKIT_MAX_FEAR_TRACK];
    int32_t fear_count;

    /* Battle-wide once() & bstate() stores */
    uint32_t once_keys[SH_OPKIT_MAX_ONCE_KEYS];
    int32_t once_count;
    ShKitBattleKV bstate[SH_OPKIT_MAX_BSTATE_KV];
    int32_t bstate_count;

    /* Runtime hook handles on bus */
    uint32_t h_battle_start;
    uint32_t h_tick;
    uint32_t h_deploy;
    uint32_t h_death;
    uint32_t h_hit;
    uint32_t h_damaged;
    uint32_t h_heal;
    uint32_t h_kill;
    uint32_t h_skill_start;
    uint32_t h_skill_end;
    uint32_t h_dmg_calc;
};

/* =========================================================================
 * Section A: Runtime Lifecycle, State Access & Blackboard Lookup
 * ========================================================================= */

SH_API ShKitRuntime *sh_kit_runtime_create(void);
SH_API void sh_kit_runtime_destroy(ShKitRuntime *rt);
SH_API void sh_kit_runtime_init(ShKitRuntime *rt);
SH_API void sh_kit_runtime_reset(ShKitRuntime *rt);
SH_API bool sh_kit_runtime_install(ShKitRuntime *rt, ShBattle *b, ShHookBus *bus,
                                   const ShOpKitRegistry *opt_registry);
SH_API void sh_kit_runtime_uninstall(ShKitRuntime *rt);
SH_API ShKitRuntime *sh_kit_runtime_for_battle(const ShBattle *b);
SH_API ShKitRuntime *sh_kit_runtime_for_unit(const ShUnit *u);

/* Per-shard battle cleanup hook invoked on runtime install & uninstall to prevent cross-battle state leaks */
typedef void (*ShKitBattleResetFn)(const ShBattle *b, const ShKitRuntime *rt);
SH_API void sh_kit_register_reset_cb(ShKitBattleResetFn fn);

SH_API ShOpKitState *sh_kit_state(ShKitRuntime *rt, int32_t unit_slot);
SH_API ShOpKitState *sh_kit_state_unit(const ShUnit *u);
SH_API ShAllyKitData *sh_kit_ally_data(ShKitRuntime *rt, int32_t unit_slot);

/* Blackboard lookups (exact key -> attack@key -> skill@key -> suffix .key / ]key) */
SH_API double sh_kit_bb_lookup(const ShBlackboard *bb, const char *key, double fallback);
SH_API double sh_kit_bb(const ShUnit *u, const char *key, double fallback);
SH_API double sh_kit_talent_bb(const ShUnit *u, int32_t talent_idx, const char *key, double fallback);
SH_API double sh_kit_trait_bb(const ShUnit *u, const char *key, double fallback);
SH_API double sh_kit_module_bb(const ShUnit *u, const char *key, double fallback);

SH_API bool sh_kit_set_loadout(ShKitRuntime *rt, int32_t unit_slot,
                               const char *char_id, const char *chess_id,
                               int32_t skill_idx, const char *skill_id,
                               const char *default_skill_id,
                               const char *module_id, int32_t module_stage,
                               int32_t potential, bool golden);
SH_API bool sh_kit_set_blackboards(ShKitRuntime *rt, int32_t unit_slot,
                                   const ShBlackboard *skill_bb,
                                   const ShBlackboard *trait_bb,
                                   const ShBlackboard *module_bb,
                                   const ShBlackboard *talent_bbs,
                                   int32_t talent_count);

/* Shared utility predicates & math helpers (tier1..tier6, version) */
SH_API bool sh_kit_on_default_skill(const ShUnit *u);
SH_API bool sh_kit_is_selected_skill(const ShUnit *u, const char *skill_id);
SH_API bool sh_kit_unit_up(const ShUnit *u);
SH_API bool sh_kit_is_elite_or_boss(const ShBattle *b, const ShUnit *e);
SH_API int32_t sh_kit_cheb_dist(const ShUnit *a, const ShUnit *b);
SH_API double sh_kit_euclid_dist(const ShUnit *a, const ShUnit *b);
SH_API double sh_kit_bat_mod(double delta_sec, double base_bat, bool is_mul_short);
SH_API double sh_kit_resist_value(double one_minus_status_res);
SH_API double sh_kit_elem_load(const ShUnit *u);
SH_API int32_t sh_kit_highland_near(const ShBattle *b, const ShUnit *u);
SH_API int32_t sh_kit_front_ally(const ShBattle *b, const ShUnit *u);
SH_API bool sh_kit_field_has_deep_water(const ShBattle *b);
SH_API bool sh_kit_unit_lonely(const ShBattle *b, const ShUnit *u, bool include_diag);
SH_API bool sh_kit_is_leader(const ShBattle *b, const ShKitRuntime *rt, const ShUnit *u, uint32_t tag_flag);
SH_API bool sh_kit_once(ShKitRuntime *rt, const char *key);
SH_API double sh_kit_bstate_get(const ShKitRuntime *rt, const char *key, double fallback);
SH_API void sh_kit_bstate_set(ShKitRuntime *rt, const char *key, double value);
SH_API bool sh_kit_has_abnormal(const ShBattle *b, const ShUnit *u);
SH_API double sh_kit_funnel_step(ShKitRuntime *rt, ShBattle *b, int32_t unit_slot,
                                 int32_t target_id, double init_scale, double delta_scale, double max_scale);
SH_API void sh_kit_funnel_prune(ShKitRuntime *rt, int32_t unit_slot,
                                const int32_t *keep_target_ids, int32_t keep_count);
SH_API bool sh_kit_link_unit(ShOpKitState *st, int32_t linked_slot);
SH_API bool sh_kit_unlink_unit(ShOpKitState *st, int32_t linked_slot);
SH_API int32_t sh_kit_prune_linked(const ShBattle *b, ShOpKitState *st);

/* =========================================================================
 * Section B: Damage & Healing Primitives
 * ========================================================================= */

SH_API void sh_kit_dmg_opts_default(ShKitDmgOpts *opts, ShDmgType dmg_type, double atk_scale);
SH_API double sh_kit_deal_damage(ShBattle *b, int32_t src_slot, int32_t dst_slot,
                                 const ShKitDmgOpts *opts);
SH_API double sh_kit_deal_splash(ShBattle *b, int32_t src_slot,
                                 double cx, double cy, double radius,
                                 const ShKitDmgOpts *opts,
                                 bool can_hit_fly, bool ground_only,
                                 int32_t max_targets, int32_t *out_hits);
SH_API double sh_kit_deal_in_range(ShBattle *b, int32_t src_slot,
                                   const int32_t *rel_offsets_rc, int32_t rel_count,
                                   const ShKitDmgOpts *opts,
                                   bool can_hit_fly, bool ground_only,
                                   int32_t max_targets, int32_t *out_hits);
SH_API double sh_kit_deal_chain(ShBattle *b, int32_t src_slot, int32_t primary_dst_slot,
                                const ShKitDmgOpts *opts,
                                int32_t max_targets, double bounce_mul, double bounce_radius,
                                double sluggish_dur, bool can_hit_fly,
                                int32_t *out_hit_slots, int32_t *out_hit_count);
SH_API double sh_kit_deal_elem(ShBattle *b, int32_t src_slot, int32_t dst_slot,
                               ShElemId elem, double amount,
                               double burst_bonus_atk_scale, ShDmgType burst_bonus_type,
                               bool *out_bursted);

SH_API double sh_kit_heal(ShBattle *b, int32_t src_slot, int32_t dst_slot,
                          double amount, bool overheal, double overheal_dur,
                          bool ignore_no_heal);
SH_API double sh_kit_heal_in_range(ShBattle *b, int32_t src_slot,
                                   const int32_t *rel_offsets_rc, int32_t rel_count,
                                   double amount, bool overheal, double overheal_dur,
                                   bool exclude_self, int32_t max_targets, int32_t *out_healed);
SH_API double sh_kit_heal_lowest(ShBattle *b, int32_t src_slot,
                                 double radius, bool use_unit_range,
                                 int32_t count, double amount,
                                 bool overheal, double overheal_dur,
                                 bool exclude_self, double hp_ratio_max,
                                 int32_t *out_healed_slots, int32_t *out_healed_count);
SH_API double sh_kit_heal_elem(ShBattle *b, int32_t dst_slot, ShElemId elem, double amount);

/* Lord Arts Rider (lord.js installLordArtsAddition) */
SH_API bool sh_kit_install_lord_arts_addition(ShKitRuntime *rt, int32_t unit_slot, double atk_scale);

/* =========================================================================
 * Section C: Targeting Helpers
 * ========================================================================= */

SH_API bool sh_kit_can_target_enemy(const ShBattle *b, const ShUnit *src, const ShUnit *enemy,
                                    bool can_hit_fly, bool ground_only, bool ignore_stealth);
SH_API int32_t sh_kit_enemies_in_range(const ShBattle *b, int32_t src_slot,
                                       const int32_t *rel_offsets_rc, int32_t rel_count,
                                       bool can_hit_fly, bool ground_only, bool ignore_stealth,
                                       int32_t *out_slots, int32_t max_out);
SH_API int32_t sh_kit_enemies_in_radius(const ShBattle *b, int32_t src_slot,
                                        double cx, double cy, double radius,
                                        bool can_hit_fly, bool ground_only, bool ignore_stealth,
                                        int32_t *out_slots, int32_t max_out);
SH_API int32_t sh_kit_allies_in_range(const ShBattle *b, int32_t src_slot,
                                      const int32_t *rel_offsets_rc, int32_t rel_count,
                                      bool exclude_self, bool ops_only,
                                      int32_t *out_slots, int32_t max_out);
SH_API int32_t sh_kit_allies_in_radius(const ShBattle *b, int32_t src_slot,
                                       double cx, double cy, double radius,
                                       bool exclude_self, bool ops_only,
                                       int32_t *out_slots, int32_t max_out);
SH_API void sh_kit_sort_targets(const ShBattle *b, int32_t src_slot,
                                int32_t *slots, int32_t count, ShKitSortMode mode);
SH_API int32_t sh_kit_pick_n_targets(const ShBattle *b, int32_t src_slot,
                                     const int32_t *rel_offsets_rc, int32_t rel_count,
                                     ShKitSortMode mode, int32_t n,
                                     bool can_hit_fly, bool ground_only,
                                     int32_t *out_slots);
SH_API int32_t sh_kit_pick_random_target(ShBattle *b, const int32_t *slots, int32_t count);

/* =========================================================================
 * Section D: Buff, Debuff, Aura, Zone & Status Helpers
 * ========================================================================= */

SH_API void sh_kit_buff_spec_to_buff(const ShKitBuffSpec *spec, const char *key,
                                     double duration, int32_t src_slot, ShBuff *out_buff);
SH_API bool sh_kit_add_buff(ShBattle *b, int32_t dst_slot, int32_t src_slot,
                            const char *key, const ShKitBuffSpec *spec);
SH_API bool sh_kit_add_timed_buff(ShBattle *b, int32_t dst_slot, int32_t src_slot,
                                  const char *key, double duration, const ShKitBuffSpec *spec);
SH_API bool sh_kit_remove_buff_tag(ShBattle *b, int32_t dst_slot, const char *key);
SH_API bool sh_kit_remove_buff_hash(ShBattle *b, int32_t dst_slot, uint32_t key_hash);
SH_API bool sh_kit_has_buff(const ShBattle *b, int32_t dst_slot, const char *key);
SH_API int32_t sh_kit_buff_stacks(const ShBattle *b, int32_t dst_slot, const char *key);
SH_API bool sh_kit_hold_buff(ShBattle *b, int32_t dst_slot, int32_t src_slot,
                             const char *key, bool want, const ShKitBuffSpec *spec);

SH_API bool sh_kit_apply_status(ShBattle *b, int32_t dst_slot, int32_t src_slot,
                                ShStatusId status, double duration, double value);
SH_API bool sh_kit_hold_arcane(ShBattle *b, int32_t dst_slot, double value,
                               double duration, int32_t src_slot);
SH_API bool sh_kit_inspire_stat(ShBattle *b, int32_t dst_slot, int32_t src_slot,
                                ShKitInspireStat stat, double flat_value, double duration);

SH_API bool sh_kit_add_shield(ShBattle *b, int32_t dst_slot, int32_t src_slot,
                              const char *key, double shield_hp, double duration,
                              uint8_t dmg_type_mask);
SH_API bool sh_kit_add_barrier(ShBattle *b, int32_t dst_slot, int32_t src_slot,
                               const char *key, int32_t hit_count, double duration,
                               uint8_t dmg_type_mask);
SH_API bool sh_kit_add_dodge(ShBattle *b, int32_t dst_slot, int32_t src_slot,
                             const char *key, double phys_dodge, double arts_dodge,
                             double duration);

SH_API int32_t sh_kit_register_aura(ShKitRuntime *rt, int32_t src_slot, const ShKitAuraCfg *cfg);
SH_API void sh_kit_unregister_aura(ShKitRuntime *rt, int32_t aura_idx);
SH_API void sh_kit_unregister_auras_of(ShKitRuntime *rt, int32_t src_slot);
SH_API void sh_kit_sync_auras(ShKitRuntime *rt);
SH_API int32_t sh_kit_register_sp_aura(ShKitRuntime *rt, int32_t src_slot, double sp_per_sec,
                                       ShKitUnitFilterFn filter_fn, void *user_ctx);
SH_API int32_t sh_kit_register_reveal_aura(ShKitRuntime *rt, int32_t src_slot, double interval);
SH_API int32_t sh_kit_register_zone(ShKitRuntime *rt, int32_t caster_slot, const ShKitZoneCfg *cfg);

/* =========================================================================
 * Section E: Skill Lifecycle Helpers (All 7 Lifecycles)
 * ========================================================================= */

SH_API ShSkillRuntime *sh_kit_setup_skill_duration(ShKitRuntime *rt, int32_t unit_slot,
                                                   ShSkillTrigger trigger, ShSkillSpType sp_type,
                                                   double sp_cost, double init_sp, double duration,
                                                   const ShKitBuffSpec *skill_buff,
                                                   ShSkillStartFn on_start, ShSkillEndFn on_end,
                                                   ShSkillTickFn on_tick, void *user_data);

SH_API ShSkillRuntime *sh_kit_setup_skill_ammo(ShKitRuntime *rt, int32_t unit_slot,
                                               ShSkillTrigger trigger, ShSkillSpType sp_type,
                                               double sp_cost, double init_sp, int32_t ammo_max,
                                               const ShKitBuffSpec *skill_buff,
                                               ShSkillStartFn on_start, ShSkillEndFn on_end,
                                               ShSkillAttackFn on_attack, void *user_data);

SH_API ShSkillRuntime *sh_kit_setup_skill_charges(ShKitRuntime *rt, int32_t unit_slot,
                                                  ShSkillTrigger trigger, ShSkillSpType sp_type,
                                                  double sp_cost, double init_sp, int32_t max_charges,
                                                  bool has_atk_override,
                                                  ShSkillStartFn on_start, ShSkillEndFn on_end,
                                                  ShSkillAttackFn on_attack, void *user_data);

SH_API ShSkillRuntime *sh_kit_setup_skill_instant(ShKitRuntime *rt, int32_t unit_slot,
                                                  ShSkillTrigger trigger, ShSkillSpType sp_type,
                                                  double sp_cost, double init_sp,
                                                  bool has_atk_override,
                                                  ShSkillStartFn on_start,
                                                  ShSkillAttackFn on_attack, void *user_data);

SH_API ShSkillRuntime *sh_kit_setup_skill_toggle(ShKitRuntime *rt, int32_t unit_slot,
                                                 ShSkillTrigger trigger, ShSkillSpType sp_type,
                                                 double sp_cost, double init_sp,
                                                 double sp_drain_per_sec,
                                                 const ShKitBuffSpec *skill_buff,
                                                 ShSkillStartFn on_start, ShSkillEndFn on_end,
                                                 ShSkillTickFn on_tick, void *user_data);

SH_API ShSkillRuntime *sh_kit_setup_skill_passive(ShKitRuntime *rt, int32_t unit_slot,
                                                  const ShKitBuffSpec *skill_buff,
                                                  ShSkillStartFn on_start, ShSkillTickFn on_tick,
                                                  void *user_data);

SH_API ShSkillRuntime *sh_kit_setup_skill_overdrive(ShKitRuntime *rt, int32_t unit_slot,
                                                    ShSkillTrigger trigger, ShSkillSpType sp_type,
                                                    double sp_cost, double init_sp, double duration,
                                                    const ShKitBuffSpec *skill_buff,
                                                    ShSkillStartFn on_start,
                                                    ShKitOverdriveFn on_overdrive,
                                                    ShSkillEndFn on_end,
                                                    ShSkillTickFn on_tick, void *user_data);

SH_API double sh_kit_grant_sp(ShKitRuntime *rt, int32_t unit_slot, double amount, ShSpGainReason reason);
SH_API bool sh_kit_force_end_skill(ShKitRuntime *rt, int32_t unit_slot, ShSkillEndReason reason);
SH_API bool sh_kit_consume_ammo(ShKitRuntime *rt, int32_t unit_slot);
SH_API bool sh_kit_skill_active(const ShKitRuntime *rt, int32_t unit_slot);
SH_API bool sh_kit_skill_overdrive(const ShKitRuntime *rt, int32_t unit_slot);
SH_API ShSkillRuntime *sh_kit_skill_rt(ShKitRuntime *rt, int32_t unit_slot);

/* Gradual DP generation (version.js beginDp / tickDp / endDp) */
SH_API void sh_kit_add_dp(ShBattle *b, int32_t unit_slot, double amount);
SH_API void sh_kit_begin_dp_gen(ShKitRuntime *rt, int32_t unit_slot,
                                double interval, int32_t packets, double per_packet);
SH_API void sh_kit_tick_dp_gen(ShKitRuntime *rt, ShBattle *b, int32_t unit_slot, double dt);
SH_API void sh_kit_end_dp_gen(ShKitRuntime *rt, ShBattle *b, int32_t unit_slot, ShSkillEndReason reason);

/* =========================================================================
 * Section F: Summon, Token, Clone & Trap Helpers
 * ========================================================================= */

SH_API bool sh_kit_free_tile_around(const ShBattle *b, const ShUnit *u,
                                    bool ranged, bool ground_passable,
                                    int32_t *out_r, int32_t *out_c);
SH_API int32_t sh_kit_spawn_token(ShKitRuntime *rt, int32_t owner_slot,
                                  const char *token_id, int32_t r, int32_t c,
                                  ShDir dir, const ShTokenSpec *opt_spec);
SH_API int32_t sh_kit_spawn_mine(ShKitRuntime *rt, int32_t owner_slot,
                                 int32_t r, int32_t c,
                                 double atk_scale, ShDmgType dmg_type, double blast_radius,
                                 ShStatusId status, double status_dur,
                                 double fragile_val, double fragile_dur);
SH_API int32_t sh_kit_spawn_drone(ShKitRuntime *rt, int32_t owner_slot,
                                  int32_t r, int32_t c,
                                  bool is_heal_drone, double life_sec,
                                  double atk_or_heal, double radius, double period);
SH_API int32_t sh_kit_despawn_tokens(ShKitRuntime *rt, int32_t owner_slot,
                                     ShTokenArchetype archetype_filter);
SH_API int32_t sh_kit_count_tokens(const ShKitRuntime *rt, int32_t owner_slot,
                                   ShTokenArchetype archetype_filter);
SH_API bool sh_kit_retreat_self(ShKitRuntime *rt, ShBattle *b, int32_t unit_slot,
                                double respawn_mul_override);

/* Summoner Deck (summoner.js) */
SH_API int32_t sh_kit_summon_deck_init(ShKitRuntime *rt, int32_t owner_slot,
                                       const char *token_id, int32_t start_held,
                                       int32_t charge_on_deploy, int32_t cap,
                                       int32_t max_deployed);
SH_API int32_t sh_kit_summon_deck_gain(ShKitRuntime *rt, int32_t deck_idx, int32_t n);
SH_API bool sh_kit_summon_deck_recall(ShKitRuntime *rt, int32_t deck_idx, int32_t token_slot);
SH_API int32_t sh_kit_summon_deck_standing(const ShKitRuntime *rt, int32_t deck_idx);

/* =========================================================================
 * Section G: Displacement & Movement Helpers
 * (sh_kit_pull_toward is declared in sh_kits.h and included above)
 * ========================================================================= */

SH_API double sh_kit_push_from(ShBattle *b, int32_t src_slot, int32_t dst_slot,
                               double from_x, double from_y,
                               int32_t strength, bool directional, bool effect);
SH_API double sh_kit_pull_to_front(ShBattle *b, int32_t src_slot, int32_t dst_slot, int32_t strength);
SH_API double sh_kit_pull_toward_point(ShBattle *b, int32_t src_slot, int32_t dst_slot,
                                       double to_x, double to_y,
                                       int32_t strength, double stop_radius);
SH_API bool sh_kit_apply_fear(ShKitRuntime *rt, ShBattle *b, int32_t src_slot, int32_t dst_slot,
                              double duration, bool self_fear);
SH_API bool sh_kit_apply_attract(ShKitRuntime *rt, ShBattle *b, int32_t src_slot, int32_t dst_slot,
                                 int32_t target_r, int32_t target_c, double duration);

/* =========================================================================
 * Section H: Trait Modifiers (traitMods.js + Full Trait Modifier Catalog)
 * ========================================================================= */

SH_API bool sh_trait_parse_aspd_rule(const char *trait_desc,
                                     const ShBlackboard *trait_bb,
                                     const ShBlackboard *module_bb,
                                     ShTraitAspdRule *out_rule);
SH_API int32_t sh_trait_install_aspd_rule(ShKitRuntime *rt, int32_t unit_slot,
                                          const ShTraitAspdRule *rule);
SH_API int32_t sh_kit_install_trait_mod(ShKitRuntime *rt, int32_t unit_slot,
                                        const ShTraitModSpec *spec);
SH_API void sh_kit_remove_trait_mods_of(ShKitRuntime *rt, int32_t unit_slot);

/* =========================================================================
 * Section I: Extensible Operator Kit Registry (kits/index.js)
 * ========================================================================= */

SH_API ShOpKitRegistry *sh_opkit_registry_default(void);
SH_API void sh_opkit_registry_init(ShOpKitRegistry *reg);
SH_API bool sh_opkit_register(ShOpKitRegistry *reg, const ShOpKitEntry *entry);
SH_API int32_t sh_opkit_register_batch(ShOpKitRegistry *reg, const ShOpKitEntry *entries, int32_t count);
SH_API const ShOpKitEntry *sh_opkit_find(const ShOpKitRegistry *reg,
                                         const char *char_id, const char *chess_id);
SH_API int32_t sh_opkit_count(const ShOpKitRegistry *reg);

/* Attach registered custom kit (or fall back automatically to genericKit + genericTalents) */
SH_API bool sh_opkit_attach_unit(ShKitRuntime *rt, int32_t unit_slot,
                                 const char *char_id, const char *chess_id,
                                 ShSubProf subprof,
                                 const ShBlackboard *skill_bb,
                                 const ShBlackboard *trait_bb,
                                 const ShBlackboard *module_bb,
                                 const ShBlackboard *talent_bbs,
                                 int32_t talent_count,
                                 const ShGenericSkillMeta *opt_generic_meta);
SH_API void sh_opkit_detach_unit(ShKitRuntime *rt, int32_t unit_slot);

/* Modular shard registrars covering all 277 official operator kits */
SH_API void sh_opkits_register_tier1_2(ShOpKitRegistry *reg);
SH_API void sh_opkits_register_tier3_4(ShOpKitRegistry *reg);
SH_API void sh_opkits_register_tier5(ShOpKitRegistry *reg);
SH_API void sh_opkits_register_tier6(ShOpKitRegistry *reg);
SH_API void sh_opkits_register_standin_ver(ShOpKitRegistry *reg);
SH_API void sh_opkits_register_op_a(ShOpKitRegistry *reg);
SH_API void sh_opkits_register_op_b(ShOpKitRegistry *reg);
SH_API void sh_opkits_register_op_c(ShOpKitRegistry *reg);
SH_API void sh_opkits_register_all(ShOpKitRegistry *reg);

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_KITS_SHARED_H */
