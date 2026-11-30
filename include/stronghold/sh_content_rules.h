#ifndef STRONGHOLD_SH_CONTENT_RULES_H
#define STRONGHOLD_SH_CONTENT_RULES_H

#include "sh_hooks.h"
#include "sh_skills.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Official Content Rules Engine:
 *   - Enemies & Bosses (src/core/content_enemies.c)
 *   - Core/Addon Bonds, Battle Items, Garrisons, Bands & Choices
 *     (src/core/content_rules.c)
 * ========================================================================= */

/* Shared gameplay constants */
#define SH_BOSS_HIT_LIMIT           300000.0
#define SH_HUSK_REBIRTH             1.0
#define SH_BOOM_RADIUS              1.5
#define SH_PART_TRANSFER            1.0
#define SH_DRONE_LINK_RATIO         0.02
#define SH_ECHO_PULSE_RADIUS        1.6
#define SH_LUCIEN_AOE_RADIUS        2.0
#define SH_CHALICE_RADIUS_DEFAULT   1.7
#define SH_CHALICE_KEEP_DEFAULT     0.05

/* Exact Hook Priorities (matching official Stronghold-Protocol dispatcher) */
#define SH_PRIO_ENEMY_KILL          1000   /* SH_HOOK_KILL: reborn / husk revival */
#define SH_PRIO_ENEMY_HIT_OUT       200    /* SH_HOOK_HIT: enemy outgoing hit modifiers */
#define SH_PRIO_ENEMY_SPAWN         100    /* SH_HOOK_ENEMY_SPAWN: enemies */
#define SH_PRIO_BOSS_EROSION_IMMUNE 100    /* SH_HOOK_ELEMENT_HIT: leader erosion immunity */
#define SH_PRIO_BOSS_SPAWN          90     /* SH_HOOK_ENEMY_SPAWN: bosses */
#define SH_PRIO_ENEMY_DISPATCH      50     /* SH_HOOK_DAMAGED/BEFORE_ATTACK/ATTACK/BLOCKED/DEATH/STATUS/BURST/TICK */
#define SH_PRIO_ENEMY_HEAL_BLEED    (-50)  /* SH_HOOK_HEAL: clear bleed on non-regen heal */
#define SH_PRIO_CHALICE_SHARE       (-400) /* SH_HOOK_HIT: chalice damage share */
#define SH_PRIO_ENEMY_HIT_IN        (-500) /* SH_HOOK_HIT: enemy incoming hit (thorns/cap/evade) */

/* Revive (SH_HOOK_DEATH) priority chain: item 13 > band 12 > aegir 11 > unyielding 10 */
#define SH_PRIO_ITEM_RESPAWN        13     /* M3 Cocoon instant free respawn */
#define SH_PRIO_BAND_REVIVE         12     /* Band revive (Ermengarde) */
#define SH_PRIO_AEGIR_REVIVE        11     /* Aegir 5-tier first-KO free redeploy */
#define SH_PRIO_UNYIELDING_REVIVE   10     /* Unyielding / Indomitable bond revive */

/* Fatal saver (SH_HOOK_FATAL) priority chain: knight 20 > undying held -99 > revive -100 */
#define SH_PRIO_KNIGHT_VOW          20     /* Knight's Vow free in-skill undying */
#define SH_PRIO_UNDYING_HELD        (-99)  /* Active undying window held */
#define SH_PRIO_ITEM_REVIVE         (-100) /* Sturdy Hammer / Revive lock */

/* Additional exact content hook priorities */
#define SH_PRIO_BAND_CHEN_WEAKNESS  5      /* SH_HOOK_HIT: Chen band weakness retype */
#define SH_PRIO_ITEM_FLAT_REDUCE    (-10)  /* SH_HOOK_HIT: item flat damage reduction */
#define SH_PRIO_WEAKNESS_CALC       (-10)  /* SH_HOOK_DAMAGE_CALCULATE: garrison adaptive weakness */
#define SH_PRIO_LATERANO_AMMO       (-10)  /* SH_HOOK_SKILL_START: Laterano ammo scaling */
#define SH_PRIO_CHOICE_BATTLE_START (-10)  /* SH_HOOK_BATTLE_START: tactical choices */
#define SH_PRIO_BOND_LAYERS_CHANGED (-100) /* SH_HOOK_BOND_LAYERS_CHANGED: bond standing buff refresh */
#define SH_PRIO_STEAD_REDIRECT      (-2000)/* SH_HOOK_HIT: Fortress/Stead damage redirect */

#define SH_CONTENT_MAX_DEFS         256
#define SH_CONTENT_MAX_ITEMS        256
#define SH_CONTENT_MAX_GARRISONS    128
#define SH_CONTENT_MAX_CHOICES      64
#define SH_CONTENT_MAX_SCOPE_HOOKS  8
#define SH_CONTENT_MAX_SCOPE_SCHEDS 4
#define SH_CONTENT_MAX_SCOPE_BUFFS  8
#define SH_CONTENT_EVENT_LOG_CAP    64

/* =========================================================================
 * PART A: Global Enemy & Boss Ability Dispatcher (src/core/content_enemies.c)
 * ========================================================================= */

/* Enemy ability archetype bitmask */
#define SH_EAB_NONE                 UINT32_C(0)
#define SH_EAB_INVISIBLE            (UINT32_C(1) << 0)  /* stealth while unblocked + restore delay */
#define SH_EAB_REBORN               (UINT32_C(1) << 1)  /* revive once on kill prio 1000 + invuln + buffs */
#define SH_EAB_HUSK                 (UINT32_C(1) << 2)  /* KO -> hit-count husk -> full revive */
#define SH_EAB_SHIELD_HITS          (UINT32_C(1) << 3)  /* hit-count barrier */
#define SH_EAB_THORNS               (UINT32_C(1) << 4)  /* reflect arts/phys on hit */
#define SH_EAB_REFLECTION           (UINT32_C(1) << 5)  /* refraction: RES +flat while not silenced */
#define SH_EAB_DOT_AURA             (UINT32_C(1) << 6)  /* periodic AoE damage around enemy */
#define SH_EAB_EXPLODE_ON_DEATH     (UINT32_C(1) << 7)  /* death blast + optional elem/status */
#define SH_EAB_SPLIT_ON_DEATH       (UINT32_C(1) << 8)  /* spawn sub-enemies on death */
#define SH_EAB_RANGED_DEBUFF        (UINT32_C(1) << 9)  /* ASPD/DEF/RES debuff on hit */
#define SH_EAB_ELEMENT_ATTACK       (UINT32_C(1) << 10) /* burn/neural/erosion/necrosis/apoptosis on hit */
#define SH_EAB_TIMES_COUNTER        (UINT32_C(1) << 11) /* every Nth attack bonus hit / AoE / status */
#define SH_EAB_FLY_BOMB             (UINT32_C(1) << 12) /* bomb drop while flying */
#define SH_EAB_EVADE_PHYS           (UINT32_C(1) << 13) /* physical evasion */
#define SH_EAB_EVADE_ARTS           (UINT32_C(1) << 14) /* arts evasion */
#define SH_EAB_UNBLOCKABLE_PHASE    (UINT32_C(1) << 15) /* unblockable permanent or phase */
#define SH_EAB_DAMAGE_CAP           (UINT32_C(1) << 16) /* single-hit damage cap (default 300000) */
#define SH_EAB_CHALICE_SHARE        (UINT32_C(1) << 17) /* ground-ally damage share (prio -400) */
#define SH_EAB_SELF_BOUND           (UINT32_C(1) << 18) /* self-bound (noMove + selfBound + unblockable) */

typedef enum ShRebornPhase {
    SH_REBORN_INIT = 0,
    SH_REBORN_TRANSITION = 1,
    SH_REBORN_FORM2 = 2,
    SH_REBORN_HUSK = 3
} ShRebornPhase;

typedef struct ShEnemyAbility {
    uint32_t flags;
    bool silenceable;

    /* Stealth */
    double stealth_restore;      /* default SH_STEALTH_RESTORE (3.0) */
    double stealth_off_until;    /* runtime */
    bool was_blocked;            /* runtime */

    /* Reborn / Husk */
    double reborn_dur;           /* transition duration (0 = instant) */
    double reborn_hp_ratio;      /* default 1.0 */
    double reborn_invuln_dur;    /* post-reborn invuln duration */
    double reborn_atk_pct;       /* form2 ATK +% */
    double reborn_def_pct;       /* form2 DEF +% */
    double reborn_hp_pct;        /* form2 HP +% */
    int32_t husk_hits;           /* husk hit-count HP */
    double husk_delay;           /* delay before husk stands back up */
    uint8_t reborn_state;        /* ShRebornPhase */
    double reborn_until;         /* runtime */

    /* Shield / Reflection / Thorns */
    int32_t shield_hits;
    double reflect_res_flat;     /* default 70.0 for refraction */
    double refraction_hp_pct;    /* optional HP bonus lost on first silence */
    bool refraction_on;          /* runtime */
    bool refraction_hp_lost;     /* runtime */
    double thorns_scale;         /* multiplier of incoming dmg or enemy ATK */
    double thorns_flat;          /* flat reflected damage */
    ShDmgType thorns_type;       /* SH_DMG_ARTS or SH_DMG_PHYS */

    /* DoT Aura */
    double aura_radius;
    double aura_interval;
    double aura_acc;             /* runtime */
    double aura_dmg;
    ShDmgType aura_dmg_type;

    /* Death Explosion */
    double explode_radius;       /* default SH_BOOM_RADIUS (1.5) */
    double explode_atk_scale;
    ShDmgType explode_dmg_type;
    int32_t explode_elem_id;     /* -1 = none, else ShElemId */
    double explode_elem_amount;
    ShStatusId explode_status;
    double explode_status_dur;
    bool explode_no_air;

    /* Split on Death */
    int32_t split_count;
    int32_t split_child_def_id;
    double split_hp_ratio;       /* default 0.5 */
    double split_atk_ratio;      /* default 0.5 */

    /* Ranged Debuff on Hit */
    double debuff_dur;
    double debuff_aspd;
    double debuff_def_flat;
    double debuff_res_flat;

    /* Elemental Attack Rider */
    ShElemId elem_id;
    double elem_atk_ratio;
    double elem_flat;

    /* Nth-Attack Counter */
    int32_t times_n;
    int32_t times_cur;           /* runtime */
    double times_dmg_scale;      /* default 1.5 */
    double times_aoe_radius;     /* 0 = single target */
    ShStatusId times_status;
    double times_status_dur;

    /* Flying Bomb Drop */
    double bomb_interval;
    double bomb_acc;             /* runtime */
    double bomb_radius;
    double bomb_atk_scale;
    int32_t bomb_charges;        /* -1 = unlimited, >0 = remaining */

    /* Evasion */
    double evade_phys;
    double evade_arts;
    bool evade_unblocked_only;

    /* Damage Cap & Chalice */
    double dmg_cap;              /* default SH_BOSS_HIT_LIMIT (300000.0) */
    double chalice_radius;       /* default SH_CHALICE_RADIUS_DEFAULT */
    double chalice_keep_ratio;   /* default SH_CHALICE_KEEP_DEFAULT */

    /* Telemetry counters */
    int32_t reborn_count;
    int32_t thorns_procs;
    int32_t explode_procs;
    int32_t split_spawned;
    int32_t bomb_drops;
    int32_t times_procs;
    int32_t dot_ticks;
    int32_t debuff_procs;
    int32_t elem_procs;
} ShEnemyAbility;

typedef enum ShBossId {
    SH_BOSS_NONE = 0,
    SH_BOSS_1 = 1,   /* Helm (boss_1) */
    SH_BOSS_2 = 2,   /* Gun (boss_2) */
    SH_BOSS_3 = 3,   /* Pipe (boss_3) */
    SH_BOSS_4 = 4,   /* Quintus (boss_4) */
    SH_BOSS_5 = 5,   /* Lucien (boss_5) */
    SH_BOSS_6 = 6,   /* Alistair (boss_6) */
    SH_BOSS_7 = 7,   /* Will of Sami (boss_7) */
    SH_BOSS_8 = 8,   /* Helm Hidden Core (boss_8) */
    SH_BOSS_9 = 9,   /* Gun Hidden Core (boss_9) */
    SH_BOSS_10 = 10, /* Pipe Hidden Core (boss_10) */
    SH_BOSS_PART = 11 /* Boss part (transfers taken damage via sh_deal_hp_lose) */
} ShBossId;

typedef struct ShBossSpec {
    ShBossId boss_id;
    bool self_bound;
    bool phase_reborn_on_kill;    /* trigger phase transition via reborn on KO */
    double phase_hp_ratio;        /* HP ratio trigger for phase 2 (e.g. 0.5 or 0.2) */
    double phase_invuln_dur;      /* invuln duration on phase shift */
    double phase_aoe_radius;      /* AoE pulse radius on phase shift */
    double phase_aoe_atk_scale;   /* AoE pulse ATK scale on phase shift */
    ShDmgType phase_aoe_type;
    double phase_dmg_taken_mul;   /* e.g. 0.5 for boss_1 <20%, 0.4 for boss_7 <50% */
    double phase_def_pct;         /* e.g. +1.0 for boss_6 <=50% */
    double phase_res_flat;        /* e.g. +45.0 for boss_6 <=50% */
    double skill_interval;        /* periodic skill cast interval via sh_sched_every */
    double skill_aoe_radius;      /* periodic skill AoE radius (0 = global) */
    double skill_atk_scale;       /* periodic skill ATK multiplier */
    ShDmgType skill_dmg_type;
    int32_t skill_elem_id;        /* -1 = none, else ShElemId */
    double skill_elem_amount;
    int32_t part_leader_slot;     /* >=0 for boss parts transferring damage to leader */
    double part_transfer_ratio;   /* default SH_PART_TRANSFER (1.0) */
    bool drone_link_on_death;     /* boss_1/8 drone: 2% pool HP loss on death */
} ShBossSpec;

typedef struct ShBossRuntime {
    ShBossSpec spec;
    int32_t unit_slot;
    int32_t phase;                /* 1 = initial, 2 = advanced, 3 = stage 3 (Quintus) */
    uint32_t skill_sched_id;
    int32_t skill_casts;
    int32_t same_target_slot;
    int32_t aspd_ramp_stacks;
    double last_synced_pool_hp;
    bool active;
} ShBossRuntime;

typedef struct ShEnemyDefEntry {
    int32_t def_id;
    ShEnemyAbility ab;
} ShEnemyDefEntry;

typedef struct ShBossDefEntry {
    int32_t def_id;
    ShBossSpec spec;
} ShBossDefEntry;

typedef struct ShEnemyRulesCtx {
    bool enemies_installed;
    bool bosses_installed;

    ShEnemyDefEntry def_entries[SH_CONTENT_MAX_DEFS];
    int32_t def_count;

    ShBossDefEntry boss_defs[SH_CONTENT_MAX_DEFS];
    int32_t boss_def_count;

    bool has_slot_ab[SH_MAX_UNITS];
    int32_t slot_unit_id[SH_MAX_UNITS];
    ShEnemyAbility slot_ab[SH_MAX_UNITS];

    bool has_slot_boss[SH_MAX_UNITS];
    ShBossRuntime slot_boss[SH_MAX_UNITS];

    /* Hook handles */
    uint32_t enemy_hooks[16];
    int32_t enemy_hook_count;
    uint32_t boss_hooks[4];
    int32_t boss_hook_count;

    /* Telemetry */
    int32_t erosion_blocked_count;
    int32_t boss_part_transfers;
    double boss_part_transfer_total;
    int32_t boss_skill_casts;
    int32_t boss_phase_transitions;
    int32_t lp_loss_total;
    int32_t reborn_total;
    int32_t chalice_shares;
} ShEnemyRulesCtx;

SH_API void sh_enemy_ability_default(ShEnemyAbility *ab);
SH_API void sh_boss_spec_default(ShBossSpec *spec, ShBossId id);
SH_API void sh_enemy_rules_init(ShEnemyRulesCtx *er);
SH_API bool sh_enemy_rules_register_def(ShEnemyRulesCtx *er, int32_t def_id, const ShEnemyAbility *ab);
SH_API bool sh_enemy_rules_register_boss_def(ShEnemyRulesCtx *er, int32_t def_id, const ShBossSpec *spec);
SH_API bool sh_enemy_rules_attach_unit(ShEnemyRulesCtx *er, ShBattle *b, int32_t unit_slot, const ShEnemyAbility *ab);
SH_API bool sh_enemy_rules_attach_boss(ShEnemyRulesCtx *er, ShBattle *b, int32_t unit_slot, const ShBossSpec *spec);
SH_API void sh_content_install_enemies(ShBattle *b, ShEnemyRulesCtx *er);
SH_API void sh_content_install_bosses(ShBattle *b, ShEnemyRulesCtx *er);

/* =========================================================================
 * PART B: Bonds, Battle Items, Garrisons, Bands & Tactical Choices
 *         (src/core/content_rules.c)
 * ========================================================================= */

typedef enum ShBondId {
    /* 8 Core Bonds */
    SH_BOND_YAN = 0,          /* yanShip */
    SH_BOND_VICTORIA,         /* victoriaShip */
    SH_BOND_KJERAG,           /* kjeragShip */
    SH_BOND_LATERANO,         /* lateranoShip */
    SH_BOND_AEGIR,            /* aegirShip / egirShip */
    SH_BOND_KAZIMIERZ,        /* kazimierzShip */
    SH_BOND_SARGON,           /* sargonShip */
    SH_BOND_COLUMBIA,         /* columbiaShip */
    SH_BOND_SIRACUSA,         /* siracusaShip */

    /* Addon Bonds */
    SH_BOND_UNYIELDING,       /* unyielding / indomShip */
    SH_BOND_SWIFT,            /* swiftShip */
    SH_BOND_FORTRESS,         /* fortressShip / steadShip */
    SH_BOND_PRECISION,        /* precisionShip / preciShip */
    SH_BOND_ARCANE,           /* arcaneShip */
    SH_BOND_ELEMENT,          /* elementShip */
    SH_BOND_SUMMON,           /* summonShip */
    SH_BOND_MEDIC,            /* medicShip */
    SH_BOND_VANGUARD,         /* vanguardShip */
    SH_BOND_SNIPER,           /* sniperShip */
    SH_BOND_CASTER,           /* casterShip */
    SH_BOND_GUARD,            /* guardShip */
    SH_BOND_DEFENDER,         /* defenderShip */
    SH_BOND_SUPPORTER,        /* supporterShip */
    SH_BOND_SPECIALIST,       /* specialistShip */
    SH_BOND_LETHANIA,         /* lethaniaShip */
    SH_BOND_SKILLFUL,         /* skillfulShip */
    SH_BOND_DEPUT,            /* deputShip */
    SH_BOND_RAID,             /* raidShip */
    SH_BOND_EMPTY,            /* emptyShip */
    SH_BOND_SOLO,             /* soloShip */
    SH_BOND_SUNT,             /* suntShip */
    SH_BOND_COUNT
} ShBondId;

#define SH_BOND_BIT(id) (UINT64_C(1) << (unsigned int)(id))

typedef struct ShBondTierTable {
    int32_t tier_thresholds[4];
    int32_t tier_count;
    double base_atk_pct;
    double atk_per_layer;
    double base_def_pct;
    double def_per_layer;
    double base_hp_pct;
    double hp_per_layer;
    double base_aspd;
    double aspd_per_layer;
    double base_dmg_mul;
    double dmg_mul_per_layer;
    double ex_dmg_mul;           /* Kjerag vs cold/freeze */
    double ex_dmg_per_layer;
    double def_ignore_pct;
    double res_ignore_pct;
    double move_mul;
    double heal_dealt_mul;
    double cost_mul;
    double redeploy_mul;
    double shield_base;
    double shield_per_layer;
    double sp_recovery_flat;
    double sp_on_trigger;
    double ammo_base_pct;
    double ammo_per_layer;
    double base_prob;
    double prob_per_layer;
    int32_t max_free_respawn;    /* Aegir 5-tier default 3 */
    double block_cnt_bonus;
    double elem_taken_mul;
} ShBondTierTable;

typedef struct ShPlayerBondState {
    bool active;
    int32_t tier;                /* 0 = inactive, 1..3 = active tier index */
    int32_t count;               /* member count */
    int32_t layers;              /* live layers L */
} ShPlayerBondState;

typedef struct ShUnitContentMeta {
    uint64_t bond_mask;
    bool is_elite;
    bool is_ranged;
    int32_t tier;                /* operator tier 1..6 */
    int32_t base_chess_id;       /* for Dusk same-name detection */
    int32_t equip_count;         /* equipped item count (Victoria) */
    int32_t golden_equip_count;
    uint32_t hammer_mask;        /* bitmask of hammer types carried by this unit */
    double undying_until;        /* active Sturdy Hammer undying expiry */
    int32_t undying_deploy_seq;  /* deploy_seq when undying window started */
    int32_t hammer_lock_deploy;  /* deploy_seq whose lock was spent (-1 = none) */
    bool aegir_ko_spent;         /* true after unit's first unanswered KO */
} ShUnitContentMeta;

/* Revive & Fatal audit enums */
typedef enum ShReviveSource {
    SH_REVIVE_NONE = 0,
    SH_REVIVE_ITEM_RESPAWN = 1,  /* prio 13 */
    SH_REVIVE_BAND = 2,          /* prio 12 */
    SH_REVIVE_AEGIR = 3,         /* prio 11 */
    SH_REVIVE_UNYIELDING = 4     /* prio 10 */
} ShReviveSource;

typedef enum ShFatalSaver {
    SH_FATAL_NONE = 0,
    SH_FATAL_KNIGHT_VOW = 1,     /* prio 20 */
    SH_FATAL_UNDYING_HELD = 2,   /* prio -99 */
    SH_FATAL_ITEM_REVIVE = 3     /* prio -100 */
} ShFatalSaver;

/* Battle Items / Equips */
#define SH_ITEM_FLAG_STAT             (UINT32_C(1) << 0)
#define SH_ITEM_FLAG_KNIGHT_VOW       (UINT32_C(1) << 1)  /* fatal prio 20 */
#define SH_ITEM_FLAG_REVIVE_UNDYING   (UINT32_C(1) << 2)  /* fatal prio -100 + held -99 */
#define SH_ITEM_FLAG_M3_COCOON        (UINT32_C(1) << 3)  /* death prio 13 */
#define SH_ITEM_FLAG_FLAT_REDUCE      (UINT32_C(1) << 4)  /* hit prio -10 */
#define SH_ITEM_FLAG_STEAM_HEART      (UINT32_C(1) << 5)  /* scales with live allies, invalidated on deploy/death */
#define SH_ITEM_FLAG_SHIELD_ON_DEPLOY (UINT32_C(1) << 6)
#define SH_ITEM_FLAG_SP_ON_DEPLOY     (UINT32_C(1) << 7)
#define SH_ITEM_FLAG_SP_ON_ATTACK     (UINT32_C(1) << 8)
#define SH_ITEM_FLAG_ELEM_RIDER       (UINT32_C(1) << 9)

#define SH_HAMMER_BURN                (UINT32_C(1) << 0)
#define SH_HAMMER_UNDYING             (UINT32_C(1) << 1)
#define SH_HAMMER_ASPD                (UINT32_C(1) << 2)
#define SH_HAMMER_TREMBLE             (UINT32_C(1) << 3)

typedef struct ShItemSpec {
    int32_t item_id;
    uint32_t flags;
    bool is_golden;
    uint32_t hammer_bit;

    /* Stat modifiers */
    double atk_pct;
    double def_pct;
    double hp_pct;
    double aspd;
    double res_flat;
    double block_cnt;
    double range_extend;
    double dmg_mul;              /* 0 or 1 = neutral */
    double def_ignore_flat;
    double def_ignore_pct;
    double res_ignore_flat;
    double res_ignore_pct;
    double redeploy_mul;         /* 0 or 1 = neutral */
    double sp_recovery_flat;

    /* Fatal / Revive params */
    double undying_dur;          /* default 8.0 */
    int32_t respawn_charges;     /* M3 Cocoon charges (default 1) */
    bool knight_require_skill;   /* true: requires active skill (default true) */

    /* Flat reduction (hit prio -10) */
    double flat_dmg_reduce;

    /* Steam Heart live scaling */
    double steam_atk_per_ally;   /* ATK +% per live ally of player */
    double steam_aspd_per_ally;  /* ASPD per live ally of player */
    double steam_hp_per_ally;    /* HP +% per live ally of player */

    /* Shield / SP / Elemental rider */
    double deploy_shield;
    int32_t deploy_shield_hits;
    double deploy_sp;
    double attack_sp;
    ShElemId elem_id;
    double elem_dmg_scale;
    double elem_flat;
} ShItemSpec;

typedef struct ShItemGrant {
    bool active;
    int32_t grant_id;
    int32_t unit_slot;
    ShItemSpec spec;
    int32_t charges_left;
    int32_t last_steam_allies;
    uint32_t hook_ids[SH_CONTENT_MAX_SCOPE_HOOKS];
    int32_t hook_count;
    uint32_t sched_ids[SH_CONTENT_MAX_SCOPE_SCHEDS];
    int32_t sched_count;
    uint32_t buff_keys[SH_CONTENT_MAX_SCOPE_BUFFS];
    int32_t buff_count;
} ShItemGrant;

/* Garrisons */
typedef enum ShGarrisonKind {
    SH_GAR_NONE = 0,
    SH_GAR_ADD_BOND,             /* grants another garrison to target(s) */
    SH_GAR_LAYER_SKILL_START,    /* skillStart -> +layers */
    SH_GAR_LAYER_KILL,           /* kill (every check_cnt) -> +layers */
    SH_GAR_LAYER_DEATH,          /* death -> +layers */
    SH_GAR_LAYER_AMMO_USED,      /* ammoUsed -> +layers */
    SH_GAR_LAYER_STATUS_APPLIED, /* statusApplied (entered) -> +layers */
    SH_GAR_LAYER_DEPLOY,         /* deploy -> +layers */
    SH_GAR_WEAKNESS,             /* damageCalculate prio -10 adaptive phys/arts */
    SH_GAR_STAT_BY_BOND,         /* floor(L / divide_num) -> stat buff */
    SH_GAR_RESPAWN_BY_BOND       /* floor(L / divide_num) -> redeploy_mul */
} ShGarrisonKind;

typedef enum ShGarrisonGrantTarget {
    SH_GAR_TGT_FRONT = 0,
    SH_GAR_TGT_SELF_AND_FRONT = 1,
    SH_GAR_TGT_ALL_OWN = 2,
    SH_GAR_TGT_RIGHTMOST_ROW = 3
} ShGarrisonGrantTarget;

typedef struct ShGarrisonSpec {
    int32_t garrison_id;
    int32_t unit_slot;
    ShGarrisonKind kind;
    ShBondId bond_id;
    int32_t layer_amount;        /* layers added per trigger */
    int32_t check_cnt;           /* trigger every N events (default 1) */
    int32_t max_per_battle;      /* per-battle layer cap (0 = unlimited) */
    ShStatusId watch_status;     /* for SH_GAR_LAYER_STATUS_APPLIED */
    /* Stat-per-layer params */
    int32_t divide_num;          /* default 1 */
    double atk_pct_per_step;
    double def_pct_per_step;
    double hp_pct_per_step;
    double aspd_per_step;
    double respawn_per_step;     /* negative e.g. -0.015 */
    /* ADD_BOND grant params */
    ShGarrisonGrantTarget grant_target;
    int32_t grant_garrison_id;
    ShGarrisonKind grant_kind;
    ShBondId grant_bond_id;
    int32_t grant_layer_amount;
    int32_t grant_max_per_battle;
    /* Runtime */
    int32_t counter;
    int32_t added_total;
    int32_t last_steps;
} ShGarrisonSpec;

/* Bands */
typedef enum ShBandKind {
    SH_BAND_NONE = 0,
    SH_BAND_AMIYA,               /* active bond count -> ATK/HP */
    SH_BAND_ERMENGARDE,          /* death prio 12 revive (max_respawn_cnt) */
    SH_BAND_CLEMENSA,            /* bond member KO -> +tier layers */
    SH_BAND_EMPEROR,             /* every deploy stacks redeploy_mul */
    SH_BAND_MULBERRY,            /* rightmost column attacks roll hit shield */
    SH_BAND_HUMUS,               /* ground op skillEnd -> adjacent ally +SP */
    SH_BAND_KALISHA,             /* ally KO -> other allies stack ATK */
    SH_BAND_CHEN,                /* hit prio 5 weakness retype */
    SH_BAND_DUSK,                /* >=2 same base_chess_id -> ATK+ */
    SH_BAND_IOLETTA,             /* N elites -> elites ATK/HP scaled by N */
    SH_BAND_GENERIC_STAT         /* flat/pct IN_BATTLE buff */
} ShBandKind;

typedef struct ShBandSpec {
    ShBandKind kind;
    int32_t player_idx;
    int32_t max_respawn_cnt;     /* Ermengarde default 3 */
    ShBondId bond_id;            /* Clemensa */
    double atk_pct;
    double def_pct;
    double hp_pct;
    double aspd;
    double redeploy_mul;         /* Emperor per-deploy mul (e.g. 0.5) */
    double prob;                 /* Mulberry shield prob */
    double sp_amount;            /* Humus SP */
    int32_t max_stacks;          /* Kalisha cap (default 10) */
    int32_t bond_threshold;      /* Amiya threshold */
    /* Runtime */
    int32_t revives_used;
    int32_t kalisha_stacks;
} ShBandSpec;

/* Tactical Choices */
typedef enum ShChoiceKind {
    SH_CHOICE_NONE = 0,
    SH_CHOICE_OP_STAT,           /* operator stat/penetration buff */
    SH_CHOICE_RESPAWN_MUL,       /* char_respawntime_mul (optional same_row_min gate) */
    SH_CHOICE_ENEMY_SCALE,       /* enemy spawn scale/debuff by rank */
    SH_CHOICE_SELF_HEAL_ON_DMG,  /* heal damaged ally on every non-elem damage instance */
    SH_CHOICE_FLAWLESS           /* full-HP operators get ATK/DEF buff */
} ShChoiceKind;

typedef struct ShChoiceSpec {
    int32_t choice_id;
    int32_t player_idx;
    ShChoiceKind kind;
    int32_t same_row_min;        /* 0 = always on, >0 = requires row with >= N ops */
    bool prep_ok;                /* default true */
    /* Operator stat mods */
    double atk_pct;
    double def_pct;
    double hp_pct;
    double aspd;
    double def_ignore_flat;
    double def_ignore_pct;
    double res_ignore_flat;
    double res_ignore_pct;
    double dmg_mul;
    double redeploy_mul;
    /* Self-heal on damaged */
    double heal_value;
    /* Enemy scale mods */
    int32_t target_rank;         /* -1 = any, else ShEnemyRank */
    double enemy_atk_mul;
    double enemy_def_mul;
    double enemy_hp_mul;
    double enemy_res_mul;
    double enemy_move_mul;
    double enemy_aspd_add;
    /* Runtime */
    bool gate_passed;
} ShChoiceSpec;

/* Master Content Rules Context */
typedef struct ShContentRulesCtx {
    bool bonds_installed;
    bool items_installed;
    bool garrisons_installed;
    bool bands_installed;
    bool choices_installed;
    bool undying_held_hooked;
    bool steam_inval_hooked;

    ShBondTierTable bond_tables[SH_BOND_COUNT];
    ShPlayerBondState player_bonds[SH_MAX_PLAYERS][SH_BOND_COUNT];
    ShUnitContentMeta unit_meta[SH_MAX_UNITS];

    /* Core bond runtime state */
    int32_t aegir_revives_used[SH_MAX_PLAYERS];
    int32_t kazimierz_deploys[SH_MAX_PLAYERS];
    int32_t laterano_ammo_used[SH_MAX_PLAYERS];
    int32_t sargon_skill_stacks[SH_MAX_PLAYERS];
    bool yan_summoned[SH_MAX_PLAYERS];

    /* Battle item grants */
    ShItemGrant grants[SH_CONTENT_MAX_ITEMS];
    int32_t grant_count;
    int32_t next_grant_id;

    /* Garrisons */
    ShGarrisonSpec garrisons[SH_CONTENT_MAX_GARRISONS];
    int32_t garrison_count;

    /* Bands (1 per player) */
    ShBandSpec bands[SH_MAX_PLAYERS];

    /* Tactical choices */
    ShChoiceSpec choices[SH_CONTENT_MAX_CHOICES];
    int32_t choice_count;

    /* Revive & fatal execution audit log (for deterministic order verification) */
    ShReviveSource revive_log[SH_CONTENT_EVENT_LOG_CAP];
    int32_t revive_log_count;
    ShFatalSaver fatal_log[SH_CONTENT_EVENT_LOG_CAP];
    int32_t fatal_log_count;
    int32_t steam_recalc_count;
    int32_t weakness_switches;
    int32_t choice_heal_procs;
    double choice_heal_total;
    int32_t garrison_layer_gains;
} ShContentRulesCtx;

/* Lifecycle & configuration */
SH_API void sh_content_rules_init(ShContentRulesCtx *cr);
SH_API void sh_content_set_unit_meta(ShContentRulesCtx *cr, int32_t unit_slot,
                                     uint64_t bond_mask, bool is_elite, int32_t tier,
                                     int32_t base_chess_id, bool is_ranged);
SH_API void sh_content_set_bond_state(ShContentRulesCtx *cr, int32_t player_idx,
                                      ShBondId bond, bool active, int32_t tier,
                                      int32_t count, int32_t layers);
SH_API int32_t sh_content_add_bond_layers(ShBattle *b, ShContentRulesCtx *cr,
                                          int32_t player_idx, ShBondId bond,
                                          int32_t delta, int32_t source_slot,
                                          bool require_active);

/* Bonds */
SH_API void sh_content_install_bonds(ShBattle *b, ShContentRulesCtx *cr);

/* Battle Items (with disposable scopes) */
SH_API int32_t sh_content_equip_item(ShBattle *b, ShContentRulesCtx *cr,
                                     int32_t unit_slot, const ShItemSpec *spec);
SH_API bool sh_content_item_dispose(ShBattle *b, ShContentRulesCtx *cr, int32_t grant_id);
SH_API void sh_content_install_items(ShBattle *b, ShContentRulesCtx *cr);
SH_API bool sh_content_holds_undying(const ShBattle *b, const ShContentRulesCtx *cr, int32_t unit_slot);

/* Garrisons */
SH_API int32_t sh_content_add_garrison(ShContentRulesCtx *cr, const ShGarrisonSpec *spec);
SH_API void sh_content_install_garrisons(ShBattle *b, ShContentRulesCtx *cr);
SH_API ShDmgType sh_content_weakness_type(const ShBattle *b, int32_t src_slot, int32_t dst_slot,
                                          double amount, ShDmgType cur_type,
                                          double def_ign_flat, double def_ign_pct,
                                          double res_ign_flat, double res_ign_pct);

/* Bands & Tactical Choices */
SH_API void sh_content_set_band(ShContentRulesCtx *cr, int32_t player_idx, const ShBandSpec *spec);
SH_API void sh_content_install_bands(ShBattle *b, ShContentRulesCtx *cr);
SH_API int32_t sh_content_add_choice(ShContentRulesCtx *cr, const ShChoiceSpec *spec);
SH_API void sh_content_install_choices(ShBattle *b, ShContentRulesCtx *cr);

/* Helper: free instant redeploy for revive hooks */
SH_API bool sh_content_revive_unit_now(ShBattle *b, int32_t unit_slot);

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_CONTENT_RULES_H */
