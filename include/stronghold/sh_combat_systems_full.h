#ifndef STRONGHOLD_SH_COMBAT_SYSTEMS_FULL_H
#define STRONGHOLD_SH_COMBAT_SYSTEMS_FULL_H

#include "sh_sim.h"
#include "sh_hooks.h"
#include "sh_skills.h"
#include "sh_data.h"
#include "sh_mechanics.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Complete 1:1 Pure-C23 Combat Systems:
 *   - Core, Addon, Lethania & Regulation Bonds + Bond Timer View
 *   - Battle Items (all official item IDs, effect IDs, hammer runtime, lending)
 *   - IN_BATTLE Garrisons (standard + regulation payloads & range grids)
 *   - All 40 Official Bands & Regulation Command Marks
 *
 * Zero per-tick malloc: all runtime state lives in fixed-size pools inside
 * ShCombatSystemsCtx attached to ShBattle via ShHookBus.
 * ========================================================================= */

/* Pool Capacities */
#define SH_CSYS_MAX_BONDS           32
#define SH_CSYS_MAX_ITEM_GRANTS     256
#define SH_CSYS_MAX_GARRISONS       256
#define SH_CSYS_MAX_UNIT_ITEMS      8
#define SH_CSYS_MAX_BENCH_PIECES    32
#define SH_CSYS_MAX_CMD_MARKS       32
#define SH_CSYS_MAX_SAND_TILES      64
#define SH_CSYS_MAX_LETHANIA_SUMMON 32
#define SH_CSYS_MAX_GRANT_HOOKS     8
#define SH_CSYS_MAX_GRANT_SCHEDS    4
#define SH_CSYS_MAX_GRANT_BUFFS     12
#define SH_CSYS_EVENT_LOG_CAP       64
#define SH_CSYS_MAX_TIMER_ROWS      8
#define SH_CSYS_ID_LEN              48

/* Exact Hook Priorities (1:1 parity with Stronghold-Protocol) */
#define SH_CSYS_PRIO_ITEM_RESPAWN        13     /* SH_HOOK_DEATH: M3 Cocoon */
#define SH_CSYS_PRIO_BAND_REVIVE         12     /* SH_HOOK_DEATH: Ermengarde / cmd mark */
#define SH_CSYS_PRIO_AEGIR_REVIVE        11     /* SH_HOOK_DEATH: Aegir 5-tier */
#define SH_CSYS_PRIO_UNYIELDING_REVIVE   10     /* SH_HOOK_DEATH: Indomitable */
#define SH_CSYS_PRIO_BENCH_SWITCH        0      /* SH_HOOK_DEATH: Reg bench switch */

#define SH_CSYS_PRIO_KNIGHT_VOW          20     /* SH_HOOK_FATAL: Knight's Vow free undying */
#define SH_CSYS_PRIO_UNDYING_HELD        (-99)  /* SH_HOOK_FATAL: Active undying window */
#define SH_CSYS_PRIO_ITEM_REVIVE         (-100) /* SH_HOOK_FATAL: Sturdy Hammer lock */

#define SH_CSYS_PRIO_WEAKNESS_HIT        5      /* SH_HOOK_HIT: Dual-mode arm / Chen band */
#define SH_CSYS_PRIO_ITEM_FLAT_REDUCE    (-10)  /* SH_HOOK_HIT: Sea Trench flat reduction */
#define SH_CSYS_PRIO_WEAKNESS_CALC       (-10)  /* SH_HOOK_DAMAGE_CALCULATE: Chaos garrison */
#define SH_CSYS_PRIO_LATERANO_AMMO       (-10)  /* SH_HOOK_SKILL_START: Laterano ammo scaling */
#define SH_CSYS_PRIO_BOND_LAYERS         (-100) /* SH_HOOK_BOND_LAYERS_CHANGED: standing refresh */
#define SH_CSYS_PRIO_STEAD_REDIRECT      (-2000)/* SH_HOOK_HP_DAMAGE: Stead 40% redirect */

/* Damage / Emission Tag Bitmask (anti-recursion & exact PRTS classification) */
#define SH_CDMG_NONE                UINT32_C(0)
#define SH_CDMG_PROC_ITEM           (UINT32_C(1) << 0)
#define SH_CDMG_ADDITION            (UINT32_C(1) << 1)
#define SH_CDMG_DOT                 (UINT32_C(1) << 2)
#define SH_CDMG_PERIODIC            (UINT32_C(1) << 3)
#define SH_CDMG_SPLASH              (UINT32_C(1) << 4)
#define SH_CDMG_HP_LOSS             (UINT32_C(1) << 5)
#define SH_CDMG_SOURCELESS          (UINT32_C(1) << 6)
#define SH_CDMG_REGEN               (UINT32_C(1) << 7)
#define SH_CDMG_SELF_HEAL           (UINT32_C(1) << 8)
#define SH_CDMG_BOND_YAN            (UINT32_C(1) << 9)
#define SH_CDMG_BOND_SARGON         (UINT32_C(1) << 10)
#define SH_CDMG_BOND_SIRACUSA       (UINT32_C(1) << 11)
#define SH_CDMG_BOND_KAZIMIERZ      (UINT32_C(1) << 12)
#define SH_CDMG_BOND_STEAD_SHARE    (UINT32_C(1) << 13)
#define SH_CDMG_BOND_STEAD_THORN    (UINT32_C(1) << 14)
#define SH_CDMG_BOND_URSUS          (UINT32_C(1) << 15)
#define SH_CDMG_BOND_IBERIA         (UINT32_C(1) << 16)
#define SH_CDMG_BOND_ARCANE         (UINT32_C(1) << 17)
#define SH_CDMG_ARCANE_SILENCED     (UINT32_C(1) << 18)

#define SH_CDMG_ANY_BOND_MASK ( \
    SH_CDMG_BOND_YAN | SH_CDMG_BOND_SARGON | SH_CDMG_BOND_SIRACUSA | \
    SH_CDMG_BOND_KAZIMIERZ | SH_CDMG_BOND_STEAD_SHARE | SH_CDMG_BOND_STEAD_THORN | \
    SH_CDMG_BOND_URSUS | SH_CDMG_BOND_IBERIA | SH_CDMG_BOND_ARCANE )

/* Optional metadata struct callers may pass in ShHookCtx.user_data */
#define SH_CSYS_HOOK_META_MAGIC     UINT32_C(0x5348434D)

typedef enum ShCsysDeathReason {
    SH_CSYS_DEATH_KILLED = 0,
    SH_CSYS_DEATH_RETREAT = 1,
    SH_CSYS_DEATH_MERCHANT = 2,
    SH_CSYS_DEATH_RAID = 3,
    SH_CSYS_DEATH_FORCED_EXIT = 4,
    SH_CSYS_DEATH_FALLDOWN = 5
} ShCsysDeathReason;

typedef enum ShCsysLayerReason {
    SH_CSYS_LAYER_BOND = 0,
    SH_CSYS_LAYER_GARRISON = 1,
    SH_CSYS_LAYER_BAND = 2,
    SH_CSYS_LAYER_ITEM = 3
} ShCsysLayerReason;

typedef enum ShCsysReviveSource {
    SH_CSYS_REVIVE_NONE = 0,
    SH_CSYS_REVIVE_ITEM_RESPAWN = 1, /* prio 13: M3 Cocoon */
    SH_CSYS_REVIVE_BAND = 2,         /* prio 12: Ermengarde / command mark */
    SH_CSYS_REVIVE_AEGIR = 3,        /* prio 11: Aegir 5-tier */
    SH_CSYS_REVIVE_UNYIELDING = 4    /* prio 10: Indomitable */
} ShCsysReviveSource;

typedef enum ShCsysFatalSaver {
    SH_CSYS_FATAL_NONE = 0,
    SH_CSYS_FATAL_KNIGHT_VOW = 1,    /* prio 20 */
    SH_CSYS_FATAL_UNDYING_HELD = 2,  /* prio -99 */
    SH_CSYS_FATAL_ITEM_REVIVE = 3    /* prio -100 */
} ShCsysFatalSaver;

typedef struct ShCsysHookMeta {
    uint32_t magic;                  /* Must be SH_CSYS_HOOK_META_MAGIC */
    uint32_t dmg_flags;              /* SH_CDMG_* */
    ShCsysDeathReason death_reason;
    ShCsysLayerReason layer_reason;
    ShCsysReviveSource revived_by;
    int32_t bond_id_idx;             /* ShFullBondId for layer hooks */
    int32_t tile_r;                  /* Source tile for MaoWang (1-1 front check) */
    int32_t tile_c;
    bool has_tile;
    bool is_move;                    /* Deploy caused by tile move */
    ShSkillRuntime *skill_rt;        /* Optional attached skill runtime */
    int32_t ammo_left;               /* Optional ammo count for AMMO_USED / SKILL_START */
    int32_t ammo_max;
    int32_t target_slots[SH_MAX_BLOCKING];
    int32_t target_count;
} ShCsysHookMeta;

static inline void sh_csys_hook_meta_init(ShCsysHookMeta *m) {
    if (!m) return;
    m->magic = SH_CSYS_HOOK_META_MAGIC;
    m->dmg_flags = SH_CDMG_NONE;
    m->death_reason = SH_CSYS_DEATH_KILLED;
    m->layer_reason = SH_CSYS_LAYER_BOND;
    m->revived_by = SH_CSYS_REVIVE_NONE;
    m->bond_id_idx = -1;
    m->tile_r = -1;
    m->tile_c = -1;
    m->has_tile = false;
    m->is_move = false;
    m->skill_rt = NULL;
    m->ammo_left = 0;
    m->ammo_max = 0;
    m->target_count = 0;
}

/* =========================================================================
 * Part 1: Complete Bond Identifiers & Specifications
 * ========================================================================= */

typedef enum ShFullBondId {
    /* 8 Core Bonds */
    SH_FBOND_YAN = 0,          /* yanShip */
    SH_FBOND_SARGON,           /* sargonShip */
    SH_FBOND_VICTORIA,         /* victoriaShip */
    SH_FBOND_KJERAG,           /* kjeragShip */
    SH_FBOND_LATERANO,         /* lateranoShip */
    SH_FBOND_EGIR,             /* egirShip */
    SH_FBOND_SIRACUSA,         /* siracusaShip */
    SH_FBOND_KAZIMIERZ,        /* kazimierzShip */

    /* 15 Addon Bonds */
    SH_FBOND_PRECI,            /* preciShip */
    SH_FBOND_SWIFT,            /* swiftShip */
    SH_FBOND_SKILLFUL,         /* skillfulShip */
    SH_FBOND_ARCANE,           /* arcaneShip */
    SH_FBOND_STEAD,            /* steadShip */
    SH_FBOND_DEPUT,            /* deputShip */
    SH_FBOND_VISI,             /* visiShip (prep/meta) */
    SH_FBOND_MIRA,             /* miraShip (prep/meta) */
    SH_FBOND_INVEST,           /* investShip (prep/meta) */
    SH_FBOND_RAID,             /* raidShip */
    SH_FBOND_INDOM,            /* indomShip */
    SH_FBOND_MANI,             /* maniShip (Harmony: enjoys active core bonds) */
    SH_FBOND_EMPTY,            /* emptyShip */
    SH_FBOND_SOLO,             /* soloShip */
    SH_FBOND_SUNT,             /* suntShip */

    /* 4 Regulation Bonds (act3) */
    SH_FBOND_URSUS,            /* ursusShip */
    SH_FBOND_IBERIA,           /* iberiaShip */
    SH_FBOND_LETHANIA,         /* lethaniaShip */
    SH_FBOND_DOC,              /* docShip */

    SH_FBOND_COUNT
} ShFullBondId;

#define SH_FBOND_BIT(id) (UINT64_C(1) << (unsigned int)(id))

typedef enum ShBondVariant {
    SH_BOND_VAR_DEFAULT = 0,   /* Standard act2 (盟约) */
    SH_BOND_VAR_REGULATION = 1 /* Regulation act3 (规程 _2 / extra) */
} ShBondVariant;

typedef struct ShPlayerBondSpec {
    bool active;
    int32_t count;             /* distinct member count */
    int32_t tier;              /* 0=inactive, 1..3 */
    int32_t layers;            /* permanent layers */
    int32_t temp_layers;       /* in-battle temporary layers */
    ShBondVariant variant;     /* DEFAULT vs REGULATION (_2) */
} ShPlayerBondSpec;

/* HUD Bond Timer View row (exact port of bonds/timers.js) */
typedef struct ShBondTimerRow {
    char id[24];               /* sargon | siracusaAspd | siracusaStealth | siracusaAfter */
    int32_t count;
    double remaining;          /* rounded up to 0.1s */
} ShBondTimerRow;

/* =========================================================================
 * Part 2: Unit Metadata, Bench, Items, Garrisons & Bands Input Spec
 * ========================================================================= */

typedef struct ShCsysUnitSpec {
    int32_t unit_slot;
    uint64_t bond_mask;        /* SH_FBOND_BIT(...) */
    bool is_elite;
    bool is_ranged;            /* position === RANGED */
    bool is_enemy_record;      /* enemy-record ally (e.g. enemy_9012_acloon) */
    bool is_dollkeeper;
    bool carry_down_at_start;  /* unite carry.down forced-exit state */
    bool carry_restored_hp;    /* unite carry hpPct > 0 (skips second devour HP loss) */
    int32_t tier;              /* 1..6 */
    int32_t base_chess_id;     /* shared id for Dusk same-name detection */
    int32_t inventory_uid;     /* unique bench/field inventory uid */
    int32_t command_layer_cap_bonus;
    ShSkillRuntime *skill_rt;  /* optional attached ShSkillRuntime */
    uint32_t enemy_tags;       /* SH_ETAG_* for enemies (garrison check_tag) */
    /* Equipped item IDs on this unit */
    char item_ids[SH_CSYS_MAX_UNIT_ITEMS][SH_CSYS_ID_LEN];
    int32_t item_count;
    char give_bond_id[32];     /* for 变形同构体 (chess_item_6_09_e) */
} ShCsysUnitSpec;

typedef struct ShCsysBenchPiece {
    int32_t player_idx;
    int32_t slot_idx;          /* hand/bench index (higher = rightmost) */
    int32_t uid;               /* unique inventory uid */
    char chess_id[SH_CSYS_ID_LEN];
    uint64_t bond_mask;
    bool is_ranged;
    bool is_elite;
    int32_t tier;
    ShUnitBase base;
    ShAttackProfile profile;
} ShCsysBenchPiece;

/* Garrison specification (matches garrisons/battle.js & garrisons/regulation.js) */
typedef enum ShGarBondType {
    SH_GAR_BT_BY_ID = 0,
    SH_GAR_BT_SELF,
    SH_GAR_BT_ACTIVED_MAXSTACK,
    SH_GAR_BT_ALL_IN_RANGE
} ShGarBondType;

typedef enum ShGarAddType {
    SH_GAR_AT_BY_COUNT = 0,
    SH_GAR_AT_SAMEROW,
    SH_GAR_AT_CHARLEVEL
} ShGarAddType;

typedef enum ShGarCondType {
    SH_GAR_COND_NONE = 0,
    SH_GAR_COND_SAME_ROW,
    SH_GAR_COND_SAME_COL
} ShGarCondType;

typedef enum ShGarGrantScope {
    SH_GAR_GRANT_FRONT = 0,
    SH_GAR_GRANT_SELF_AND_FRONT,
    SH_GAR_GRANT_ALL_OWN,
    SH_GAR_GRANT_RIGHTMOST_ROW
} ShGarGrantScope;

typedef struct ShFullGarrisonSpec {
    char garrison_id[32];
    char effect_key[64];       /* exact effectKey from garrisons.json */
    int32_t unit_slot;
    bool is_trigger_buff;      /* garrison_type === 'garrison_trigger_buff' */
    bool is_payload;           /* child payload only invoked by parent */
    char child_garrison_id[32];
    char child_effect_key[64];

    /* Bond & amount targeting */
    ShGarBondType bond_type;
    uint64_t bond_mask;        /* bond_id list */
    uint64_t filter_bond_mask; /* check_bond_id / filter_bond_ids / switch_bond_id */
    bool filter_bond_by_self;
    ShGarAddType add_type;
    double add_count;          /* bond_add_count / bond_add_count_multi */
    int32_t check_cnt;         /* check_cnt / consume_count / kill_count */
    int32_t max_per_battle;    /* max_add_count_per_battle (0 = unlimited) */
    bool add_as_temp;          /* bond_add_as_tmp == 1 */
    double prob;               /* 0 or >= 1 -> 1.0 unless has_prob */
    bool has_prob;

    /* Conditions & range */
    ShGarCondType cond_type;
    int32_t cond_count;
    char range_id[16];         /* 0-1, 1-1, 1-5, x-5, x-4, b-4, x-1 */
    char bond_range_id[16];    /* for bond_allinrange (default b-4) */
    bool use_global_range;
    bool use_attack_range;
    bool exclude_self;

    /* Event-specific fields */
    bool include_ally_ops;     /* selfkillenemy with 我方干员 */
    bool on_doll_swap;         /* selfdead with 替身/傀儡 or Far Tooth */
    ShStatusId watch_status;   /* freeze (16), fear (33), etc. */
    bool check_bind;
    bool check_sluggish;
    uint32_t check_enemy_tag;  /* SH_ETAG_* for attack_enemy */
    ShElemId ep_elem_type;     /* for block_eprecoverspeed_inrange */

    /* Stat / scaling / payload numeric fields */
    double divide_num;         /* divide_num or denominator (default 1) */
    double atk;                /* atk / atk_base / GAIN_BUFF atkMul */
    double max_hp;             /* max_hp / GAIN_BUFF hpMul */
    double def;                /* def / GAIN_BUFF defMul */
    double aspd;               /* attack_speed / attack_speed_base */
    double hp_regen;           /* hp_recovery_per_sec */
    double sp_recovery;        /* sp_recovery_per_sec */
    double respawn_time;       /* respawn_time / remaining_respawn_time */
    bool respawn_is_ratio;
    bool respawn_to_attack_range;
    bool respawn_to_hand;
    double duration;           /* duration / attr_duration / slow_duration / cold */
    double damage_scale_per_stack;
    double extra_cnt;          /* extra_cnt / ex_bond_cnt */
    double extra_cnt_power;    /* ex_bond_cnt[power] */
    double sp_grant;           /* addsp_inrange sp */
    double hp_ratio;           /* recoverhp_enemy_abflag_inrange */
    double max_add;            /* bondstackmax flat */
    bool has_max_add;
    double max_factor;         /* bondstackmax factor */
    bool has_max_factor;
    double slow_numerator;     /* attackslow_inrange numerator */
    double ep_recover_speed;   /* ep_break_recover_speed_base */

    /* ADD_BOND grant spec */
    ShGarGrantScope grant_scope;
    int32_t grant_spec_idx;    /* index into spec->garrisons[] for template to copy, or -1 */
} ShFullGarrisonSpec;

/* Regulation Command Mark (bands/commands.js) */
typedef enum ShCmdMarkKind {
    SH_CMDMARK_NONE = 0,
    SH_CMDMARK_REVIVE,         /* act3autochess_band12_buff */
    SH_CMDMARK_SHIELD_ATK,     /* act1autochess_band17_buff */
    SH_CMDMARK_FEAR_TILE,      /* act3autochess_band19_buff */
    SH_CMDMARK_RESERVE_SWAP,   /* act3autochess_band22_buff */
    SH_CMDMARK_CHEST           /* enemy_9038_achest */
} ShCmdMarkKind;

typedef struct ShCmdMarkSpec {
    int32_t id;
    int32_t player_idx;
    ShCmdMarkKind kind;
    int32_t unit_slot;
    int32_t reserve_slot;
    int32_t row;
    int32_t col;
    int32_t max_respawn_cnt;
    bool start_dead;
    double prob;
    double fear_dur;
    int32_t coin_reward;
} ShCmdMarkSpec;

/* Per-Player Configuration */
typedef struct ShCsysPlayerSpec {
    char band_id[32];          /* e.g. "band_amiya", "band_ermengard", ... */
    bool has_amedic_team_grant;/* Touch retained team grant */
    bool is_standard_mode;     /* difficulty === FUNNY (band31) */
    bool is_regulation_mode;   /* act3 family */
    int32_t gained_chess_round;/* roundStats.gainedChess (天师古鼎) */
    bool disable_in_battle_layers; /* e.g. unite/boss field disables permanent layer gains */
    ShPlayerBondSpec bonds[SH_FBOND_COUNT];
    /* Optional generic attr_common_global_buff band override */
    bool has_generic_band_buff;
    bool generic_band_elite_only;
    double generic_band_atk;
    double generic_band_hp;
    double generic_band_aspd;
} ShCsysPlayerSpec;

struct ShCombatSystemsCtx;

/* Master Attachment Spec */
typedef struct ShCombatSystemsSpec {
    struct ShCombatSystemsCtx *ctx; /* Optional caller-owned storage (zero malloc) */
    ShCsysPlayerSpec players[SH_MAX_PLAYERS];
    ShCsysUnitSpec units[SH_MAX_ALLIES];
    int32_t unit_spec_count;
    ShFullGarrisonSpec garrisons[SH_CSYS_MAX_GARRISONS];
    int32_t garrison_count;
    ShCsysBenchPiece bench[SH_CSYS_MAX_BENCH_PIECES];
    int32_t bench_count;
    ShCmdMarkSpec cmd_marks[SH_CSYS_MAX_CMD_MARKS];
    int32_t cmd_mark_count;
    /* Touch map-char stage spawn tile (optional; default finds free tile) */
    bool has_map_char_pos;
    int32_t map_char_r;
    int32_t map_char_c;
} ShCombatSystemsSpec;

/* =========================================================================
 * Part 3: Fixed-Size Pool Runtime State (Zero Per-Tick Malloc)
 * ========================================================================= */

typedef enum ShHammerType {
    SH_HAM_BURN = 0,
    SH_HAM_UNDYING,
    SH_HAM_ASPD,
    SH_HAM_TREMBLE,
    SH_HAM_PALSY,
    SH_HAM_COUNT
} ShHammerType;

typedef struct ShCsysUnitRuntime {
    bool configured;
    uint64_t bond_mask;
    uint64_t emblem_bond_mask; /* granted by 变形同构体 */
    bool is_elite;
    bool is_ranged;
    bool is_enemy_record;
    bool is_dollkeeper;
    bool carry_down_at_start;
    bool carry_restored_hp;
    int32_t tier;
    int32_t base_chess_id;
    int32_t inventory_uid;
    int32_t command_layer_cap_bonus;
    ShSkillRuntime *skill_rt;
    uint32_t enemy_tags;

    /* Equipped item IDs */
    char item_ids[SH_CSYS_MAX_UNIT_ITEMS][SH_CSYS_ID_LEN];
    int32_t item_count;

    /* Siracusa stealth timer tracking */
    double sira_stealth_end;
    bool sira_stealth_was_on;

    /* Stead thorn cooldown */
    double stead_cd_at;

    /* Raid state */
    double raid_last_jump_at;
    int32_t raid_revive_seq;

    /* Indomitable state */
    double indom_last_at;
    bool indom_free_deploy;

    /* Sunt SP cost guard */
    bool sunt_sp_applied;

    /* Aegir KO & devour tracking */
    bool aegir_ko_spent;

    /* Hammer / Undying runtime */
    int32_t hammer_own[SH_HAM_COUNT];
    int32_t hammer_steam;
    bool hammer_regulation;
    bool hammer_hooked;
    double hammer_aspd_cur;
    double hammer_atk_cur;
    double hammer_burn_scale;
    double hammer_undying_dur;
    double hammer_aspd_val;
    double hammer_tremble_prob;
    double hammer_tremble_dur;
    double hammer_palsy_prob;
    double hammer_palsy_def_pen;
    double hammer_palsy_res_pen;
    double hammer_atk_per_hammer;
    int32_t hammer_lock_deploy_seq;
    double undying_until;
    int32_t undying_deploy_seq;
    bool has_undying_flag;

    /* Solvent enemy-record dedup */
    double solvent_at;

    /* Band Mulberry rightmost column mark & Kalisha stacks */
    bool mulberry_chosen;
    int32_t kalisha_stacks;

    /* Regulation per-unit bond state */
    double reg_kaz_window_until;
    double reg_sira_cd_until;
    double reg_arcane_res_acc;
    int32_t reg_iberia_stacks;
    double reg_iberia_until;
    double reg_iberia_atk;
    int32_t reg_iberia_slow;
    double reg_iberia_slow_until;
    bool reg_iberia_power;
    int32_t reg_iberia_src_slot;
    double reg_iberia_dot_acc;
    double reg_iberia_hit_cd;
    double reg_ursus_bleed_dmg;
    int32_t reg_ursus_bleed_ticks;
    int32_t reg_ursus_bleed_src;
    double reg_ursus_bleed_acc;

    /* Lethania summon / Kjerag giant AI state */
    bool is_lethania_note;
    bool is_lethania_chorus;
    bool is_kjerag_giant;
    bool is_yanyou;
    int32_t chorus_atk_sp;
    bool giant_sitting;
    double giant_quiet;
    double summon_bleed_ratio;
    double summon_bleed_acc;
    int32_t lethania_idle_r;
    int32_t lethania_idle_c;
    bool lethania_has_idle;
    bool lethania_had_enemies;

    /* Pending respawn timer cuts (regulation garrison) */
    double respawn_cut_flat;
    double respawn_cut_ratio;
    bool has_respawn_cut;
} ShCsysUnitRuntime;

typedef struct ShItemGrantRuntime {
    bool active;
    bool lent;
    int32_t grant_id;
    int32_t unit_slot;
    int32_t handler_idx;
    char item_id[SH_CSYS_ID_LEN];
    char base_key[SH_CSYS_ID_LEN];
    char effect_id[SH_CSYS_ID_LEN];
    double lend_until;
    uint32_t lend_sched_id;

    /* Per-grant runtime counters */
    int32_t stacks;
    int32_t deploy_seq;
    int32_t uses;
    bool flag_used;
    bool flag_combo;
    bool flag_doomed;
    double ready_at;
    double until;
    double bonus;
    int32_t seen_ally_ids[16];
    int32_t seen_ally_count;
    int32_t supp_got[SH_FBOND_COUNT];

    /* Disposable scope handles */
    uint32_t hooks[SH_CSYS_MAX_GRANT_HOOKS];
    int32_t hook_count;
    uint32_t scheds[SH_CSYS_MAX_GRANT_SCHEDS];
    int32_t sched_count;
    int32_t buff_slots[SH_CSYS_MAX_GRANT_BUFFS];
    uint32_t buff_keys[SH_CSYS_MAX_GRANT_BUFFS];
    int32_t buff_count;
} ShItemGrantRuntime;

typedef struct ShGarrisonRuntime {
    bool active;
    bool payload;
    bool stack_applied;
    bool doll_state;
    ShFullGarrisonSpec spec;
    int32_t granted_by_idx;
    int32_t cnt;
    int32_t cap;               /* <= 0 means unlimited */
    int32_t whole_used;
    int32_t per_bond_used[SH_FBOND_COUNT];
    int32_t last_k;
    double ep_rate;
    int32_t seen_enemy_ids[64];
    int32_t seen_enemy_count;
} ShGarrisonRuntime;

typedef struct ShSandTileEnemy {
    int32_t slot;
    int32_t unit_id;
    bool last_aura;
    double last_slow;
    double mag_acc;
    double mag2_acc;
} ShSandTileEnemy;

typedef struct ShPlayerBondStateFull {
    bool active;
    int32_t count;
    int32_t tier;
    int32_t layers;
    int32_t temp_layers;
    ShBondVariant variant;
} ShPlayerBondStateFull;

typedef struct ShPlayerCombatRuntime {
    ShCsysPlayerSpec spec;
    ShPlayerBondStateFull bonds[SH_FBOND_COUNT];

    /* Core bond state */
    int32_t laterano_ammo_used;
    double laterano_atk_bonus;
    int32_t aegir_revives_used;
    int32_t aegir_devour_batch[SH_MAX_ALLIES];
    int32_t aegir_devour_batch_cnt;
    int32_t sira_prd_n;
    double sira_prd_c;
    int32_t kaz_deploys;
    bool yan_summoned;
    int32_t yan_summon_count;
    int32_t kjerag_gusts;
    bool raid_milestone_done;

    /* Regulation Sargon sand tiles */
    int16_t sand_tiles[SH_CSYS_MAX_SAND_TILES];
    int32_t sand_tile_count;
    ShSandTileEnemy sand_tracked[32];
    int32_t sand_tracked_count;

    /* Regulation bench switch counters */
    int32_t reg_egir2_switches;
    bool bench_taken[SH_CSYS_MAX_BENCH_PIECES];

    /* Band runtime state */
    int32_t band_idx;
    int32_t band_revives_used;
    bool band_amedic_spawned;

    /* Steam Heart live field hammer cache */
    double field_hammer_at;
    uint32_t field_hammer_mask;

    /* Coalesced bond-layer refresh pending flags */
    uint64_t layer_refresh_pending;
} ShPlayerCombatRuntime;

typedef struct ShCmdMarkRuntime {
    ShCmdMarkSpec spec;
    bool active;
    bool used;
    bool touched;
    bool spawned;
    int32_t revives_left;
    int32_t chest_slot;
    int32_t feared_ids[64];
    int32_t feared_count;
} ShCmdMarkRuntime;

typedef struct ShCombatSystemsCtx {
    bool active;
    bool owns_bus;
    bool pool_allocated;
    bool battle_start_ran;
    bool bonds_attached;
    bool items_attached;
    bool garrisons_attached;
    bool bands_attached;

    ShBattle *battle;
    const ShDataStore *ds;
    ShHookBus *bus;
    ShHookBus owned_bus;

    /* Recursion-safe nested damage flag stack */
    uint32_t dmg_flag_stack[SH_MAX_HOOK_DEPTH];
    int32_t dmg_flag_depth;
    bool riot_spread_busy;
    int32_t egir_devour_passes;
    int32_t egir_devour_depth;

    /* Players, Units, Grants, Garrisons, Bench, Marks */
    ShPlayerCombatRuntime players[SH_MAX_PLAYERS];
    ShCsysUnitRuntime units[SH_MAX_UNITS];
    ShItemGrantRuntime grants[SH_CSYS_MAX_ITEM_GRANTS];
    int32_t grant_count;
    int32_t next_grant_id;

    ShGarrisonRuntime garrisons[SH_CSYS_MAX_GARRISONS];
    int32_t garrison_count;

    ShCsysBenchPiece bench[SH_CSYS_MAX_BENCH_PIECES];
    int32_t bench_count;

    ShCmdMarkRuntime cmd_marks[SH_CSYS_MAX_CMD_MARKS];
    int32_t cmd_mark_count;

    bool has_map_char_pos;
    int32_t map_char_r;
    int32_t map_char_c;

    /* Audit & Telemetry Counters (deterministic verification) */
    ShCsysReviveSource revive_log[SH_CSYS_EVENT_LOG_CAP];
    int32_t revive_log_count;
    ShCsysFatalSaver fatal_log[SH_CSYS_EVENT_LOG_CAP];
    int32_t fatal_log_count;

    uint32_t bonds_triggered;
    uint32_t items_triggered;
    uint32_t garrisons_triggered;
    uint32_t bands_triggered;
    uint32_t weakness_retypes;
    uint32_t shield_layers_added;
    uint32_t lend_grants_created;
    uint32_t raid_relocations;
    uint32_t yanyou_spawned;
    uint32_t lethania_spawned;
    uint32_t giant_spawned;
    uint32_t map_chars_spawned;
    uint32_t bench_switches;
    uint32_t devour_marks_resolved;
    uint32_t steam_cache_rebuilds;
    int32_t total_layer_gains;
    int32_t total_temp_layer_gains;
    int32_t chest_coins_awarded;
} ShCombatSystemsCtx;

/* =========================================================================
 * Part 4: Public API
 * ========================================================================= */

/* Spec & Context lifecycle */
SH_API void sh_combat_systems_spec_init(ShCombatSystemsSpec *spec);
SH_API void sh_combat_systems_ctx_init(ShCombatSystemsCtx *ctx);
SH_API void sh_combat_systems_full_detach(ShCombatSystemsCtx *ctx);

/* Unified attachment entrypoint */
SH_API ShCombatSystemsCtx *sh_combat_systems_full_attach(
    ShBattle *b, const ShDataStore *ds, const ShCombatSystemsSpec *spec);

/* Individual subsystem attachment entrypoints */
SH_API bool sh_bonds_full_attach(ShBattle *b, const ShDataStore *ds, ShCombatSystemsCtx *ctx);
SH_API bool sh_items_full_attach(ShBattle *b, const ShDataStore *ds, ShCombatSystemsCtx *ctx);
SH_API bool sh_garrisons_full_attach(ShBattle *b, const ShDataStore *ds, ShCombatSystemsCtx *ctx);
SH_API bool sh_bands_full_attach(ShBattle *b, const ShDataStore *ds, ShCombatSystemsCtx *ctx);

/* Registry introspection APIs */
SH_API int32_t sh_bonds_full_registered_count(void);
SH_API int32_t sh_bonds_full_id_from_name(const char *bond_id);
SH_API const char *sh_bonds_full_name_from_id(ShFullBondId id);

SH_API int32_t sh_items_full_registered_count(void);
SH_API bool sh_items_full_has_handler(const char *item_id);
SH_API int32_t sh_items_full_effect_handler_count(void);

SH_API int32_t sh_garrisons_full_registered_count(void);
SH_API bool sh_garrisons_full_has_handler(const char *effect_key);

SH_API int32_t sh_bands_full_registered_count(void);
SH_API bool sh_bands_full_has_handler(const char *band_id);
SH_API bool sh_bands_full_has_combat_trigger(const char *band_id);

/* Live Item Grant & Lending APIs */
SH_API int32_t sh_items_full_install_item(
    ShBattle *b, ShCombatSystemsCtx *ctx, int32_t unit_slot,
    const char *item_id, bool lent);
SH_API bool sh_items_full_dispose_grant(
    ShBattle *b, ShCombatSystemsCtx *ctx, int32_t grant_id);
SH_API int32_t sh_items_full_lend_effects(
    ShBattle *b, ShCombatSystemsCtx *ctx, int32_t from_slot, int32_t to_slot,
    int32_t max_tier, double duration);

/* Bond, Layer, Membership & Timer Helpers */
SH_API bool sh_csys_is_bond_member(const ShCombatSystemsCtx *ctx, int32_t unit_slot, ShFullBondId bond);
SH_API bool sh_csys_bond_active(const ShCombatSystemsCtx *ctx, int32_t player_idx, ShFullBondId bond);
SH_API int32_t sh_csys_bond_layers(const ShCombatSystemsCtx *ctx, int32_t player_idx, ShFullBondId bond);
SH_API int32_t sh_csys_active_bond_count(const ShCombatSystemsCtx *ctx, int32_t player_idx);
SH_API int32_t sh_csys_add_bond_layers(
    ShBattle *b, ShCombatSystemsCtx *ctx, int32_t player_idx, ShFullBondId bond,
    int32_t delta, int32_t source_slot, ShCsysLayerReason reason, bool require_active);
SH_API int32_t sh_csys_add_temp_layers(
    ShBattle *b, ShCombatSystemsCtx *ctx, int32_t player_idx, ShFullBondId bond, int32_t delta);
SH_API double sh_csys_prd_constant(double p);
SH_API int32_t sh_bonds_full_timer_view(
    const ShBattle *b, const ShCombatSystemsCtx *ctx, int32_t unit_slot,
    ShBondTimerRow *out_rows, int32_t max_rows);

/* Combat Primitives (hook-aware damage/heal/status/revive/weakness) */
SH_API bool sh_csys_carries_item(const ShCombatSystemsCtx *ctx, int32_t unit_slot, const char *base_key);
SH_API bool sh_csys_holds_undying(const ShBattle *b, const ShCombatSystemsCtx *ctx, int32_t unit_slot);
SH_API bool sh_csys_revive_now(ShBattle *b, ShCombatSystemsCtx *ctx, ShHookCtx *death_ctx, ShCsysReviveSource by);
SH_API ShDmgType sh_csys_weakness_retype(
    const ShBattle *b, int32_t src_slot, int32_t dst_slot,
    double amount, ShDmgType cur_type,
    double def_ign_flat, double def_ign_pct, double res_ign_flat, double res_ign_pct);
SH_API bool sh_csys_add_shield_layer(ShBattle *b, ShCombatSystemsCtx *ctx, int32_t target_slot, uint32_t key_hash, int32_t cap);
SH_API double sh_csys_ursus_temp_extra(const ShBattle *b, const ShCombatSystemsCtx *ctx, int32_t player_idx);
SH_API double sh_csys_deal_damage(
    ShBattle *b, ShCombatSystemsCtx *ctx, int32_t src_slot, int32_t dst_slot,
    double amount, ShDmgType type, uint32_t dmg_flags);
SH_API bool sh_csys_apply_status(
    ShBattle *b, ShCombatSystemsCtx *ctx, int32_t src_slot, int32_t dst_slot,
    ShStatusId status, double duration, double value);

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_COMBAT_SYSTEMS_FULL_H */
