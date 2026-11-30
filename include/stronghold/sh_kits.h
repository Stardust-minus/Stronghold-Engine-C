#ifndef STRONGHOLD_SH_KITS_H
#define STRONGHOLD_SH_KITS_H

#include "sh_content.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Part 1: Official Token & Summon Runtime (content_tokens.c)
 * Pure C23 port of server/sim/content/tokens.js (22 official archetypes)
 * ========================================================================= */

#define SH_MAX_TOKENS              128
#define SH_TOKEN_ID_MAX            48
#define SH_YANYOU_STOP_DIST        0.25
#define SH_YANYOU_FRAGILE_RADIUS   1.5
#define SH_YANYOU_AURA_PERIOD      0.2

typedef enum ShTokenArchetype {
    SH_TOK_NONE = 0,
    SH_TOK_HEAL_DRONE,        /* Untargetable countdown AoE heal aura + timed expiry */
    SH_TOK_SUMMON_MELEE,      /* Melee blocker summon: scaled/copied stats, appear burst, respawn */
    SH_TOK_SUMMON_RANGED,     /* Ranged / aura / shield summon: scaled stats, debuff/regen/shield */
    SH_TOK_CLONE_COPY,        /* Manifold clone: nearest Chebyshev -> higher base ATK -> lower id */
    SH_TOK_MINE_TRAP,         /* Untargetable ground-triggered AoE damage + status, self-destructs */
    SH_TOK_TURRET_SUMMON,     /* Attacking turret/drone: owner_range, shares owner buffs/SP */
    SH_TOK_VIGIL_WOLF,        /* Wolf pack: shadow stacks absorb fatal hits & scale block/multi-hit */
    SH_TOK_YAN_GUARD,         /* Flying Yan bond summon: +30% Yan HP/ATK, 3-target burn, elem fragile */
    SH_TOK_INERT_MARKER,      /* Inert/untargetable marker or map stand-in */
    SH_TOK_COUNT
} ShTokenArchetype;

typedef struct ShTokenSpec {
    ShTokenArchetype archetype;
    char token_id[SH_TOKEN_ID_MAX];

    /* Lifecycle & deployment */
    int32_t deploy_limit;          /* Per-owner max concurrent active tokens (0 = uncapped) */
    bool uncapped_deploy;          /* Bypass deploy_limit (e.g. Golden Oath skill summons) */
    bool defer_deploy;             /* Skill-only docked summon: waits off-field until released */
    bool owner_range;              /* Inherit owner's relative range grid */
    bool ground;                   /* True = melee/ground tile, false = ranged/high ground */
    bool flying;                   /* True = SH_MOTION_FLY (e.g. Yan Guard) */
    bool untargetable;             /* Adds SH_FLAG_UNTARGETABLE */
    bool countdown;                /* Countdown summon: invulnerable + no-heal + timed bar */
    bool leaves_with_owner;        /* Retreat non-persistent token when owner dies/retreats */
    bool persistent;               /* Survives owner death/retreat */
    bool bind_to_owner_skill;      /* Retreat when owner's active skill ends */
    bool respawn_on_owner_skill;   /* Respawn/release when owner casts skill */
    bool custom_aggro_seq;         /* Apply explicit aggro_seq_override after deploy */
    int32_t aggro_seq_override;
    double life_sec;               /* >0: auto-expire after life_sec seconds */
    double respawn_delay;          /* >0: auto-respawn delay after killed (0 = no auto-respawn) */

    /* Stats: explicit base OR scaled from owner */
    bool copy_owner_stats;         /* Scale max_hp/atk/def/res from owner stats */
    double owner_hp_scale;         /* Default 1.0 when copy_owner_stats */
    double owner_atk_scale;        /* Default 1.0 when copy_owner_stats */
    double owner_def_scale;        /* Default 1.0 when copy_owner_stats */
    double owner_res_scale;        /* Default 1.0 when copy_owner_stats */
    ShUnitBase base;
    ShAttackProfile profile;
    int32_t rel_range_rc[SH_MAX_RANGE_CELLS * 2];
    int32_t rel_range_count;

    /* Appear burst (Obelisk, Rosmontis gear, Radiant Sword, Paper Doll) */
    double appear_dmg_scale;       /* Multiplier of owner ATK (or own ATK if no owner) */
    ShDmgType appear_dmg_type;     /* Default SH_DMG_ARTS */
    double appear_stun_dur;        /* >0: stun duration on appear */
    double appear_radius;          /* Default 1.5 (3x3 around token) */

    /* Heal Drone / Ranged Aura / Curse Doll parameters */
    double aura_period;            /* Tick interval in sec (default 0.5 for heal, 0.2 for debuff) */
    double aura_radius;            /* Radius in tiles (default 1.5; 0 = use token range) */
    double heal_amount;            /* Per-pulse heal (>0: flat, <=0: uses token ATK) */
    double debuff_atk_pct;         /* Enemy ATK% debuff aura (negative, e.g. -0.25) */
    double debuff_def_pct;         /* Enemy DEF% debuff aura (negative, e.g. -0.30) */
    double shield_max_hp_ratio;    /* Ally shield ratio of owner max HP (e.g. 0.20) */

    /* Clone Copy (Manifold) parameters */
    double copy_scale;             /* Stat copy multiplier (default 0.90) */
    double steal_atk;              /* Melee copy per-hit ATK steal */
    double steal_atk_max;          /* Melee copy ATK steal cap */
    double steal_def;              /* Melee copy per-hit DEF steal */
    double steal_def_max;          /* Melee copy DEF steal cap */
    int32_t split_every;           /* Ranged copy splits every N attacks (default 5) */
    double split_life;             /* Split clone lifetime in seconds (default 25.0) */
    bool auto_copy_on_deploy;      /* Copy nearest ally immediately on deploy/first tick */

    /* Mine Trap parameters */
    double trap_atk_scale;         /* Damage = owner ATK * trap_atk_scale (default 2.0) */
    ShDmgType trap_dmg_type;       /* Default SH_DMG_PHYS */
    double trap_blast_radius;      /* AoE radius around trap on trigger (default 1.25) */
    double trap_double_after;      /* >0: deal 2 hits if armed >= trap_double_after seconds */
    ShStatusId trap_status;        /* Primary status on trigger (e.g. STUN/COLD/SLUGGISH) */
    double trap_status_dur;        /* Primary status duration */
    double trap_fragile_val;       /* >0: also apply SH_STATUS_FRAGILE */
    double trap_fragile_dur;       /* Fragile duration */

    /* Turret / Drone Summon parameters */
    bool share_owner_buffs;        /* Sync owner's ATK% / ASPD buffs onto turret */
    double sp_on_attack_to_owner;  /* Grant SP to owner on each turret attack */
    double sp_on_kill_to_owner;    /* Grant SP to owner on each turret kill */

    /* Vigil Wolf Pack parameters */
    int32_t wolf_init_shadows;     /* Default 2 */
    int32_t wolf_max_shadows;      /* Default 3 */
    double wolf_interval;          /* Shadow growth & tactical-point recovery time (default 25.0) */
    int32_t wolf_block_per_shadow; /* Default 1 */
    double wolf_def_pen_flat;      /* Flat DEF ignore vs wolf-blocked enemies */
    double wolf_owner_s3_scale;    /* Bonus arts dmg = owner ATK * scale on blocked hits */

    /* Yan Guard (Yanyou) parameters */
    double yan_burn_ratio;         /* Burn element per hit = atk * ratio (default 0.20) */
    double yan_fragile_val;        /* SH_STATUS_ELEM_FRAGILE value (default 0.20) */
    double yan_fragile_radius;     /* Aura radius (default 1.5) */
    double yan_move_speed;         /* Flight speed in base units (default 1.0) */
    double yan_flame_cd;           /* Channel cooldown in sec (default 15.0; 0 = disabled) */
    double yan_flame_dur;          /* Channel max duration in sec (default 20.0) */
    double yan_flame_scale;        /* Channel arts dmg per sec = atk * scale (default 0.60) */
    double yan_flame_radius;       /* Channel AoE radius (default 1.0) */
    double yan_hover_dy;           /* Hover Y offset (2nd guard offsets +/-0.8) */
} ShTokenSpec;

typedef struct ShTokenRuntime {
    bool active;
    bool is_clone;                 /* Split clone: skips deploy_limit & no re-split */
    bool docked;                   /* Currently docked off-field awaiting release */
    bool was_alive;                /* Edge tracker for native battle death detection */
    bool owner_was_alive;          /* Edge tracker for owner death cleanup */
    bool deploy_init_done;         /* Deploy burst / countdown initialized for current deploy_seq */
    bool trap_consumed;            /* Mine trap already detonated */

    int32_t unit_slot;             /* Index in battle->units[] */
    int32_t owner_slot;            /* Summoner slot or -1 */
    int32_t player_idx;
    int32_t last_deploy_seq;
    int32_t owner_deploy_seq;
    int32_t last_stat_kills;
    int32_t last_stat_attacks;
    uint32_t spawn_order;          /* Monotonic tie-breaker */

    ShTokenSpec spec;

    /* Timers & accumulators */
    double expires_at;             /* >0: expire deadline */
    double aura_acc;
    double respawn_at;             /* >0: pending respawn time */
    bool respawn_pending;

    /* Wolf Pack state */
    int32_t wolf_shadows;
    bool wolf_tactical;
    double wolf_tactical_until;
    double wolf_grow_acc;
    int32_t wolf_fatal_absorbs;

    /* Manifold Clone Copy state */
    bool manifold_copied;
    bool manifold_ranged;
    int32_t manifold_copied_id;
    int32_t manifold_atk_count;
    double manifold_stolen_atk;
    double manifold_stolen_def;
    ShUnitBase manifold_orig_base;
    ShAttackProfile manifold_orig_profile;
    int8_t manifold_orig_range_rc[SH_MAX_RANGE_CELLS * 2];
    int16_t manifold_orig_range_count;

    /* Yan Guard state */
    bool yan_channeling;
    int32_t yan_lock_slot;
    double yan_flame_cd_left;
    double yan_flame_left;
    double yan_flame_acc;
    double yan_last_range_x;
    double yan_last_range_y;
    bool yan_range_valid;

    /* Telemetry counters */
    uint32_t aura_pulses;
    uint32_t traps_triggered;
    uint32_t splits_created;
    uint32_t summon_kills_forwarded;
    uint32_t yan_burn_procs;
} ShTokenRuntime;

typedef struct ShTokenManager {
    ShTokenRuntime slots[SH_MAX_TOKENS];
    int32_t count;
    uint32_t next_spawn_order;
    bool spawning_clone;

    ShBattle *battle;
    ShHookBus *bus;
    bool installed;

    uint32_t h_tick;
    uint32_t h_kill;
    uint32_t h_death;
    uint32_t h_fatal;
    uint32_t h_damaged;
    uint32_t h_elem_hit;
    uint32_t h_skill_start;
    uint32_t h_skill_end;

    /* Global counters */
    uint32_t total_spawned;
    uint32_t total_expired;
    uint32_t total_owner_cleanups;
    uint32_t total_summon_kills;
} ShTokenManager;

/* Token spec & official 22-archetype mapping */
SH_API void sh_token_spec_init(ShTokenSpec *spec, ShTokenArchetype archetype);
SH_API ShTokenArchetype sh_token_archetype_from_id(const char *token_id);
SH_API bool sh_token_spec_from_official_id(ShTokenSpec *spec, const char *token_id);
SH_API const char *sh_token_archetype_name(ShTokenArchetype archetype);

/* Token manager lifecycle */
SH_API void sh_tokens_init(ShTokenManager *mgr);
SH_API bool sh_tokens_install(ShTokenManager *mgr, ShBattle *b, ShHookBus *bus);
SH_API void sh_tokens_uninstall(ShTokenManager *mgr);

/* Core spawn, dock/release, retreat & owner-death cleanup */
SH_API int32_t sh_token_spawn(ShTokenManager *mgr, ShBattle *b,
                              int32_t owner_slot, int32_t player_idx,
                              int32_t row, int32_t col, ShDir dir,
                              const ShTokenSpec *spec);
SH_API int32_t sh_token_release_docked(ShTokenManager *mgr, ShBattle *b,
                                       int32_t owner_slot, ShTokenArchetype archetype);
SH_API bool sh_token_retreat(ShTokenManager *mgr, ShBattle *b,
                             int32_t token_slot, bool permanent);
SH_API int32_t sh_tokens_on_owner_death(ShTokenManager *mgr, ShBattle *b, int32_t owner_slot);

/* Manifold clone copy */
SH_API int32_t sh_token_pick_copy_target(const ShBattle *b, int32_t token_slot);
SH_API bool sh_token_manifold_copy(ShTokenManager *mgr, ShBattle *b,
                                   int32_t token_slot, int32_t target_slot);

/* Vigil Wolf Pack helpers */
SH_API int32_t sh_token_wolf_shadows(const ShTokenManager *mgr, int32_t token_slot);
SH_API bool sh_token_wolf_in_tactical(const ShTokenManager *mgr, int32_t token_slot);
SH_API bool sh_token_wolf_return_now(ShTokenManager *mgr, ShBattle *b, int32_t token_slot);

/* Yan Guard (6-tier / 9-tier Yan bond summon) */
SH_API int32_t sh_token_spawn_yan_guard(ShTokenManager *mgr, ShBattle *b,
                                        int32_t player_idx,
                                        double yan_hp_sum, double yan_atk_sum,
                                        double atk_mul, double dmg_taken_mul,
                                        int32_t row, int32_t col);

/* Queries */
SH_API const ShTokenRuntime *sh_token_find_runtime(const ShTokenManager *mgr, int32_t unit_slot);
SH_API int32_t sh_token_count_active(const ShTokenManager *mgr, int32_t owner_slot,
                                     ShTokenArchetype archetype);

/* =========================================================================
 * Part 2: Shared Kit Primitives (content_kits.c)
 * Clean C23 equivalents of kits/shared/tier1..6.js + summoner.js + injury.js
 * ========================================================================= */

typedef struct ShHoldProtect {
    bool active;
    bool retreat_on_end;
    bool installed;
    int32_t unit_slot;
    double duration;
    double time_left;
    uint32_t saves;
    ShBattle *battle;
    ShHookBus *bus;
    uint32_t h_fatal;
    uint32_t h_tick;
} ShHoldProtect;

/* Tile selection for summons/traps (nearest or farthest free deployable tile) */
SH_API bool sh_kit_best_free_tile(const ShBattle *b, int32_t ref_r, int32_t ref_c,
                                  bool ranged, bool ground_passable, bool farthest,
                                  int32_t max_cheb, int32_t *out_r, int32_t *out_c);

/* Exact radius / range-tile AoE helpers */
SH_API double sh_kit_aoe_damage(ShBattle *b, int32_t src_slot,
                                double cx, double cy, double radius, bool use_unit_range,
                                double amount, ShDmgType dmg_type,
                                bool can_hit_fly, bool ground_only,
                                int32_t max_targets, int32_t *out_hits);

SH_API double sh_kit_aoe_heal(ShBattle *b, int32_t src_slot,
                              double cx, double cy, double radius, bool use_unit_range,
                              double amount, bool overheal, double overheal_dur,
                              bool exclude_self, int32_t max_targets, int32_t *out_healed);

SH_API int32_t sh_kit_aoe_status(ShBattle *b, int32_t src_slot,
                                 double cx, double cy, double radius, bool use_unit_range,
                                 ShStatusId status, double duration, double value,
                                 bool can_hit_fly, int32_t max_targets);

SH_API int32_t sh_kit_aoe_element(ShBattle *b, int32_t src_slot,
                                  double cx, double cy, double radius, bool use_unit_range,
                                  ShElemId elem, double amount,
                                  bool can_hit_fly, int32_t max_targets);

/* Displacement helpers wrapping sh_displace_unit */
SH_API double sh_kit_pull_toward(ShBattle *b, int32_t src_slot, int32_t dst_slot,
                                 int32_t strength, double stop_radius);
SH_API double sh_kit_push_away(ShBattle *b, int32_t src_slot, int32_t dst_slot,
                               int32_t strength, bool directional, bool effect);

/* Multi-hit & deterministic RNG crit roll */
SH_API double sh_kit_multi_hit(ShBattle *b, int32_t src_slot, int32_t dst_slot,
                               int32_t hits, double amount_per_hit, ShDmgType dmg_type,
                               double mul, double def_ign_flat, double def_ign_pct,
                               double res_ign_flat, double res_ign_pct,
                               int32_t *out_landed);
SH_API double sh_kit_crit_roll(ShBattle *b, double crit_chance, double crit_mul);

/* Status cleanse & official Protect (damage mitigation) */
SH_API int32_t sh_kit_cleanse_abnormal(ShBattle *b, int32_t unit_slot);
SH_API bool sh_kit_apply_protect(ShBattle *b, int32_t target_slot,
                                 double value, double duration, int32_t source_slot);

/* Undying / fatal hold helper (prevents lethal death for duration) */
SH_API bool sh_kit_hold_protect(ShBattle *b, ShHookBus *bus, ShHoldProtect *hp_state,
                                int32_t unit_slot, double duration, bool retreat_on_end);
SH_API void sh_kit_hold_protect_uninstall(ShHoldProtect *hp_state);

/* =========================================================================
 * Part 3: Official Operator Kit Registry & Native Archetypes (content_kits.c)
 * Seamless resolution: DSL -> Registered Native C Kit -> Generic Kit + Talents
 * ========================================================================= */

#define SH_KIT_REG_CAP       512    /* Power-of-2 FNV-1a open-addressed table */
#define SH_KIT_KEY_MAX       48

typedef enum ShKitSource {
    SH_KIT_SRC_NONE = 0,
    SH_KIT_SRC_DSL,
    SH_KIT_SRC_NATIVE,
    SH_KIT_SRC_GENERIC
} ShKitSource;

typedef enum ShKitArchetypeId {
    SH_KIT_ARCH_NONE = 0,
    SH_KIT_ARCH_MULTI_HIT_BURST,       /* Exusiai, Degenbrecher, Kroos Alter */
    SH_KIT_ARCH_TRUE_DMG_EXECUTOR,     /* Vina Victoria, Nearl Alter, Kal'tsit */
    SH_KIT_ARCH_GLOBAL_SNIPER,         /* Lemuen, Goldenglow, Fartooth */
    SH_KIT_ARCH_GLOBAL_CASTER,         /* Passenger, Lappland Alter */
    SH_KIT_ARCH_ELEM_BURN,             /* Yu, Blaze Alter */
    SH_KIT_ARCH_ELEM_NEURAL,           /* Pramanix Alter, Pith Stand-in */
    SH_KIT_ARCH_ELEM_NECROSIS,         /* Virtuosa, Nymph */
    SH_KIT_ARCH_ELEM_EROSION,          /* Reed Alter, Thorns Alter */
    SH_KIT_ARCH_TACTICIAN_WOLF,        /* Vigil (spawns Wolf Pack) */
    SH_KIT_ARCH_TACTICIAN_CLONE,       /* Muelsyse (spawns Manifold Clone) */
    SH_KIT_ARCH_SUMMONER_DRONE,        /* Silence (spawns Heal Drone) */
    SH_KIT_ARCH_SUMMONER_DOLL,         /* Shamare, Dusk (spawns Curse Doll / Dragon) */
    SH_KIT_ARCH_SUMMONER_TRAP,         /* Swire Alter, Dorothy (places Mine Traps) */
    SH_KIT_ARCH_SUMMONER_TURRET,       /* Rosmontis, Catherine (deploys Turrets/Gear) */
    SH_KIT_ARCH_SHIFTER_PUSH,          /* Enforcer, Weedy (directional/radial push) */
    SH_KIT_ARCH_SHIFTER_PULL,          /* Gladiia, Cliffheart (pull toward + AoE) */
    SH_KIT_ARCH_CRIT_SNIPER,           /* Provence, Schwarz, Exusiai Alter */
    SH_KIT_ARCH_FRAGILE_DEBUFFER,      /* Suzuran, Gnosis, Astgenne */
    SH_KIT_ARCH_SHIELD_OVERHEAL,       /* Eyja Alter, Saria, Ptilopsis */
    SH_KIT_ARCH_CLEANSE_MEDIC,         /* Lumen, Touch */
    SH_KIT_ARCH_AURA_BARD,             /* Skadi Alter, Civilight Eterna, Warfarin */
    SH_KIT_ARCH_DP_VANGUARD,           /* Texas, Ines, Bagpipe */
    SH_KIT_ARCH_UNDYING_JUGGERNAUT,    /* Surtr, Specter, Ulpianus */
    SH_KIT_ARCH_SHIELD_JUGGERNAUT,     /* Mudrock, Hoshiguma, Pepe */
    SH_KIT_ARCH_TRUE_SILVER_SLASH,     /* SilverAsh, Mlynar, SilverAsh Alter */
    SH_KIT_ARCH_FAST_REDEPLOY_EXEC,    /* Texas Alter, Gravel */
    SH_KIT_ARCH_BIND_ARTS_FIGHTER,     /* Qiubai, Executor Alter, Mountain */
    SH_KIT_ARCH_FORTRESS_ARTILLERY,    /* Horn, Beeswax, Mostima */
    SH_KIT_ARCH_COUNT
} ShKitArchetypeId;

typedef struct ShKitInstance ShKitInstance;

typedef bool (*ShKitInstallFn)(ShKitInstance *inst, ShBattle *b, ShHookBus *bus,
                               ShTokenManager *tokens, int32_t unit_slot,
                               const ShBlackboard *bb);

typedef struct ShKitRegEntry {
    bool occupied;
    uint32_t hash;
    char key[SH_KIT_KEY_MAX];
    ShKitArchetypeId archetype;
    ShKitInstallFn install_fn;
} ShKitRegEntry;

typedef struct ShKitRegistry {
    ShKitRegEntry entries[SH_KIT_REG_CAP];
    int32_t count;
} ShKitRegistry;

typedef struct ShKitResolveOpts {
    const char *chess_id;               /* Official chess_id (e.g. "chess_char_6_11_a") */
    const char *char_id;                /* Official char_id (e.g. "char_249_mlyss") */
    ShSubProf subprof;                  /* Sub-profession for generic fallback */
    const ShBlackboard *skill_bb;       /* Skill blackboard */
    const ShGenericSkillMeta *meta;     /* Optional generic skill meta */
    const ShBlackboard *talents;        /* Optional talent blackboards */
    int32_t talent_count;
    const ShDslProgram *dsl_prog;       /* Optional plugin DSL program (highest priority) */
    ShTokenManager *tokens;             /* Optional token manager for summoner/tactician kits */
} ShKitResolveOpts;

struct ShKitInstance {
    ShKitSource source;
    ShKitArchetypeId archetype;
    bool installed;

    ShBattle *battle;
    ShHookBus *bus;
    ShTokenManager *tokens;
    int32_t unit_slot;

    ShBlackboard bb;
    ShSkillRuntime skill_rt;
    ShGenericKit generic_kit;
    ShDslRuntime dsl_rt;
    ShHoldProtect hold_protect;

    /* Native archetype runtime state */
    int32_t last_stat_attacks;
    int32_t last_stat_kills;
    int32_t last_deploy_seq;
    int32_t spawned_token_slot;
    int32_t stacks;
    double aura_acc;
    double shield_acc;
    bool saved_profile_valid;
    ShAttackProfile saved_profile;

    /* Counters for verification & telemetry */
    uint32_t skill_casts;
    uint32_t crit_procs;
    uint32_t extra_hits;
    uint32_t elem_procs;
    uint32_t tokens_spawned;
    uint32_t cleanses;
    double dp_generated;

    /* Registered hook handles */
    uint32_t h_tick;
    uint32_t h_attack;
    uint32_t h_hit;
    uint32_t h_damaged;
    uint32_t h_kill;
    uint32_t h_death;
    uint32_t h_fatal;
    uint32_t h_summon_kill;
};

/* Registry lifecycle & O(1) FNV-1a lookup */
SH_API void sh_kit_registry_init(ShKitRegistry *reg);
SH_API void sh_kit_registry_init_official(ShKitRegistry *reg);
SH_API bool sh_kit_registry_register(ShKitRegistry *reg, const char *key,
                                     ShKitArchetypeId archetype, ShKitInstallFn fn);
SH_API const ShKitRegEntry *sh_kit_registry_lookup(const ShKitRegistry *reg,
                                                   const char *chess_id,
                                                   const char *char_id);
SH_API const char *sh_kit_archetype_name(ShKitArchetypeId arch);

/* Unified seamless kit resolution: DSL -> Native C Kit -> Generic Kit + Talents */
SH_API bool sh_kit_resolve_and_install(ShKitInstance *inst,
                                       const ShKitRegistry *reg,
                                       ShBattle *b, ShHookBus *bus,
                                       int32_t unit_slot,
                                       const ShKitResolveOpts *opts);
SH_API void sh_kit_uninstall(ShKitInstance *inst);

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_KITS_H */
