#ifndef STRONGHOLD_SH_MATCH_RULES_H
#define STRONGHOLD_SH_MATCH_RULES_H

/* =========================================================================
 * sh_match_rules.h — Complete Stronghold Protocol Match Gameplay Rules
 *
 * Pure-C23, zero external dependencies, deterministic gameplay rules module:
 *   1. Real SP_DRAFT (机变) System (bounty/supply/shop/tactic, schedules,
 *      card draw, turn/concurrent draft, AI scoring, actual gameplay apply,
 *      personal bounty choice, and browser-exact m.public.sp JSON emitter)
 *   2. All 40 Official Bands (策略) Prep & Command Runtime (passive hooks,
 *      active g.bandCmd chains, upgrades, target resolution, replacement draft)
 *   3. All 115 Items Prep / Equip / Consumable / Art Effects, 变形同构体
 *      Bond-Granting Emblems, Bond Counting (调和/助力/独行), & Progress
 *   4. All 249 Garrisons (驻守/特质) Prep Triggers & Add-on Bond Meta
 *   5. 联防 (Unite) Dual-Player Shared Field + 最终攻势 / 隐藏 Boss
 *      (HiddenCore, SharedBossPool, CreditPool, HMAC-SHA256 Match Secret)
 *   6. 自选 DIY (ShDiyLoadout) & 补位 (ShStandInResolver)
 * ========================================================================= */

#include "stronghold/sh_types.h"
#include "stronghold/sh_rng.h"
#include "stronghold/sh_match.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Capacities & Constants
 * ========================================================================= */

#define SH_RULES_ID_MAX                 64
#define SH_RULES_NAME_MAX               96
#define SH_RULES_DESC_MAX               384
#define SH_RULES_STR_MAX                160

#define SH_RULES_MAX_BB                 20
#define SH_RULES_MAX_BUFFS              8
#define SH_RULES_MAX_BONDS              32
#define SH_RULES_MAX_BANDS              64
#define SH_RULES_MAX_ITEMS              256
#define SH_RULES_MAX_GARRISONS          320
#define SH_RULES_MAX_CHESS              384
#define SH_RULES_MAX_ENEMIES            320
#define SH_RULES_MAX_BOSSES             24
#define SH_RULES_MAX_MODES              16

#define SH_SP_MAX_FAMILIES              4
#define SH_SP_MAX_BOUNTY_CARDS          160
#define SH_SP_MAX_TACTIC_CARDS          64
#define SH_SP_MAX_DRAFT_CARDS           6
#define SH_SP_MAX_POOLS                 32
#define SH_SP_MAX_POOL_ITEMS            64
#define SH_SP_MAX_SCHEDULE_ROUNDS       16
#define SH_SP_MAX_BOUNTY_GROUPS         16
#define SH_SP_MAX_BOUNTY_GROUP_CARDS    16
#define SH_SP_PERSONAL_OFFER_SIZE       3
#define SH_SP_MULTI_ROUND_BATTLES       2

#define SH_RULES_MAX_COUNTERS           96
#define SH_RULES_MAX_EFFECTS            48
#define SH_RULES_MAX_BOUNTIES           16
#define SH_RULES_MAX_OFFERS             8
#define SH_RULES_MAX_OFFER_CARDS        6
#define SH_RULES_MAX_DISCOUNTS          8
#define SH_RULES_MAX_MARKS              24
#define SH_RULES_MAX_BOND_REFRESH       8
#define SH_RULES_MAX_DEVICE_OVERRIDES   32
#define SH_RULES_MAX_DISPATCH_DEPTH     6

#define SH_BAND_MAX_SKILLS              8
#define SH_BAND_MAX_COMMAND_TARGETS     64
#define SH_BAND_MAX_COMMAND_DRAFTS      4

#define SH_UNITE_COL_OFFSET             8
#define SH_UNITE_MAX_HELPERS            2
#define SH_UNITE_RECT_C0                0
#define SH_UNITE_RECT_C1                20
#define SH_UNITE_MAX_LEAKS              128
#define SH_UNITE_MAX_UNITS              64
#define SH_UNITE_DEFAULT_LP_CAP         10

#define SH_BOSS_MID_COL                 10.0 /* (0 + 20) / 2 */
#define SH_BOSS_OVERTIME_HUMAN_SEC      120.0
#define SH_BOSS_OVERTIME_AI_SEC         150.0
#define SH_BOSS_OVERTIME_DRAIN_PER_SEC  1.0
#define SH_BOSS_HIT_STEP_COUNT          3
#define SH_HIDDEN_CORE_SINGLE_DEFAULT   350
#define SH_HIDDEN_CORE_MULTI_DEFAULT    1200
#define SH_HIDDEN_CORE_MIN_LP_EXCL      1
#define SH_BOND_LAYER_CAP               999

#define SH_DIY_MAX_SLOTS                16
#define SH_DIY_MAX_PROTOS               24
#define SH_DIY_MAX_OWNED_POOL           128
#define SH_DIY_MAX_EXCLUDED             16
#define SH_DIY_MAX_OPERATORS            160
#define SH_DIY_MAX_UNITS                128
#define SH_DIY_MAX_FORMS_PER_UNIT       6
#define SH_DIY_MAX_SKILLS_PER_FORM      4
#define SH_DIY_MAX_MODS_PER_FORM        6
#define SH_DIY_MAX_TOKENS_PER_FORM      6
#define SH_DIY_BENCH_SIZE               2
#define SH_DIY_MAX_PICKS                24
#define SH_STANDIN_MAX_DROPPED          64

#define SH_SECRET_BYTES                 32
#define SH_SECRET_HEX_LEN               64

/* =========================================================================
 * Common Blackboard & Effect Buff Representation
 * ========================================================================= */

typedef struct ShRuleBbNum {
    char   key[48];
    double val;
} ShRuleBbNum;

typedef struct ShRuleBbStr {
    char key[48];
    char val[SH_RULES_STR_MAX];
} ShRuleBbStr;

typedef struct ShRuleBuff {
    char        key[80];
    ShRuleBbNum bb[SH_RULES_MAX_BB];
    int32_t     bb_count;
    ShRuleBbStr bb_str[SH_RULES_MAX_BB];
    int32_t     bb_str_count;
} ShRuleBuff;

/* =========================================================================
 * Section 1: SP_DRAFT (机变) Catalog & Runtime State
 * ========================================================================= */

typedef enum ShSpFamily {
    SH_SP_FAMILY_BOUNTY = 0,
    SH_SP_FAMILY_SUPPLY = 1,
    SH_SP_FAMILY_SHOP   = 2,
    SH_SP_FAMILY_TACTIC = 3
} ShSpFamily;

typedef enum ShSpCardKind {
    SH_SP_CARD_NONE   = 0,
    SH_SP_CARD_BOUNTY = 1,
    SH_SP_CARD_ITEM   = 2,
    SH_SP_CARD_TACTIC = 3
} ShSpCardKind;

typedef enum ShSpPayoutKind {
    SH_SP_PAYOUT_KILL    = 0,
    SH_SP_PAYOUT_PERFECT = 1
} ShSpPayoutKind;

typedef enum ShSpTacticKind {
    SH_SP_TACTIC_ALLY        = 0,
    SH_SP_TACTIC_ENEMY_DEBUF = 1,
    SH_SP_TACTIC_TERRAIN     = 2
} ShSpTacticKind;

typedef enum ShSpBountyPoolKind {
    SH_SP_BOUNTY_INITIAL = 0,
    SH_SP_BOUNTY_BOSS    = 1,
    SH_SP_BOUNTY_HUNTER  = 2
} ShSpBountyPoolKind;

typedef struct ShSpFamilyDef {
    ShSpFamily family;
    char       key[16];
    char       name[SH_RULES_NAME_MAX];
    char       desc[SH_RULES_DESC_MAX];
} ShSpFamilyDef;

typedef struct ShSpBountyDef {
    char           effect_id[SH_RULES_ID_MAX];
    char           name[SH_RULES_NAME_MAX];
    char           desc[SH_RULES_DESC_MAX];
    char           desc_raw[SH_RULES_DESC_MAX];
    char           enemy_key[SH_RULES_ID_MAX];
    int32_t        tier;
    int32_t        coin;
    ShSpPayoutKind payout;
    int32_t        rounds;
    int32_t        count;
    int32_t        series;
    bool           multi_round;
    bool           draft;
    int8_t         draft_pool; /* -1 = any, else ShSpBountyPoolKind */
} ShSpBountyDef;

typedef struct ShSpTacticDef {
    char           effect_id[SH_RULES_ID_MAX];
    char           name[SH_RULES_NAME_MAX];
    char           desc[SH_RULES_DESC_MAX];
    char           stage_id[SH_RULES_ID_MAX];
    ShSpTacticKind tactic_kind;
    bool           team;
    ShRuleBuff     buffs[SH_RULES_MAX_BUFFS];
    int32_t        buff_count;
} ShSpTacticDef;

typedef struct ShSpPoolDef {
    char    id[SH_RULES_ID_MAX];
    uint8_t kind; /* 1 = chess, 2 = equip */
    bool    golden;
    int32_t tier;     /* 0 = none */
    int32_t min_tier; /* default 1 */
    int32_t max_tier; /* 0 = shopLevel, else 1..6 */
    bool    max_tier_is_shop_level;
    char    bond[32];
    int32_t tiers[6];
    int32_t tier_count;
    char    items[SH_SP_MAX_POOL_ITEMS][SH_RULES_ID_MAX];
    double  weights[SH_SP_MAX_POOL_ITEMS];
    double  golden_weights[SH_SP_MAX_POOL_ITEMS];
    int32_t item_count;
    bool    has_weights;
    bool    has_golden_weights;
    char    also[8][SH_RULES_ID_MAX];
    int32_t also_count;
} ShSpPoolDef;

typedef struct ShSpScheduleRound {
    int32_t round;
    double  family_weight[SH_SP_MAX_FAMILIES];
    int32_t cards;
    int32_t supply_lo;
    int32_t supply_hi;
    int8_t  bounty_draft; /* -1 = infer from round, else ShSpBountyPoolKind */
    char    event_ids[SH_SP_MAX_FAMILIES][SH_RULES_ID_MAX];
} ShSpScheduleRound;

typedef struct ShSpModeSchedule {
    char              mode_id[SH_RULES_ID_MAX];
    bool              is_solo;
    int32_t           round_count;
    ShSpScheduleRound rounds[SH_SP_MAX_SCHEDULE_ROUNDS];
} ShSpModeSchedule;

typedef struct ShSpBountyGroup {
    char    card_ids[SH_SP_MAX_BOUNTY_GROUP_CARDS][SH_RULES_ID_MAX];
    double  weights[SH_SP_MAX_BOUNTY_GROUP_CARDS];
    int32_t card_count;
    int32_t seen_count;
    int32_t open_count;
} ShSpBountyGroup;

typedef struct ShSpBountyDraftSpec {
    bool            valid;
    bool            pick_by_seen; /* true='seen', false='slot' */
    int32_t         count;        /* default 6 */
    int32_t         slots;
    int32_t         group_count;
    ShSpBountyGroup groups[SH_SP_MAX_BOUNTY_GROUPS];
} ShSpBountyDraftSpec;

typedef struct ShSpShopSlotSpec {
    double tier_weight[7]; /* 1..6 */
    double coin_weight;
} ShSpShopSlotSpec;

typedef struct ShSpShopDraftSpec {
    bool             valid;
    int32_t          rounds[8];
    int32_t          round_count;
    ShSpShopSlotSpec slots[SH_SP_MAX_DRAFT_CARDS];
    int32_t          slot_count;
    char             coin_item_id[SH_RULES_ID_MAX];
    char             weight_ids[32][SH_RULES_ID_MAX];
    double           weight_vals[32];
    int32_t          weight_count;
} ShSpShopDraftSpec;

typedef struct ShSpTacticDraftSpec {
    bool    valid;
    int32_t rounds[8];
    int32_t round_count;
    bool    ally_only;
    char    weight_ids[32][SH_RULES_ID_MAX];
    double  weight_vals[32];
    int32_t weight_count;
} ShSpTacticDraftSpec;

typedef struct ShSpDraftCatalog {
    ShSpFamilyDef       families[SH_SP_MAX_FAMILIES];
    ShSpBountyDef       bounties[SH_SP_MAX_BOUNTY_CARDS];
    int32_t             bounty_count;
    ShSpTacticDef       tactics[SH_SP_MAX_TACTIC_CARDS];
    int32_t             tactic_count;
    ShSpPoolDef         pools[SH_SP_MAX_POOLS];
    int32_t             pool_count;
    ShSpModeSchedule    schedules[SH_RULES_MAX_MODES];
    int32_t             schedule_count;
    ShSpBountyDraftSpec bounty_drafts[3]; /* initial, boss, hunter */
    ShSpShopDraftSpec   shop_draft;
    ShSpTacticDraftSpec tactic_draft;
} ShSpDraftCatalog;

typedef struct ShSpDraftCard {
    int32_t        idx;
    ShSpFamily     family;
    ShSpCardKind   kind;
    char           id[SH_RULES_ID_MAX];
    char           name[SH_RULES_NAME_MAX];
    char           desc[SH_RULES_DESC_MAX];
    char           desc_raw[SH_RULES_DESC_MAX];
    int32_t        tier;         /* <= 0 means null in JSON */
    int32_t        price;        /* 0 for item cards */
    /* Bounty fields */
    int32_t        coin;
    ShSpPayoutKind payout;
    int32_t        rounds;
    char           enemy_key[SH_RULES_ID_MAX];
    int32_t        count;
    /* Tactic fields */
    bool           team;
    ShSpTacticKind tactic_kind;
    /* Runtime pick status */
    int32_t        picked_by;    /* -1 if untaken, else seat index */
    bool           sold_out;
} ShSpDraftCard;

typedef struct ShSpDraftState {
    bool          active;
    bool          done;
    bool          untimed;
    bool          concurrent;
    bool          allow_repeat;
    int32_t       round;
    ShSpFamily    family;
    char          family_key[16];
    char          name[SH_RULES_NAME_MAX];
    char          desc[SH_RULES_DESC_MAX];
    char          event_id[SH_RULES_ID_MAX];
    ShSpDraftCard cards[SH_SP_MAX_DRAFT_CARDS];
    int32_t       card_count;
    int32_t       order[SH_MAX_PLAYER_CAPACITY]; /* seat indices in pick order */
    int32_t       order_count;
    int32_t       idx;                           /* current turn index into order[] */
    int32_t       picks[SH_MAX_PLAYER_CAPACITY]; /* seat -> picked card idx, -1 = none */
    int32_t       taken[SH_SP_MAX_DRAFT_CARDS];  /* card idx -> first picker seat, -1 = none */
    int64_t       turn_deadline_ms;
} ShSpDraftState;

typedef struct ShPersonalBountyChoice {
    bool          active;
    char          id[SH_RULES_ID_MAX];
    int32_t       round;
    char          source_item_id[SH_RULES_ID_MAX];
    ShSpDraftCard cards[SH_SP_PERSONAL_OFFER_SIZE];
    int32_t       card_count;
} ShPersonalBountyChoice;

/* =========================================================================
 * Section 2: Bands (策略) & Active Band Commands
 * ========================================================================= */

typedef enum ShBandSkillType {
    SH_BAND_SKILL_NONE    = 0,
    SH_BAND_SKILL_ACTIVE  = 1,
    SH_BAND_SKILL_PASSIVE = 2
} ShBandSkillType;

typedef enum ShBandAvailType {
    SH_BAND_AVAIL_UNLIMITED   = 0,
    SH_BAND_AVAIL_ROUND_RESET = 1,
    SH_BAND_AVAIL_ALL_LIMIT   = 2,
    SH_BAND_AVAIL_COOLDOWN    = 3
} ShBandAvailType;

typedef enum ShBandTargetType {
    SH_BAND_TGT_NO_TARGET    = 0,
    SH_BAND_TGT_COMMON_CHESS = 1,
    SH_BAND_TGT_SHOP_SLOT    = 2,
    SH_BAND_TGT_MAP_TILE     = 3
} ShBandTargetType;

typedef struct ShBandSkillDef {
    char             effect_id[SH_RULES_ID_MAX];
    char             next_effect_id[SH_RULES_ID_MAX];
    char             unlock_type[48];
    char             unlock_param_a[32];
    int32_t          unlock_param_b;
    ShBandSkillType  type;
    ShBandAvailType  avail_type;
    int32_t          avail_count;
    int32_t          cost;
    ShBandTargetType target_type;
    char             target_filter[32];
    char             target_tip[64];
    bool             unusable_at_special_recruit;
    char             desc[SH_RULES_DESC_MAX];
    char             desc_raw[SH_RULES_DESC_MAX];
    ShRuleBuff       buffs[SH_RULES_MAX_BUFFS];
    int32_t          buff_count;
} ShBandSkillDef;

typedef struct ShBandRuleDef {
    char           band_id[SH_RULES_ID_MAX];
    char           name[SH_RULES_NAME_MAX];
    char           icon_id[SH_RULES_ID_MAX];
    char           effect_id[SH_RULES_ID_MAX];
    char           effect_name[SH_RULES_NAME_MAX];
    char           desc[SH_RULES_DESC_MAX];
    int32_t        total_hp;
    ShRuleBuff     buffs[SH_RULES_MAX_BUFFS];
    int32_t        buff_count;
    ShBandSkillDef skills[SH_BAND_MAX_SKILLS];
    int32_t        skill_count;
} ShBandRuleDef;

typedef struct ShBandCommandRecord {
    char    effect_id[SH_RULES_ID_MAX];
    int32_t current_cost;
    int32_t used;
    int32_t round;
    int32_t ready_round;
    int32_t total_used;
} ShBandCommandRecord;

typedef struct ShBandCommandDraft {
    char    id[SH_RULES_ID_MAX];
    char    choice_id[32];
    char    cards[3][SH_RULES_ID_MAX];
    int32_t card_count;
} ShBandCommandDraft;

typedef struct ShBandCommandTarget {
    uint32_t uid;
    int32_t  slot;
    int32_t  row;
    int32_t  col;
} ShBandCommandTarget;

typedef struct ShBandCommandState {
    bool                active;
    bool                swapped;
    char                band_id[SH_RULES_ID_MAX];
    char                current_effect_id[SH_RULES_ID_MAX];
    ShBandCommandRecord records[SH_BAND_MAX_SKILLS * 2];
    int32_t             record_count;
    ShBandCommandDraft  drafts[SH_BAND_MAX_COMMAND_DRAFTS];
    int32_t             draft_count;
} ShBandCommandState;

/* =========================================================================
 * Section 3: Items, Consumables, Progress & Bond Emblems
 * ========================================================================= */

typedef enum ShItemCategory {
    SH_ITEM_CAT_BATTLE_STAT   = 0,
    SH_ITEM_CAT_CONSUMABLE    = 1,
    SH_ITEM_CAT_EQUIP_PASSIVE = 2,
    SH_ITEM_CAT_ART_MAGIC     = 3,
    SH_ITEM_CAT_MORPH_EMBLEM  = 4
} ShItemCategory;

typedef struct ShItemRuleDef {
    char           id[SH_RULES_ID_MAX];
    char           item_key[SH_RULES_ID_MAX]; /* without _a / _b */
    char           base_id[SH_RULES_ID_MAX];
    char           golden_id[SH_RULES_ID_MAX];
    char           name[SH_RULES_NAME_MAX];
    char           desc[SH_RULES_DESC_MAX];
    char           item_type[16]; /* "EQUIP" or "MAGIC" */
    char           give_bond_id[32];
    int32_t        tier;
    int32_t        price;
    bool           is_golden;
    bool           hide_in_shop;
    bool           can_give_bond; /* 变形同构体 */
    ShItemCategory category;
    ShRuleBuff     buffs[SH_RULES_MAX_BUFFS];
    int32_t        buff_count;
} ShItemRuleDef;

typedef struct ShItemProgress {
    bool    has_progress;
    int32_t current;
    int32_t total;
} ShItemProgress;

/* =========================================================================
 * Section 4: Garrisons (驻守/特质) & Bonds Catalog Metadata
 * ========================================================================= */

typedef enum ShGarrisonEvent {
    SH_GAR_EV_IN_BATTLE         = 0,
    SH_GAR_EV_SERVER_GAIN       = 1,
    SH_GAR_EV_SERVER_PREP_START = 2,
    SH_GAR_EV_SERVER_PREP_FIN   = 3,
    SH_GAR_EV_SERVER_CHESS_SOLD = 4,
    SH_GAR_EV_SERVER_PRICE      = 5,
    SH_GAR_EV_SERVER_REFRESH    = 6,
    SH_GAR_EV_SERVER_BATTLE_FIN = 7
} ShGarrisonEvent;

typedef struct ShGarrisonRuleDef {
    char            garrison_id[32];
    char            effect_key[64];
    ShGarrisonEvent event_type;
    bool            require_active;
    bool            in_board_only;
    char            desc[SH_RULES_DESC_MAX];
    ShRuleBbNum     bb[SH_RULES_MAX_BB];
    int32_t         bb_count;
    ShRuleBbStr     bb_str[SH_RULES_MAX_BB];
    int32_t         bb_str_count;
} ShGarrisonRuleDef;

typedef struct ShBondRuleDef {
    char            bond_id[32];
    char            name[SH_RULES_NAME_MAX];
    char            effect_id[SH_RULES_ID_MAX];
    bool            is_core;
    bool            no_stack;
    bool            downward;   /* 独行 soloShip */
    int32_t         max_count;
    ShBondCountMode count_mode;
    int32_t         thresholds[4];
    int32_t         threshold_count;
    ShRuleBuff      buffs[SH_RULES_MAX_BUFFS];
    int32_t         buff_count;
} ShBondRuleDef;

typedef struct ShChessRuleDef {
    char    chess_id[SH_RULES_ID_MAX];
    char    base_id[SH_RULES_ID_MAX];
    char    golden_id[SH_RULES_ID_MAX];
    char    char_id[SH_RULES_ID_MAX];
    char    name[SH_RULES_NAME_MAX];
    char    chess_type[16]; /* "NORMAL" | "PRESET" | "DIY" */
    int32_t tier;
    int32_t price;
    int32_t sell_price;
    bool    is_golden;
    bool    is_diy;
    bool    is_hidden;
    int32_t status_phase;
    int32_t status_level;
    int32_t status_skill_level;
    int32_t status_equip_level;
    char    bond_ids[6][32];
    int32_t bond_count;
    char    garrison_ids[4][32];
    int32_t garrison_count;
    /* Stand-in backup mapping */
    bool    has_backup;
    char    backup_char_id[SH_RULES_ID_MAX];
    int32_t backup_skill_index;
    char    backup_uni_equip_id[SH_RULES_ID_MAX];
} ShChessRuleDef;

typedef struct ShBossRuleDef {
    char   boss_id[32];
    char   enemy_key[SH_RULES_ID_MAX];
    char   name[SH_RULES_NAME_MAX];
    bool   hidden;
    int32_t lpr;
    double blood_point[4]; /* [0]=FUNNY, [1]=NORMAL, [2]=HARD, [3]=ABYSS */
} ShBossRuleDef;

/* =========================================================================
 * Section 5: 联防 (ShUniteField), 隐藏 Boss (ShHiddenCore) & Match Secret
 * ========================================================================= */

typedef struct ShUniteLeakRecord {
    char    enemy_key[SH_RULES_ID_MAX];
    int32_t source_seat;
    int32_t lpr;
    int32_t bounty_coins;
    int32_t bounty_owner_seat; /* -1 if none */
    double  hp_mul;
    double  atk_mul;
    bool    counted;
    bool    unite_runtime; /* split child / summon born in unite: never bills LP */
    double  spawn_time;
    char    tag[24];
} ShUniteLeakRecord;

typedef struct ShUniteUnitEndState {
    uint32_t uid;
    bool     is_token;
    bool     alive;
    double   hp_pct; /* [0..1] */
    double   sp;     /* >= 0 */
} ShUniteUnitEndState;

typedef struct ShUniteNormalResult {
    int32_t             seat;
    bool                perfect;
    bool                synthetic;
    ShUniteLeakRecord   leaked[32];
    int32_t             leaked_count;
    ShUniteUnitEndState units_end[SH_MATCH_BOARD_SLOTS];
    int32_t             units_end_count;
    int32_t             pending_layer_gains[SH_RULES_MAX_BONDS];
    int32_t             temp_layer_gains[SH_RULES_MAX_BONDS];
} ShUniteNormalResult;

typedef struct ShUniteHelperMetrics {
    int32_t seat;
    int32_t units;        /* board operators (downed included) */
    bool    active;       /* >= 1 active bond */
    int32_t active_bonds; /* count of active bonds */
    int32_t layers;       /* sum of active bond layers (+ capped pending) */
    int32_t standing;     /* alive operators at end of own combat */
    bool    bot_controlled;
} ShUniteHelperMetrics;

typedef struct ShUnitePlan {
    bool              valid;
    int32_t           unite_round; /* 1 (normal) or 2 (expanded relay) */
    int32_t           helper_seats[SH_UNITE_MAX_HELPERS];
    int32_t           helper_count;
    int32_t           leaker_seats[SH_MAX_PLAYER_CAPACITY];
    int32_t           leaker_count;
    ShUniteLeakRecord leaked[SH_UNITE_MAX_LEAKS];
    int32_t           leaked_count;
    int32_t           not_reentered[SH_MAX_PLAYER_CAPACITY];
    int32_t           relay_candidates[SH_MAX_PLAYER_CAPACITY];
    int32_t           relay_candidate_count;
} ShUnitePlan;

typedef struct ShUniteCarryState {
    bool   down;   /* knocked out at end of normal combat -> forced exit */
    bool   is_token;
    double hp_pct; /* [0..1] */
    double sp;
} ShUniteCarryState;

typedef struct ShUniteFieldUnit {
    uint32_t          uid;
    int32_t           owner_seat;
    int16_t           chess_idx;
    uint8_t           star;
    uint8_t           dir;
    int8_t            orig_r;
    int8_t            orig_c;
    int8_t            field_r;
    int8_t            field_c; /* orig_c + col_offset (8 for right helper in 2-helper unite) */
    int16_t           items[SH_MATCH_MAX_EQUIP];
    uint8_t           item_count;
    ShUniteCarryState carry;
} ShUniteFieldUnit;

typedef struct ShUniteField {
    bool             active;
    int32_t          helper_count;
    int32_t          helper_seats[SH_UNITE_MAX_HELPERS];
    int32_t          helper_col_offset[SH_UNITE_MAX_HELPERS]; /* [0]=8, [1]=0 for 2 helpers; [0]=0 for 1 */
    char             wave_template_id[64];                    /* act1autochess_escaped_single / _multi */
    bool             layer_gains_enabled;                     /* always false in unite */
    int32_t          helper_layers[SH_UNITE_MAX_HELPERS][SH_RULES_MAX_BONDS];
    uint32_t         helper_active_bond_mask[SH_UNITE_MAX_HELPERS];
    ShUniteFieldUnit units[SH_UNITE_MAX_UNITS];
    int32_t          unit_count;
    ShUniteLeakRecord spawns[SH_UNITE_MAX_LEAKS];
    int32_t          spawn_count;
    double           time_limit_sec;
} ShUniteField;

typedef struct ShUniteSettlement {
    int32_t lp_loss[SH_MAX_PLAYER_CAPACITY];     /* capped at lp_cap */
    int32_t raw_survivors[SH_MAX_PLAYER_CAPACITY];
    int32_t bounty_gold[SH_MAX_PLAYER_CAPACITY]; /* paid to killer helper */
    int32_t total_survivors;
    bool    all_stopped;
} ShUniteSettlement;

typedef struct ShBossPlacement {
    int32_t row;
    int32_t col;
    uint8_t dir; /* ShDir */
} ShBossPlacement;

typedef struct ShBossPair {
    int32_t seats[2];
    int32_t count;    /* 1 (solo _s) or 2 (pair L/R) */
    char    field_id[16];
} ShBossPair;

typedef struct ShSharedBossPool {
    double  max_hp;
    double  hp;
    double  by_player[SH_MAX_PLAYER_CAPACITY];
    double  unowned;
    uint8_t hit_steps_emitted[SH_MAX_PLAYER_CAPACITY]; /* bit 0=20%, bit 1=50%, bit 2=80% */
} ShSharedBossPool;

typedef struct ShCreditPool {
    ShSharedBossPool *pool;
    double            acked;
    double            cum;
} ShCreditPool;

typedef struct ShHiddenCore {
    bool             configured;
    bool             is_solo;
    bool             experimental;
    bool             has_ai_teammate;
    bool             layer_gains_enabled;
    int32_t          difficulty;           /* 0=FUNNY, 1=NORMAL, 2=HARD, 3=ABYSS */
    int32_t          boss_round;           /* 14 (or 9 solo FUNNY) */
    int32_t          hidden_round;         /* 15 (0 = disabled) */
    int32_t          single_threshold;     /* 350 */
    int32_t          multi_threshold;      /* 1200 */
    int32_t          min_team_lp_exclusive;/* 1 (need >= 2) */
    int32_t          team_lp;
    int32_t          team_max_lp;
    int32_t          frozen_layer_sum;     /* frozen at end of boss round prep */
    double           overtime_after_sec;   /* 120.0 human-only, 150.0 with AI */
    double           overtime_drain_per_sec;
    bool             final_assault_won;
    bool             unlocked;
    bool             hidden_active;
    bool             hidden_won;
    char             boss_id[32];
    char             hidden_boss_id[32];
    ShSharedBossPool pool;
    ShBossPair       pairs[SH_MAX_PLAYER_CAPACITY];
    int32_t          pair_count;
} ShHiddenCore;

typedef struct ShMatchSecret {
    uint8_t bytes[SH_SECRET_BYTES];
    char    hex[SH_SECRET_HEX_LEN + 1];
} ShMatchSecret;

/* =========================================================================
 * Section 6: 自选 DIY (ShDiyLoadout) & 补位 (ShStandInResolver)
 * ========================================================================= */

typedef struct ShUnitStatsLite {
    double  max_hp;
    double  atk;
    double  def;
    double  res;
    double  bat;
    double  aspd;
    double  move_speed;
    double  respawn_time;
    double  sp_recovery;
    int32_t cost;
    int32_t block_cnt;
} ShUnitStatsLite;

typedef struct ShBackupSkillDef {
    int32_t index;
    char    name[SH_RULES_NAME_MAX];
    char    override_token_key[SH_RULES_ID_MAX];
} ShBackupSkillDef;

typedef struct ShBackupModuleDef {
    char            uni_equip_id[SH_RULES_ID_MAX];
    char            type_name[32];
    ShUnitStatsLite attr_delta; /* additive module stats */
} ShBackupModuleDef;

typedef struct ShBackupFormDef {
    char              status_key[32]; /* "phase/level/skillLevel/equipLevel" */
    ShUnitStatsLite   stats;
    char              dmg_type[16];
    bool              can_hit_fly;
    bool              place_on_ranged;
    ShBackupSkillDef  skills[SH_DIY_MAX_SKILLS_PER_FORM];
    int32_t           skill_count;
    ShBackupModuleDef modules[SH_DIY_MAX_MODS_PER_FORM];
    int32_t           module_count;
    char              tokens[SH_DIY_MAX_TOKENS_PER_FORM][SH_RULES_ID_MAX];
    int32_t           token_count;
} ShBackupFormDef;

typedef struct ShBackupUnitDef {
    char            char_id[SH_RULES_ID_MAX];
    char            name[SH_RULES_NAME_MAX];
    char            profession[24];
    char            sub_profession[32];
    char            position[16]; /* "MELEE" | "RANGED" */
    int32_t         rarity;
    ShBackupFormDef forms[SH_DIY_MAX_FORMS_PER_UNIT];
    int32_t         form_count;
} ShBackupUnitDef;

typedef struct ShDiySlotDef {
    char    base_id[SH_RULES_ID_MAX];
    char    golden_id[SH_RULES_ID_MAX];
    int32_t tier;
    int32_t shop_level;
} ShDiySlotDef;

typedef struct ShDiyLockedSel {
    char    char_id[SH_RULES_ID_MAX];
    int32_t tier;
    int32_t skill_index;
    char    uni_equip_id[SH_RULES_ID_MAX]; /* empty = none */
} ShDiyLockedSel;

typedef struct ShDiyOperatorDef {
    char    char_id[SH_RULES_ID_MAX];
    char    name[SH_RULES_NAME_MAX];
    int32_t rarity;
    char    bond_ids[4][32];
    int32_t bond_count;
} ShDiyOperatorDef;

typedef struct ShDiyCatalog {
    ShDiySlotDef     slots[SH_DIY_MAX_SLOTS];
    int32_t          slot_count;
    char             proto_t5[SH_DIY_MAX_PROTOS][SH_RULES_ID_MAX];
    int32_t          proto_t5_count;
    char             proto_t6[SH_DIY_MAX_PROTOS][SH_RULES_ID_MAX];
    int32_t          proto_t6_count;
    ShDiyLockedSel   locked[SH_DIY_MAX_PROTOS * 2];
    int32_t          locked_count;
    char             owned_pool[SH_DIY_MAX_OWNED_POOL][SH_RULES_ID_MAX];
    int32_t          owned_pool_count;
    char             excluded_collab[SH_DIY_MAX_EXCLUDED][SH_RULES_ID_MAX];
    int32_t          excluded_collab_count;
    ShDiyOperatorDef operators[SH_DIY_MAX_OPERATORS];
    int32_t          operator_count;
    ShBackupUnitDef  units[SH_DIY_MAX_UNITS];
    int32_t          unit_count;
} ShDiyCatalog;

typedef struct ShDiyPick {
    char    slot_key[SH_RULES_ID_MAX]; /* e.g. "chess_char_5_diy1_a" or "diyBench_5_1" */
    char    char_id[SH_RULES_ID_MAX];
    int32_t skill_index;               /* -1 = omitted (prototype default) */
    char    uni_equip_id[SH_RULES_ID_MAX]; /* "" or "none" = none */
} ShDiyPick;

typedef struct ShDiyLoadout {
    ShDiyPick picks[SH_DIY_MAX_PICKS];
    int32_t   pick_count;
    bool      collab_enabled;
} ShDiyLoadout;

typedef struct ShStandInResolver {
    char    dropped_chess[SH_STANDIN_MAX_DROPPED][SH_RULES_ID_MAX];
    int32_t dropped_count;
} ShStandInResolver;

typedef struct ShResolvedUnitRecord {
    bool            valid;
    bool            is_diy;
    bool            is_diy_proto;
    bool            is_stand_in;
    bool            is_golden;
    char            chess_id[SH_RULES_ID_MAX];
    char            base_id[SH_RULES_ID_MAX];
    char            golden_id[SH_RULES_ID_MAX];
    char            diy_for[SH_RULES_ID_MAX];      /* base slot id when is_diy */
    char            stand_in_for[SH_RULES_ID_MAX]; /* original operator charId when is_stand_in */
    char            char_id[SH_RULES_ID_MAX];
    char            name[SH_RULES_NAME_MAX];
    char            profession[24];
    char            position[16];
    int32_t         tier;
    int32_t         price;
    int32_t         sell_price;
    int32_t         skill_index;
    char            uni_equip_id[SH_RULES_ID_MAX];
    bool            module_active;
    ShUnitStatsLite stats;
    char            bond_ids[6][32];
    int32_t         bond_count;
    char            garrison_ids[4][32];
    int32_t         garrison_count;
    char            tokens[SH_DIY_MAX_TOKENS_PER_FORM][SH_RULES_ID_MAX];
    int32_t         token_count;
} ShResolvedUnitRecord;

/* =========================================================================
 * Master Rules Catalog & Per-Match Rules Runtime
 * ========================================================================= */

typedef struct ShMatchRulesCatalog {
    ShSpDraftCatalog  sp;
    ShBandRuleDef     bands[SH_RULES_MAX_BANDS];
    int32_t           band_count;
    ShItemRuleDef     items[SH_RULES_MAX_ITEMS];
    int32_t           item_count;
    ShGarrisonRuleDef garrisons[SH_RULES_MAX_GARRISONS];
    int32_t           garrison_count;
    ShBondRuleDef     bonds[SH_RULES_MAX_BONDS];
    int32_t           bond_count;
    ShChessRuleDef    chess[SH_RULES_MAX_CHESS];
    int32_t           chess_count;
    ShBossRuleDef     bosses[SH_RULES_MAX_BOSSES];
    int32_t           boss_count;
    char              enemy_keys[SH_RULES_MAX_ENEMIES][SH_RULES_ID_MAX];
    int32_t           enemy_count;
    ShDiyCatalog      diy;
    bool              regulation_layers;
    int32_t           lp_cap_per_round;
} ShMatchRulesCatalog;

typedef struct ShRuleCounter {
    char    key[64];
    int32_t val;
} ShRuleCounter;

typedef struct ShRuleEffectRef {
    uint32_t id;
    char     key[80];
    char     name[SH_RULES_NAME_MAX];
    bool     battle;
    bool     after_elimination;
    int32_t  counter;
    int32_t  param_int;
    int32_t  target_seat;
    char     param_str[SH_RULES_ID_MAX];
    /* Battle modifier summary (for choice / band battle effects) */
    double   ally_atk_pct;
    double   ally_def_pct;
    double   ally_hp_pct;
    double   ally_respawn_mul;
    double   ally_heal_on_dmg;
    double   enemy_atk_mul;
    double   enemy_def_add;
    double   enemy_res_add;
    double   enemy_hp_mul;
} ShRuleEffectRef;

typedef struct ShActiveBounty {
    uint32_t       id;
    ShSpDraftCard  card;
    int32_t        rounds_left;
} ShActiveBounty;

typedef struct ShRuleOffer {
    uint8_t kind; /* 1 = chess, 2 = item */
    char    source[48];
    char    ids[SH_RULES_MAX_OFFER_CARDS][SH_RULES_ID_MAX];
    int32_t count;
    int32_t picks_left;
    int32_t tier;
} ShRuleOffer;

typedef struct ShCommandDiscount {
    int32_t remaining;
    int32_t amount;
} ShCommandDiscount;

typedef struct ShCommandMark {
    uint32_t id;
    int32_t  round;
    uint32_t uid;
    int32_t  row;
    int32_t  col;
    char     tag[64];
    char     enemy_id[SH_RULES_ID_MAX];
    char     item_id[SH_RULES_ID_MAX];
    char     event_type[32];
    int32_t  count;
    int32_t  coin;
    int32_t  heal_seat;
    int32_t  heal_amount;
    int32_t  layer_cap_bonus;
    bool     persistent;
    bool     prep_applied;
} ShCommandMark;

typedef struct ShBondRefreshCharge {
    char    bond_id[32];
    int32_t count;
} ShBondRefreshCharge;

typedef struct ShDeviceOverride {
    char alias[64];
    bool active;
} ShDeviceOverride;

typedef struct ShPieceMetaState {
    uint32_t uid;
    int32_t  sell_price_override; /* -1 = none */
    int32_t  sell_bonus;
    bool     sell_fixed;
    int32_t  refresh_round;
    int32_t  refresh_witnessed;
} ShPieceMetaState;

typedef struct ShRulesSeatState {
    char                   band_id[SH_RULES_ID_MAX];
    ShBandCommandState     command;
    int32_t                pending_funds;
    int32_t                special_refresh_charges;
    bool                   special_refresh_flag;
    bool                   morph_pairing_plus;

    /* Per-round statistics */
    int32_t                round_spent;
    int32_t                round_refreshes;
    int32_t                round_gained_chess;
    int32_t                round_sold_chess;
    int32_t                total_gold_spent;
    int32_t                prep_ended_round;

    /* Bonds & layers (indexed by catalog->bonds[]) */
    int32_t                layers[SH_RULES_MAX_BONDS];
    int32_t                temp_layers[SH_RULES_MAX_BONDS];
    int32_t                bond_count_bonus[SH_RULES_MAX_BONDS];
    int32_t                bond_counts[SH_RULES_MAX_BONDS];
    int32_t                bond_tiers[SH_RULES_MAX_BONDS];
    uint32_t               bond_active_mask;
    uint32_t               bond_harmony_mask;

    /* Counters, effects, bounties, offers, discounts, marks, devices */
    ShRuleCounter          counters[SH_RULES_MAX_COUNTERS];
    int32_t                counter_count;
    ShRuleEffectRef        effects[SH_RULES_MAX_EFFECTS];
    int32_t                effect_count;
    ShActiveBounty         bounties[SH_RULES_MAX_BOUNTIES];
    int32_t                bounty_count;
    ShPersonalBountyChoice personal_choice;
    ShRuleOffer            offers[SH_RULES_MAX_OFFERS];
    int32_t                offer_count;
    ShCommandDiscount      discounts[SH_RULES_MAX_DISCOUNTS];
    int32_t                discount_count;
    ShCommandMark          marks[SH_RULES_MAX_MARKS];
    int32_t                mark_count;
    ShBondRefreshCharge    bond_refreshes[SH_RULES_MAX_BOND_REFRESH];
    int32_t                bond_refresh_count;
    ShDeviceOverride       devices[SH_RULES_MAX_DEVICE_OVERRIDES];
    int32_t                device_count;
    ShPieceMetaState       piece_meta[SH_MATCH_BOARD_SLOTS + SH_MATCH_HAND_SLOTS];
    int32_t                piece_meta_count;

    /* DIY & Stand-in per seat */
    ShDiyLoadout           diy;
    ShStandInResolver      standin;
} ShRulesSeatState;

/* Typed aliases matching architectural naming */
typedef struct ShMatchRulesRuntime ShBandMetaRuntime;
typedef struct ShMatchRulesRuntime ShItemMetaRuntime;
typedef struct ShMatchRulesRuntime ShGarrisonMetaRuntime;

typedef struct ShMatchRulesRuntime {
    const ShMatchRulesCatalog *catalog;
    ShMatchState              *match;
    ShRng                      rng_draft;
    ShRng                      rng_meta;
    ShMatchSecret              secret;

    char                       mode_id[SH_RULES_ID_MAX];
    char                       stage_id[SH_RULES_ID_MAX];
    bool                       is_solo;
    bool                       layer_cap_off;
    bool                       unite_humans_first;
    bool                       capacity_experiment;
    uint32_t                   static_inactive_bond_mask;

    /* Mapping between ShMatchState compact chess/item indices and catalog indices */
    int16_t                    chess_idx_to_cat[SH_MAX_CHESS_DEFS];
    int16_t                    item_idx_to_cat[SH_MAX_ITEM_DEFS];
    int16_t                    cat_to_chess_idx[SH_RULES_MAX_CHESS];
    int16_t                    cat_to_item_idx[SH_RULES_MAX_ITEMS];

    int32_t                    dispatch_depth;
    uint32_t                   next_effect_uid;

    ShSpDraftState             sp;
    ShUnitePlan                unite_plan;
    ShUniteField               unite_field;
    ShHiddenCore               hidden_core;
    ShRulesSeatState           seats[SH_MAX_PLAYER_CAPACITY];

    /* Telemetry for verification & diagnostics */
    int32_t                    band_triggers;
    int32_t                    item_triggers;
    int32_t                    garrison_triggers;
    int32_t                    sp_cards_applied;
} ShMatchRulesRuntime;

/* =========================================================================
 * Hook Types & Event Payload
 * ========================================================================= */

typedef enum ShRuleHook {
    SH_RHOOK_ROUND_START   = 0,
    SH_RHOOK_INCOME        = 1,
    SH_RHOOK_PREP_START    = 2,
    SH_RHOOK_PREP_END      = 3,
    SH_RHOOK_GAIN          = 4,
    SH_RHOOK_SOLD          = 5,
    SH_RHOOK_REFRESH       = 6,
    SH_RHOOK_PRICE         = 7,
    SH_RHOOK_BUY           = 8,
    SH_RHOOK_SPEND         = 9,
    SH_RHOOK_MERGE         = 10,
    SH_RHOOK_LEVEL_UP      = 11,
    SH_RHOOK_BATTLE_RESULT = 12,
    SH_RHOOK_LAYERS        = 13,
    SH_RHOOK_ACTIVE_BONDS  = 14
} ShRuleHook;

typedef struct ShRuleEvent {
    int32_t  round;
    int32_t  income;          /* mutable in INCOME */
    int32_t  price;           /* mutable in PRICE */
    int32_t  gain;            /* mutable in SOLD */
    int32_t  amount;          /* SPEND amount */
    int32_t  level;           /* LEVEL_UP new level */
    uint8_t  kind;            /* ShPieceKind (CHESS / ITEM) */
    uint32_t piece_uid;       /* GAIN / SOLD / MERGE / BUY piece */
    int16_t  def_idx;         /* chess_idx or item_idx */
    int32_t  slot_idx;        /* SHOP slot index */
    int32_t  bond_idx;        /* LAYERS bond index */
    int32_t  alive_ops_end;   /* BATTLE_RESULT living operators */
    bool     trigger;         /* true for re-triggered garrison */
    bool     keep_item;       /* set by onEquip when item stays equipped */
    int32_t  error_code;      /* 0 = OK, < 0 = ShMatchErr */
} ShRuleEvent;

/* =========================================================================
 * Catalog Load & Initialization API
 * ========================================================================= */

/* Heap-allocate and initialize a catalog with complete embedded canonical defaults
 * (all 4 SP families, canonical bounty/tactic/supply/shop cards, all 40 official bands,
 * key consumable/stat/emblem items, SERVER_* garrisons, 10 bosses, and core DIY/standIn). */
SH_API ShMatchRulesCatalog *sh_match_rules_catalog_create_default(void);

/* Load full official Stronghold Protocol JSON tables from `data_dir`
 * (choices.json, effects.json, bands.json, items.json, garrisons.json, bonds.json,
 * chess.json, bosses.json, config.json, enemies.json, backups.json).
 * Falls back gracefully to defaults for any missing optional file. */
SH_API ShMatchRulesCatalog *sh_match_rules_catalog_load_dir(const char *data_dir);

SH_API void sh_match_rules_catalog_destroy(ShMatchRulesCatalog *cat);

/* Catalog O(N)/direct lookup helpers (return index >= 0, or -1 if not found) */
SH_API int32_t sh_rules_find_band(const ShMatchRulesCatalog *cat, const char *band_id);
SH_API int32_t sh_rules_find_item(const ShMatchRulesCatalog *cat, const char *item_id);
SH_API int32_t sh_rules_find_garrison(const ShMatchRulesCatalog *cat, const char *garrison_id);
SH_API int32_t sh_rules_find_bond(const ShMatchRulesCatalog *cat, const char *bond_id);
SH_API int32_t sh_rules_find_chess(const ShMatchRulesCatalog *cat, const char *chess_id);
SH_API int32_t sh_rules_find_boss(const ShMatchRulesCatalog *cat, const char *boss_id);
SH_API int32_t sh_rules_find_pool(const ShMatchRulesCatalog *cat, const char *pool_id);
SH_API int32_t sh_rules_find_bounty(const ShMatchRulesCatalog *cat, const char *effect_id);
SH_API int32_t sh_rules_find_tactic(const ShMatchRulesCatalog *cat, const char *effect_id);

/* =========================================================================
 * Runtime Lifecycle & Helpers
 * ========================================================================= */

SH_API ShMatchRulesRuntime *sh_match_rules_runtime_create(
    const ShMatchRulesCatalog *catalog,
    ShMatchState *match,
    uint32_t seed,
    const char *mode_id,
    const char *stage_id);

SH_API void sh_match_rules_runtime_destroy(ShMatchRulesRuntime *rt);

/* Bind ShMatchState compact chess/item indices to catalog ids (optional; identity by default). */
SH_API void sh_match_rules_bind_chess(ShMatchRulesRuntime *rt, int32_t match_chess_idx, const char *chess_id);
SH_API void sh_match_rules_bind_item(ShMatchRulesRuntime *rt, int32_t match_item_idx, const char *item_id);

/* Set a seat's chosen band (updates ShMatchPlayer.hp to band->total_hp and initializes command chain). */
SH_API bool sh_match_rules_set_band(ShMatchRulesRuntime *rt, int32_t seat, const char *band_id);

/* Counter & layer helpers */
SH_API int32_t sh_rules_counter_get(const ShMatchRulesRuntime *rt, int32_t seat, const char *key);
SH_API int32_t sh_rules_counter_set(ShMatchRulesRuntime *rt, int32_t seat, const char *key, int32_t val);
SH_API int32_t sh_rules_counter_inc(ShMatchRulesRuntime *rt, int32_t seat, const char *key, int32_t delta);
SH_API int32_t sh_rules_add_layers(ShMatchRulesRuntime *rt, int32_t seat, const char *bond_id,
                                   int32_t delta, bool require_active);

/* =========================================================================
 * Section 1 API: SP_DRAFT (机变)
 * ========================================================================= */

/* Rewrite multi-round bounty battle count (MULTI_ROUND_BOUNTY_BATTLES = 2). */
SH_API int32_t sh_sp_bounty_battles(const ShSpBountyDef *b);

/* Generate and start an SP_DRAFT round. Returns true if a draft opened. */
SH_API bool sh_sp_draft_enter(ShMatchRulesRuntime *rt, int32_t round,
                              bool untimed, bool concurrent, bool humans_first);

/* Returns seat whose turn it is, or -1 if concurrent / finished. */
SH_API int32_t sh_sp_draft_turn(const ShSpDraftState *sp);
SH_API bool    sh_sp_draft_pending(const ShMatchRulesRuntime *rt, int32_t seat);
SH_API bool    sh_sp_draft_card_available(const ShMatchRulesRuntime *rt, int32_t card_idx, int32_t seat);

/* Score a card for AI selection and pick the best available card index (-1 if none). */
SH_API double  sh_sp_draft_ai_score_card(const ShMatchRulesRuntime *rt, int32_t seat, const ShSpDraftCard *card);
SH_API int32_t sh_sp_draft_ai_pick(const ShMatchRulesRuntime *rt, int32_t seat);

/* Validate & execute a seat's SP_DRAFT card pick (applies actual gameplay effects). */
SH_API ShMatchErr sh_sp_draft_pick(ShMatchRulesRuntime *rt, int32_t seat, int32_t card_idx);

/* Directly apply a card's gameplay effects to `seat` (and alive teammates if card->team). */
SH_API bool sh_sp_draft_apply_card(ShMatchRulesRuntime *rt, int32_t seat, const ShSpDraftCard *card);

/* Personal bounty choice (教鞭): offer up to 3 training cards & confirm pick. */
SH_API ShMatchErr sh_sp_offer_bounty_choice(ShMatchRulesRuntime *rt, int32_t seat, const char *source_item_id);
SH_API ShMatchErr sh_sp_pick_personal_choice(ShMatchRulesRuntime *rt, int32_t seat,
                                             int32_t idx, const char *choice_id);

/* Emit browser-exact m.public.sp JSON object into `buf` (snprintf semantics).
 * `player_id_strs` may be NULL (defaults to "p1", "p2", ...). */
SH_API size_t sh_match_rules_emit_sp_draft_json(
    const ShMatchRulesRuntime *rt,
    const char *const *player_id_strs,
    char *buf,
    size_t cap);

/* =========================================================================
 * Section 2 API: Bands (40 Official Strategies) & Active Band Commands
 * ========================================================================= */

/* Dispatch a lifecycle hook for a seat across global -> band -> bonds -> garrisons -> items -> effects. */
SH_API void sh_match_rules_dispatch(ShMatchRulesRuntime *rt, int32_t seat, ShRuleHook hook, ShRuleEvent *ev);

/* Dispatch afterElimination effects (e.g. 信标 gift) for an eliminated seat on ROUND_START. */
SH_API void sh_match_rules_dispatch_eliminated(ShMatchRulesRuntime *rt, int32_t seat, ShRuleHook hook);

/* Band-only dispatch & command API */
SH_API bool       sh_band_keeps_funds(const ShMatchRulesRuntime *rt, int32_t seat);
SH_API void       sh_band_sync_command(ShMatchRulesRuntime *rt, int32_t seat);
SH_API void       sh_band_begin_command_prep(ShMatchRulesRuntime *rt, int32_t seat);
SH_API int32_t    sh_band_command_targets(const ShMatchRulesRuntime *rt, int32_t seat,
                                          ShBandCommandTarget *out_targets, int32_t max_targets);
SH_API ShMatchErr sh_band_use_command(ShMatchRulesRuntime *rt, int32_t seat,
                                      const char *effect_id, const ShBandCommandTarget *target);
SH_API bool       sh_band_open_skill_change_draft(ShMatchRulesRuntime *rt, int32_t seat, const char *choice_id);
SH_API ShMatchErr sh_band_pick_command_draft(ShMatchRulesRuntime *rt, int32_t seat,
                                             const char *draft_id, int32_t idx);
SH_API size_t     sh_band_emit_command_json(const ShMatchRulesRuntime *rt, int32_t seat, bool gated,
                                            char *buf, size_t cap);
SH_API size_t     sh_band_emit_command_draft_json(const ShMatchRulesRuntime *rt, int32_t seat,
                                                  char *buf, size_t cap);

/* =========================================================================
 * Section 3 API: Items, Consumables, Progress Counters & Bond Emblems
 * ========================================================================= */

/* Classify an item rule definition (consumable / equip_passive / art / morph / battle_stat). */
SH_API ShItemCategory sh_item_meta_classify(const ShItemRuleDef *def);

/* Execute item equip/consume effect on target chess unit `target_uid`.
 * Sets `ev->keep_item = true` if the item stays equipped; otherwise consumable is destroyed. */
SH_API ShMatchErr sh_item_meta_on_equip(ShMatchRulesRuntime *rt, int32_t seat,
                                        const char *item_id, uint32_t item_uid,
                                        uint32_t target_uid, ShRuleEvent *ev);

/* Execute MAGIC Art item (画卷 / 教鞭 / 神秘顾客) targeting `target_uid`. */
SH_API ShMatchErr sh_item_meta_on_art(ShMatchRulesRuntime *rt, int32_t seat,
                                      const char *item_id, uint32_t item_uid,
                                      uint32_t target_uid, ShRuleEvent *ev);

/* Execute item active destroy effect (神秘顾客 passes to next alive seat + gold). */
SH_API ShMatchErr sh_item_meta_on_destroy(ShMatchRulesRuntime *rt, int32_t seat,
                                          const char *item_id, uint32_t item_uid,
                                          bool by_player);

/* Query item progress counter (商业包装方案 sell count: current / total). */
SH_API ShItemProgress sh_item_get_progress(const ShMatchRulesRuntime *rt, int32_t seat,
                                           const char *item_id, uint32_t item_uid);

/* Compute bonds granted by 变形同构体 pairing on a unit's equipped item list. */
SH_API int32_t sh_item_morph_granted_bonds(const ShMatchRulesCatalog *cat,
                                           const char *const *item_ids, int32_t item_count,
                                           bool morph_plus_mode,
                                           int32_t *out_bond_indices, int32_t max_out);

/* Full bond recomputation for `seat` (BOARD / BOARD_AND_DECK / BOARD_ALL_CHESS,
 * 变形同构体 emblem grants, 调和 +1 core bond, 助力 name|elite variants, 独行 downward). */
SH_API void sh_bonds_recompute_ext(ShMatchRulesRuntime *rt, int32_t seat);

/* =========================================================================
 * Section 4 API: Garrisons (249 Official Triggers)
 * ========================================================================= */

/* Trigger all matching garrisons of a single chess piece (used by 铃兰 / 塞雷娅 / 白面鸮 / commands).
 * `as_piece_uid` == 0 uses `piece_uid` as self. Returns number of garrison handlers executed. */
SH_API int32_t sh_garrison_trigger_piece(ShMatchRulesRuntime *rt, int32_t seat,
                                         uint32_t piece_uid, ShGarrisonEvent event_type,
                                         uint32_t as_piece_uid);

/* Returns 投资人 (investShip) repeat multiplier for SERVER_GAIN (1, 2, or 3 at >=100 layers). */
SH_API int32_t sh_garrison_invest_repeat(const ShMatchRulesRuntime *rt, int32_t seat);

/* True if the garrison's effectKey is handled by the prep-side dispatcher or battle-side engine. */
SH_API bool sh_garrison_is_supported(const ShGarrisonRuleDef *g);

/* =========================================================================
 * Section 5 API: 联防 (ShUniteField), 隐藏 Boss (ShHiddenCore) & Match Secret
 * ========================================================================= */

/* Compute helper ranking metrics for a perfect player. */
SH_API ShUniteHelperMetrics sh_unite_helper_metrics(const ShMatchRulesRuntime *rt, int32_t seat,
                                                    const ShUniteNormalResult *res);

/* Plan a 联防 battle from normal-round results. Returns true if unite triggers. */
SH_API bool sh_unite_plan(const ShMatchRulesRuntime *rt,
                          const ShUniteNormalResult *results, int32_t result_count,
                          ShUnitePlan *out_plan);

/* Compose dual-player shared ShUniteField (right helper colOffset=+8, left helper colOffset=0,
 * unit carry states, reached bond layers, and escaped wave template). */
SH_API bool sh_unite_compose_field(const ShMatchRulesRuntime *rt,
                                   const ShUnitePlan *plan,
                                   const ShUniteNormalResult *results, int32_t result_count,
                                   double time_limit_sec,
                                   ShUniteField *out_field);

/* Account unite leaks, unspawned re-entries, LP loss (capped), and kill bounties. */
SH_API void sh_unite_account_survivors(const ShUnitePlan *plan,
                                       const ShUniteLeakRecord *unite_leaked, int32_t leaked_count,
                                       const ShUniteLeakRecord *unspawned, int32_t unspawned_count,
                                       const int32_t *killer_seats, int32_t killed_count,
                                       const int32_t *killed_bounty_coins,
                                       int32_t lp_cap,
                                       ShUniteSettlement *out_settle);

/* Expanded-capacity relay planner (uniteRound 1 -> 2 when >= 8 alive and unused perfects remain). */
SH_API bool sh_unite_plan_relay(const ShMatchRulesRuntime *rt,
                                const ShUnitePlan *prev_plan,
                                const ShUniteNormalResult *normal_results, int32_t normal_count,
                                const ShUniteLeakRecord *unite_leaked, int32_t leaked_count,
                                const ShUniteLeakRecord *unspawned, int32_t unspawned_count,
                                ShUnitePlan *out_relay);

/* Boss field geometry mapping: rows 9..12 -> 2..5; right side mirrors col -> 20-c & LEFT<->RIGHT. */
SH_API ShBossPlacement sh_boss_field_placement(char side, int32_t row, int32_t col, uint8_t dir);

/* Seeded Final Assault / Hidden Core player pairing (preserves intact pairs from previous round). */
SH_API int32_t sh_boss_pair_players(const int32_t *alive_seats, int32_t alive_count,
                                    const ShBossPair *prev_pairs, int32_t prev_count,
                                    ShRng *rng, ShBossPair *out_pairs, int32_t max_pairs);

/* Compute shared boss HP pool scaled by difficulty, alive count, experimental >4, and hp_mul. */
SH_API double sh_boss_pool_hp(const ShMatchRulesCatalog *cat, const char *boss_id,
                              int32_t difficulty, bool is_solo, int32_t alive_count,
                              bool experimental, double hp_mul);

/* Float-dust-free shared boss pool damage (leaves 0 or >= 1.0) & BOSS_HIT 20/50/80% bitmask. */
SH_API void   sh_boss_pool_init(ShSharedBossPool *pool, double max_hp);
SH_API double sh_boss_pool_damage(ShSharedBossPool *pool, int32_t seat_or_neg1,
                                  double amount, uint8_t *out_new_hit_steps);
SH_API double sh_credit_pool_damage(ShCreditPool *cp, int32_t seat_or_neg1,
                                    double amount, uint8_t *out_new_hit_steps);

/* Hidden Core initialization, eligibility check & round progression. */
SH_API void sh_hidden_core_init(ShHiddenCore *hc, const ShMatchRulesCatalog *cat,
                                int32_t difficulty, bool is_solo, bool experimental,
                                bool has_ai_teammate, const char *boss_id,
                                const char *hidden_boss_id);
SH_API void sh_hidden_core_begin_final_assault(ShHiddenCore *hc, const ShMatchRulesRuntime *rt);
SH_API bool sh_hidden_core_check_eligible(const ShHiddenCore *hc, int32_t layer_sum,
                                          int32_t team_lp, int32_t alive_count);
SH_API bool sh_hidden_core_on_final_assault_win(ShHiddenCore *hc, const ShMatchRulesRuntime *rt);

/* HMAC-SHA256 Match Secret (bit-exact port of server/match/secret.js). */
SH_API void     sh_secret_from_seed(uint32_t seed, ShMatchSecret *out);
SH_API bool     sh_secret_generate(ShMatchSecret *out);
SH_API uint32_t sh_secret_stream_seed(const ShMatchSecret *secret, const char *salt);
SH_API size_t   sh_secret_tag(const ShMatchSecret *secret, const char *salt, char *out, size_t cap);

/* =========================================================================
 * Section 6 API: 自选 DIY (ShDiyLoadout) & 补位 (ShStandInResolver)
 * ========================================================================= */

/* True when module typeName is allowed in DIY (rejects ISW-*, SO-*, RA-*). */
SH_API bool sh_diy_is_module_allowed(const char *type_name);

/* True when `char_id` is a prototype pick of `tier` (5 or 6). */
SH_API bool sh_diy_is_prototype(const ShDiyCatalog *diy, int32_t tier, const char *char_id);

/* Check and normalize a single DIY pick against a slot (e.g. "chess_char_5_diy1_a"). */
SH_API bool sh_diy_check_pick(const ShMatchRulesCatalog *cat, const char *slot_id,
                              const ShDiyPick *pick, ShDiyPick *out_normalized,
                              char *err_buf, size_t err_cap);

/* Validate an entire DIY loadout (tier uniqueness, owned-once, collab gate, module gate). */
SH_API bool sh_diy_validate_loadout(const ShMatchRulesCatalog *cat, const ShDiyLoadout *loadout,
                                    ShDiyLoadout *out_clean, char *err_buf, size_t err_cap);

/* Resolve bench/候补 slots into final slot picks, deprioritizing all-bonds-banned operators. */
SH_API int32_t sh_diy_resolve_slots(const ShMatchRulesCatalog *cat, const ShDiyLoadout *preset,
                                    const char *const *off_bonds, int32_t off_bond_count,
                                    ShDiyPick *out_slots, int32_t max_slots);

/* Compose a resolved unit record for a DIY slot (normal or elite form). */
SH_API bool sh_diy_compose_record(const ShMatchRulesCatalog *cat, const char *slot_id,
                                  const ShDiyPick *pick, bool elite,
                                  ShResolvedUnitRecord *out_rec);

/* Stand-in (补位) helpers matching shared/standIn.js */
SH_API bool    sh_standin_is_droppable(const ShChessRuleDef *chess);
SH_API int32_t sh_standin_natural_compare(const char *a, const char *b);
SH_API void    sh_standin_mark_dropped(ShStandInResolver *res, const char *base_chess_id);
SH_API bool    sh_standin_is_dropped(const ShStandInResolver *res, const char *base_chess_id);

/* Resolve a chess piece through `ShStandInResolver` (returns stand-in unit record if dropped
 * and NORMAL with distinct backup, else original operator identity). */
SH_API bool sh_standin_resolve(const ShMatchRulesCatalog *cat, const ShStandInResolver *res,
                               const char *chess_id, ShResolvedUnitRecord *out_rec);

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_MATCH_RULES_H */
