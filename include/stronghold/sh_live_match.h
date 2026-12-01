#ifndef STRONGHOLD_SH_LIVE_MATCH_H
#define STRONGHOLD_SH_LIVE_MATCH_H

/* =========================================================================
 * sh_live_match.h — Pure C23 Zero-Node Live Match Runtime & Native AI Bot
 *                   Turn Planner
 *
 * Drives a complete Stronghold Protocol match end-to-end with zero V8/Node:
 *   INFO_CHECK -> BAND_DRAFT -> SP_DRAFT -> ROUND_START -> PREP -> COMBAT
 *   -> SETTLE -> (next round / BOSS) -> RESULT -> ENDED
 *
 * Composes:
 *   - ShMatchState   (shared pools, item pools, economy, shop/hand/bench/board,
 *                     bonds, interest, CRC-32 checkpoints)
 *   - ShBattle       (per-player deterministic combat + optional ShBattlePool)
 *   - ShWireTracker  + ShEventRing + ShGameData (b.snap/b.sync/b.damage/b.ev/b.ext)
 *   - ShBot          (native AI economy + sh_bot_refine_formation contact repair)
 *   - ShStateDelta   (automatic m.public / m.private delta compression)
 * ========================================================================= */

#include "stronghold/sh_bot.h"
#include "stronghold/sh_lobby.h"
#include "stronghold/sh_match.h"
#include "stronghold/sh_net.h"
#include "stronghold/sh_pool.h"
#include "stronghold/sh_sim.h"
#include "stronghold/sh_wire.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Constants, Phases, Commands & Error Codes
 * ========================================================================= */

#define SH_EMIT_ALL                 (-1)

#define SH_LIVE_ID_MAX              64
#define SH_LIVE_NAME_MAX            64

#define SH_LIVE_CHECKPOINT_MAGIC    UINT32_C(0x53484C4D) /* "SHLM" */
#define SH_LIVE_CHECKPOINT_VERSION  UINT32_C(1)

typedef enum ShMatchPhase {
    SH_PHASE_INFO_CHECK    = 0,
    SH_PHASE_BAND_DRAFT    = 1,
    SH_PHASE_SP_DRAFT      = 2,
    SH_PHASE_ROUND_START   = 3,
    SH_PHASE_PREP          = 4,
    SH_PHASE_COMBAT        = 5,
    SH_PHASE_SETTLE        = 6,
    SH_PHASE_RESULT        = 7,
    SH_PHASE_ENDED         = 8,
    SH_PHASE_CUSTOM_CHECK  = 9,
    SH_PHASE_UNITE         = 10,
    SH_PHASE_FINAL_ASSAULT = 11,
    SH_PHASE_HIDDEN_CORE   = 12
} ShMatchPhase;

/* Forward declarations for full gameplay rules & 1:1 combat subsystems
 * (keeps sh_live_match.h free of sh_data.h vs sh_match.h typedef collisions). */
typedef struct ShDataStore         ShDataStore;
typedef struct ShMatchRulesCatalog ShMatchRulesCatalog;
typedef struct ShMatchRulesRuntime ShMatchRulesRuntime;
typedef struct ShOpKitRegistry     ShOpKitRegistry;
typedef struct ShKitRuntime        ShKitRuntime;
typedef struct ShEnemyFullCtx      ShEnemyFullCtx;
typedef struct ShCombatSystemsCtx  ShCombatSystemsCtx;
typedef struct ShHookBus           ShHookBus;

typedef enum ShMatchCmdType {
    SH_CMD_NONE         = 0,
    SH_CMD_PICK_BAND    = 1,
    SH_CMD_PICK_SP      = 2,
    SH_CMD_PICK_CHOICE  = 3,
    SH_CMD_SHOP_REFRESH = 4,
    SH_CMD_SHOP_BUY     = 5,
    SH_CMD_SHOP_LOCK    = 6,
    SH_CMD_SELL         = 7,
    SH_CMD_BUY_XP       = 8,
    SH_CMD_PLACE_UNIT   = 9,
    SH_CMD_MOVE_UNIT    = 10,
    SH_CMD_RECALL_UNIT  = 11,
    SH_CMD_EQUIP_ITEM   = 12,
    SH_CMD_READY        = 13,
    SH_CMD_SET_SPEED    = 14,
    SH_CMD_WATCH        = 15,
    SH_CMD_LEAVE        = 16,
    SH_CMD_BAND_CMD     = 17,
    SH_CMD_SPEED_VOTE   = 18,
    SH_CMD_UNEQUIP      = 19,
    SH_CMD_REWARD       = 20,
    SH_CMD_DESTROY      = 21,
    SH_CMD_ART          = 22,
    SH_CMD_PAUSE        = 23,
    SH_CMD_PEEK         = 24,
    SH_CMD_AUTOPLAY     = 25,
    SH_CMD_REVIVE       = 26,
    SH_CMD_BOND_GROUP   = 27,
    SH_CMD_REROLL_VOTE  = 28,
    SH_CMD_DIY_CHOOSE   = 29,
    SH_CMD_DIY_BRING    = 30,
    SH_CMD_COMMAND_CHOICE = 31,
    SH_CMD_OFFER        = 32,
    SH_CMD_OFFER_REFRESH = 33,
    SH_CMD_UNIT_STATS   = 34,
    SH_CMD_SIM          = 35,
    SH_CMD_BOND_PLAN    = 36,
    SH_CMD_EMOTE        = 37,
    SH_CMD_BAND_HOLD    = 38,
    SH_CMD_BAND_CANCEL  = 39,
    SH_CMD_BAND_SKIP    = 40,
    SH_CMD_BAND_FOCUS   = 41,
    SH_CMD_BAND_LOCK    = 42,
    SH_CMD_KICK_VOTE    = 43,
    SH_CMD_KICK_BALLOT  = 44
} ShMatchCmdType;

typedef enum ShLiveErr {
    SH_LIVE_OK                =   0,
    SH_LIVE_ERR_INVALID_ARG   =  -1,
    SH_LIVE_ERR_INVALID_SEAT  =  -2,
    SH_LIVE_ERR_ELIMINATED    =  -3,
    SH_LIVE_ERR_BAD_SLOT      =  -4,
    SH_LIVE_ERR_SOLD_OUT      =  -5,
    SH_LIVE_ERR_NO_GOLD       =  -6,
    SH_LIVE_ERR_HAND_FULL     =  -7,
    SH_LIVE_ERR_MAX_LEVEL     =  -8,
    SH_LIVE_ERR_BAD_TARGET    =  -9,
    SH_LIVE_ERR_ILLEGAL_TILE  = -10,
    SH_LIVE_ERR_DEPLOY_CAP    = -11,
    SH_LIVE_ERR_BUF_TOO_SMALL = -12,
    SH_LIVE_ERR_CORRUPT       = -13,
    SH_LIVE_ERR_WRONG_PHASE   = -14,
    SH_LIVE_ERR_BAD_CMD       = -15,
    SH_LIVE_ERR_BAD_JSON      = -16,
    SH_LIVE_ERR_EQUIP_FULL    = -17,
    SH_LIVE_ERR_OOM           = -18
} ShLiveErr;

/* Returns canonical wire phase name ("INFO_CHECK", ..., "RESULT", "ENDED"). */
SH_API const char *sh_phase_name(ShMatchPhase phase);

static inline bool sh_phase_is_combat(ShMatchPhase phase) {
    return phase == SH_PHASE_COMBAT || phase == SH_PHASE_UNITE ||
           phase == SH_PHASE_FINAL_ASSAULT || phase == SH_PHASE_HIDDEN_CORE;
}

/* =========================================================================
 * Callbacks & Command Payload
 * ========================================================================= */

/* Wire frame output sink invoked by sh_live_match_tick.
 * target_seat_or_all == SH_EMIT_ALL (-1) means broadcast to all seats;
 * otherwise [0..num_players-1] is a targeted seat frame. */
typedef void (*ShMatchEmitFn)(
    void *ctx,
    int32_t target_seat_or_all,
    const char *msg_type,
    const char *json_ptr,
    size_t json_len);

/* Optional custom enemy wave injector invoked before starting each battle. */
typedef void (*ShLiveWaveFn)(
    void *ctx,
    int32_t round,
    bool is_boss_round,
    int32_t seat,
    ShBattle *battle);

typedef struct ShMatchCmd {
    ShMatchCmdType type;
    int32_t        seat;
    int32_t        slot;       /* shop slot, band/sp/choice id, or watch target seat */
    uint32_t       uid;        /* unit uid (or item uid for SH_CMD_EQUIP_ITEM) */
    uint32_t       target_uid; /* target chess uid for SH_CMD_EQUIP_ITEM */
    int32_t        r;          /* target board row (SH_BOARD_R0..SH_BOARD_R1) */
    int32_t        c;          /* target board col (SH_BOARD_C0..SH_BOARD_C1) */
    uint8_t        dir;        /* ShDir (0..3) */
    int32_t        value;      /* speed (1/2/4), lock (-1 toggle, 0 off, 1 on), ready (0/1) */
    uint32_t       rid;        /* optional client request id for m.private.ack */
    char           str_id[SH_LIVE_ID_MAX]; /* optional string bandId/effectId/choiceId/spId */
    uint32_t       replace_uid; /* optional replaceUid for g.equip */
    int32_t        to_area;     /* 0=unspecified, 1=board, 2=hand, 3=temp */
    int32_t        to_idx;      /* optional target hand/temp slot index (-1 if unset) */
    char           diy_slots_json[256]; /* optional raw JSON array for g.diyBring.slots */
    char           sub_ids[4][SH_LIVE_ID_MAX]; /* optional subIds[] for g.bondPlan */
    int32_t        sub_id_count;
    bool           has_sub_ids;
    char           field_id_str[SH_LIVE_ID_MAX];  /* optional fieldId string for g.watch */
    char           player_id_str[SH_LIVE_ID_MAX]; /* optional playerId string for g.watch */
    int32_t        diy_tier;                      /* g.diyChoose.tier */
    char           diy_char_ids[4][SH_LIVE_ID_MAX]; /* g.diyChoose.charIds */
    int32_t        diy_char_count;
    int32_t        setup_revision;                /* optional setupRevision guard */
    bool           has_setup_revision;
} ShMatchCmd;

/* =========================================================================
 * Per-Seat Runtime State & Match Configuration
 * ========================================================================= */

typedef struct ShLiveSeat {
    int32_t        band_id;        /* -1 until picked */
    int32_t        sp_id;          /* -1 until picked */
    int32_t        choice_id;      /* -1 until picked */
    int32_t        watch_seat;     /* seat currently spectated (defaults to own seat) */
    bool           left;           /* true if player issued SH_CMD_LEAVE */
    bool           battle_done;    /* current round battle completion flag */
    bool           has_socket;     /* bound to an ShStateDelta socket_id */
    uint32_t       socket_id;
    int32_t        last_snap_tick;
    int32_t        last_sync_tick;
    int32_t        prev_killed;
    int32_t        prev_leaked;
    double         prev_boss_hp;
    int32_t        total_kills;
    int32_t        total_leaks;
    double         total_boss_dmg;
    int32_t        rounds_won;
    int32_t        rounds_lost;
    int32_t        bot_refine_moves; /* cumulative sh_bot_refine_formation accepted moves */
    ShBattleResult last_result;

    /* Browser wire metadata & per-match telemetry (appended for ABI compatibility) */
    char           band_id_str[SH_LIVE_ID_MAX];
    int32_t        gold_spent;
    int32_t        refreshes;
    int32_t        merges;
    int32_t        items_equipped;
    int32_t        lp_lost;
    int32_t        perfect_rounds;
    int32_t        eliminated_round;
    double         total_dmg_dealt;
    bool           connected;
    bool           autoplay;
    bool           revived;
    bool           pending_death;
    bool           speed_vote;
    int32_t        emitted_unit_count;
    bool           diy_bring_confirmed;
    char           diy_bring_json[256];
    bool           offline_takeover;
    char           revival_unavail_reason[24];
    int32_t        lp_at_final;
    int32_t        pending_lp_loss;
    int32_t        unite_left;

    /* Batch 9: watchPref, AI takeover round, AFK tracking, out-report, per-seat boss dmg & DIY stock */
    int32_t        watch_pref_seat;     /* -1 if unset; updated only on manual g.watch */
    int32_t        ai_takeover_round;   /* 0 if none, else round spectator took over AI */
    int32_t        afk_rounds;
    bool           afk_acted_this_prep;
    bool           afk_warn;
    double         prev_battle_boss_dmg;
    uint8_t        boss_dmg_milestone_mask;
    char          *out_result_json;     /* personal m.private.out snapshot before board wipe */

    char           diy_chosen_t5[4][SH_LIVE_ID_MAX];
    int32_t        diy_chosen_t5_cnt;
    bool           diy_picked_t5;
    char           diy_chosen_t6[4][SH_LIVE_ID_MAX];
    int32_t        diy_chosen_t6_cnt;
    bool           diy_picked_t6;
    char           diy_active_slot[12][SH_LIVE_ID_MAX];
    char           diy_active_char[12][SH_LIVE_ID_MAX];
    int32_t        diy_active_skill[12];
    char           diy_active_equip[12][SH_LIVE_ID_MAX];
    int32_t        diy_active_tier[12];
    int32_t        diy_active_shop_lvl[12];
    bool           diy_active_banned[12];
    int32_t        diy_stock_left[12];
    int32_t        diy_stock_cap[12];
    int32_t        diy_active_count;
    char           diy_bring_slots[12][SH_LIVE_ID_MAX];
    int32_t        diy_bring_slot_count;
} ShLiveSeat;

typedef struct ShLiveMatchConfig {
    uint32_t                     match_id;
    uint32_t                     seed;
    int32_t                      num_players;        /* 1..SH_MAX_PLAYER_CAPACITY */
    const uint32_t              *player_ids;         /* optional [num_players] */
    const uint8_t               *is_bot_flags;       /* optional [num_players] */
    const ShMatchCatalog        *catalog;            /* required */
    const ShSharedItemPool      *init_item_pool;     /* optional */
    const uint8_t               *banned_chess_flags; /* optional */

    /* Optional shared read-only combat resources (zero-copy across matches) */
    const ShGameData            *gd;
    const int32_t               *chess_def_ids;      /* optional [catalog->num_chess] */
    const ShGrid                *shared_grid;        /* optional prewarmed ShGrid */
    const ShWaveTemplate        *shared_wave;        /* optional default wave */
    const ShWaveTemplate        *boss_wave;          /* optional boss round wave */
    const ShWaveTemplate *const *round_waves;        /* optional [round_wave_count] */
    int32_t                      round_wave_count;
    ShLiveWaveFn                 wave_fn;            /* optional custom wave builder */
    void                        *wave_ctx;

    /* Optional concurrency & wire delta subsystems */
    ShBattlePool                *battle_pool;        /* optional parallel ShBattlePool */
    ShStateDelta                *state_delta;        /* optional ShStateDelta compressor */

    /* Match rules & pacing */
    int32_t                      max_rounds;         /* default 5 */
    int32_t                      boss_round;         /* default max_rounds (0 = none) */
    int32_t                      team_lp;            /* <= 0 uses catalog default_hp */
    double                       shared_boss_hp;     /* <= 0 defaults to 12000 * num_players */
    int32_t                      num_bands;          /* default 4 */
    int32_t                      num_sps;            /* default 4 */
    double                       snap_hz;            /* default 10.0 */
    double                       battle_time_limit;  /* default 90.0s */
    int32_t                      max_ticks_per_step; /* default 300 (<= 0 unlimited) */

    /* Phase timers (ms, <= 0 uses sensible defaults) */
    int64_t                      info_check_ms;      /* default 3000 */
    int64_t                      band_draft_ms;      /* default 15000 */
    int64_t                      sp_draft_ms;        /* default 15000 */
    int64_t                      prep_ms;            /* default 45000 */
    int64_t                      combat_timeout_ms;  /* default 180000 */
    int64_t                      result_ms;          /* default 5000 */
    int64_t                      start_ms;           /* initial timestamp */

    /* Optional browser wire metadata (NULL uses browser-valid defaults) */
    const char                  *mode_id;            /* default "mode_single_funny" (1p) / "mode_coop_normal" */
    const char                  *difficulty;         /* default "FUNNY" (1p) / "NORMAL" */
    const char                  *stage_id;           /* default "act1autochess_m01" */
    const char                  *boss_id;            /* default "boss_1" */
    const char                  *hidden_boss_id;     /* default NULL */
    int32_t                      hidden_round;       /* <= 0 defaults to max_rounds + 1 */
    const char *const           *player_id_strs;     /* optional [num_players] canonical string playerIds */
    const char *const           *player_names;       /* optional [num_players] display names */
    const char *const           *band_id_strs;       /* optional [num_bands] string bandIds */
    const char *const           *bond_id_strs;       /* optional [catalog->num_bonds] string bondIds */
    const char *const           *item_id_strs;       /* optional [item_pool.num_items] string itemIds */

    /* Optional full gameplay rules, data store & 277-operator kit registry */
    const ShDataStore           *data_store;         /* optional full ShDataStore */
    const char                  *data_dir;           /* optional data dir for SP_DRAFT/rules catalog */
    const ShMatchRulesCatalog   *rules_catalog;      /* optional borrowed shared ShMatchRulesCatalog */
    const ShOpKitRegistry       *opkit_registry;     /* optional borrowed shared ShOpKitRegistry */

    /* Official version, content hash, aiPicksLast & per-seat settings JSON */
    const char                  *version_str;        /* optional official version id (NULL = act2autochess) */
    const char                  *cs_str;             /* optional 64-hex content hash */
    bool                         ai_picks_last;      /* co-op: AI picks bands/SP after all humans */
    const char *const           *seat_loadout_json;  /* optional [num_players] */
    const char *const           *seat_ops_json;      /* optional [num_players] */
    const char *const           *seat_not_owned_json;/* optional [num_players] */
    const char *const           *seat_diy_json;      /* optional [num_players] */
    const char *const           *seat_skins_json;    /* optional [num_players] */
    const char *const           *seat_bot_bands;     /* optional [num_players] designated AI bandId */
    int64_t                      custom_check_ms;    /* default 30000 */
    bool                         has_diy_bring;      /* enter CUSTOM_CHECK after BAND_DRAFT */
    /* Room experimental flags & enemy multipliers / round HP plan */
    uint32_t                     exp_flags;
    uint8_t                      room_capacity;
    uint16_t                     enemy_hp_mul_x100;
    uint16_t                     enemy_atk_mul_x100;
    uint8_t                      enemy_hp_plan_len;
    ShEnemyHpSeg                 enemy_hp_plan[SH_MAX_HP_PLAN_SEGS];
    bool                         is_test;            /* room.test || (exp_flags & SH_EXP_CONSOLE) */
} ShLiveMatchConfig;

#define SH_TEST_PUBLIC_LOG_CAP 12u
#define SH_PENDING_MSG_CAP     24

typedef struct ShPendingMsg {
    int32_t target_seat; /* -1 = broadcast, >=0 = unicast seat */
    char    json[640];
} ShPendingMsg;

typedef struct ShTestLogEntry {
    uint32_t seq;
    char     player_id[SH_LIVE_ID_MAX];
    char     cmd[20];
    char     args_json[192];
    int64_t  at_ms;
    bool     ok;
    char     code[32];
} ShTestLogEntry;

typedef struct ShFinalOpDmg {
    char   def_id[48];
    double damage;
    double healing;
} ShFinalOpDmg;

typedef struct ShFinalSeatDmg {
    bool         valid;
    int32_t      round;
    double       seconds;
    double       total_dmg;
    double       total_heal;
    double       other_dmg;
    double       other_heal;
    int32_t      op_count;
    ShFinalOpDmg ops[16];
} ShFinalSeatDmg;

typedef struct ShLiveMatch {
    ShMatchState           match;
    ShLiveMatchConfig      cfg;

    ShMatchPhase           phase;
    int32_t                round;
    int32_t                max_rounds;
    int32_t                boss_round;
    int64_t                phase_started_ms;
    int64_t                phase_deadline_ms;
    int64_t                last_tick_ms;
    double                 combat_accum_ms;
    int32_t                combat_speed;       /* 1, 2, or 4 */
    int32_t                team_lp;
    int32_t                team_max_lp;
    double                 shared_boss_hp;
    double                 shared_boss_max_hp;
    uint64_t               seq;
    bool                   dirty_public;
    uint32_t               dirty_private_mask;
    bool                   victory;
    bool                   result_emitted;
    int32_t                rounds_passed;
    uint32_t               match_seed;

    ShLiveSeat             seats[SH_MAX_PLAYER_CAPACITY];
    ShBattle              *battles[SH_MAX_PLAYER_CAPACITY];

    ShWireTracker          wire;
    ShEventRing            events;

    const ShGameData      *gd;
    int32_t                chess_def_ids[SH_MAX_CHESS_DEFS];
    bool                   has_chess_def_ids;
    const ShGrid          *shared_grid;
    ShGrid                *owned_default_grid;
    const ShWaveTemplate  *shared_wave;
    const ShWaveTemplate  *boss_wave;
    ShBattlePool          *battle_pool;
    ShStateDelta          *state_delta;

    /* Reusable scratch buffer for wire frame emission */
    char                  *emit_buf;
    size_t                 emit_buf_cap;

    /* Browser wire metadata & per-seat string identities (appended for ABI compatibility) */
    char                   mode_id[SH_LIVE_ID_MAX];
    char                   difficulty[SH_LIVE_ID_MAX];
    char                   stage_id[SH_LIVE_ID_MAX];
    char                   boss_id[SH_LIVE_ID_MAX];
    char                   hidden_boss_id[SH_LIVE_ID_MAX];
    char                   player_ids[SH_MAX_PLAYER_CAPACITY][SH_LIVE_ID_MAX];
    char                   player_names[SH_MAX_PLAYER_CAPACITY][SH_LIVE_NAME_MAX];
    uint32_t               last_ack[SH_MAX_PLAYER_CAPACITY];
    int32_t                hidden_round;
    int32_t                setup_revision;
    int64_t                match_started_ms;
    uint32_t               battle_seq;
    bool                   paused;
    bool                   b_start_pending;

    /* Full gameplay rules runtime (SP_DRAFT, 40 Bands, 115 Items, 249 Garrisons, Unite, Hidden Core) */
    const ShDataStore     *data_store;
    const ShMatchRulesCatalog *rules_catalog;
    ShMatchRulesCatalog   *owned_rules_catalog;
    ShMatchRulesRuntime   *rules_rt;
    const ShOpKitRegistry *opkit_registry;

    /* Per-seat reusable 1:1 combat attachment runtimes (zero per-tick malloc) */
    ShHookBus             *battle_buses[SH_MAX_PLAYER_CAPACITY];
    ShKitRuntime          *battle_kits[SH_MAX_PLAYER_CAPACITY];
    ShEnemyFullCtx        *battle_enemies[SH_MAX_PLAYER_CAPACITY];
    ShCombatSystemsCtx    *battle_systems[SH_MAX_PLAYER_CAPACITY];
    int32_t                last_attached_kits;
    int32_t                last_attached_enemies;
    int32_t                last_attached_systems;
    bool                   hidden_core_unlocked;
    bool                   hidden_core_active;
    bool                   hidden_core_cleared;

    /* Match setup & extended command runtime (appended at end for ABI compatibility) */
    char                   factions[4][24];
    int32_t                faction_count;
    uint32_t               drawn_disabled_bond_mask;
    uint32_t               static_disabled_bond_mask;
    bool                   solo_timed;
    char                   seat_bond_plan[SH_MAX_PLAYER_CAPACITY][SH_LIVE_ID_MAX];
    char                   seat_band_hold[SH_MAX_PLAYER_CAPACITY][SH_LIVE_ID_MAX];
    char                   seat_band_focus[SH_MAX_PLAYER_CAPACITY][SH_LIVE_ID_MAX];
    bool                   seat_peek_open[SH_MAX_PLAYER_CAPACITY];
    uint32_t               seat_peek_pending_mask;
    bool                   seat_local_sim[SH_MAX_PLAYER_CAPACITY];
    int32_t                seat_unit_stats_seq[SH_MAX_PLAYER_CAPACITY];
    uint32_t               seat_unit_stats_pending_mask;
    int32_t                pending_emote_seat;
    char                   pending_emote_id[32];
    char                   version_str[48];
    char                   cs_str[65];
    bool                   ai_picks_last;
    bool                   timers_paused;
    char                  *seat_loadout_json[SH_MAX_PLAYER_CAPACITY];
    char                  *seat_ops_json[SH_MAX_PLAYER_CAPACITY];
    char                  *seat_not_owned_json[SH_MAX_PLAYER_CAPACITY];
    char                  *seat_diy_json[SH_MAX_PLAYER_CAPACITY];
    char                  *seat_skins_json[SH_MAX_PLAYER_CAPACITY];

    /* Regulation solo split-choice bond draw (act3autochess@V3_1 INFO_CHECK) */
    bool                   regulation_bond_draw;
    bool                   has_bond_choice;
    int32_t                bond_choice_group_len;
    int32_t                bond_choice_groups[2][SH_MATCH_MAX_BONDS];
    int32_t                bond_choice_picked;
    uint32_t               base_drawn_bond_mask;

    /* 副盟约 (g.bondPlan subIds) & in-match change notice */
    char                   seat_bond_plan_sub[SH_MAX_PLAYER_CAPACITY][4][SH_LIVE_ID_MAX];
    int32_t                seat_bond_plan_sub_cnt[SH_MAX_PLAYER_CAPACITY];
    int32_t                pending_bond_plan_seat;

    /* Test console / 调控台 (m.public.test, testActions, testTimers, testLog) */
    bool                   is_test;
    uint32_t               test_seq;
    uint32_t               test_actions;
    ShTestLogEntry         test_log[SH_TEST_PUBLIC_LOG_CAP];
    uint8_t                test_log_count;
    char                   seat_test_bounty_key[SH_MAX_PLAYER_CAPACITY][20][48];
    uint8_t                seat_test_bounty_cnt[SH_MAX_PLAYER_CAPACITY];

    /* Per-seat lock-free combat display event rings (b.ev atk/dmg/heal/skill/deploy/rate/status/die/leak) */
    ShEventRing           *seat_events[SH_MAX_PLAYER_CAPACITY];
    void                  *seat_vis[SH_MAX_PLAYER_CAPACITY];
    uint64_t               seat_engaged_mask[SH_MAX_PLAYER_CAPACITY];

    /* Batch 8: designated bot bands, setup reroll vote, turn-based band draft, revival, kickVote, UNITE & paired boss */
    char                   seat_bot_bands[SH_MAX_PLAYER_CAPACITY][SH_LIVE_ID_MAX];

    bool                   reroll_vote_active;
    uint32_t               reroll_vote_seq;
    uint32_t               reroll_vote_id;
    int32_t                reroll_vote_proposer;
    uint32_t               reroll_vote_voters_mask;
    uint32_t               reroll_vote_agreed_mask;
    uint32_t               reroll_vote_rejected_mask;
    int32_t                reroll_vote_need;
    int64_t                reroll_vote_deadline_ms;
    int64_t                reroll_vote_saved_rem_ms;
    int32_t                seat_reroll_proposed_rev[SH_MAX_PLAYER_CAPACITY];
    int64_t                last_reroll_vote_ms;
    char                   pending_notice_json[512];

    int32_t                draft_order[SH_MAX_PLAYER_CAPACITY];
    int32_t                draft_order_count;
    int32_t                draft_turn_pos;
    int32_t                draft_skips_left[SH_MAX_PLAYER_CAPACITY];
    int64_t                draft_turn_deadline_ms;

    ShFinalSeatDmg         final_dmg_boss[SH_MAX_PLAYER_CAPACITY];
    ShFinalSeatDmg         final_dmg_hidden[SH_MAX_PLAYER_CAPACITY];

    bool                   revival_window_open;
    int32_t                revival_round;
    int64_t                revival_deadline_ms;
    uint32_t               revival_donor_mask;

    bool                   kick_vote_active;
    uint32_t               kick_vote_seq;
    uint32_t               kick_vote_id;
    int32_t                kick_vote_proposer;
    int32_t                kick_vote_target;
    uint32_t               kick_vote_voters_mask;
    uint32_t               kick_vote_agreed_mask;
    uint32_t               kick_vote_rejected_mask;
    int32_t                kick_vote_need;
    int64_t                kick_vote_deadline_ms;
    int32_t                seat_kick_failed_round[SH_MAX_PLAYER_CAPACITY];
    int64_t                seat_kick_vote_at_ms[SH_MAX_PLAYER_CAPACITY];
    int32_t                pending_kicked_seat;

    /* UNITE (联防) phase runtime */
    bool                   unite_active;
    uint32_t               unite_helper_mask;
    uint32_t               unite_leaker_mask;
    ShBattle              *unite_battle;
    ShHookBus             *unite_bus;
    ShKitRuntime          *unite_kits;
    ShEnemyFullCtx        *unite_enemies;
    ShCombatSystemsCtx    *unite_systems;
    ShEventRing           *unite_events;
    void                  *unite_vis;
    uint64_t               unite_engaged_mask;
    int32_t                unite_last_snap_tick;
    int32_t                unite_total_leaked_by_seat[SH_MAX_PLAYER_CAPACITY];
    bool                   has_unite_result;
    int32_t                unite_result_through;
    uint32_t               unite_result_helper_mask;
    uint32_t               unite_result_leaker_mask;
    int32_t                unite_result_losses[SH_MAX_PLAYER_CAPACITY];

    /* Paired Boss (bossPairs / bossMate) */
    int32_t                boss_pair_count;
    int32_t                boss_pairs[SH_MAX_PLAYER_CAPACITY][2];
    int32_t                seat_boss_pair_idx[SH_MAX_PLAYER_CAPACITY];
    int32_t                seat_boss_partner[SH_MAX_PLAYER_CAPACITY];
    int64_t                boss_overtime_at_ms;

    /* Batch 9: pause deadline shift, offline hold, b.pool throttle, frozen m.damage, ephemeral msg queue, end reason */
    int64_t                paused_at_ms;
    bool                   offline_hold;
    int64_t                offline_hold_at_ms;
    int64_t                offline_hold_deadline_ms;
    int64_t                last_b_pool_emit_ms;
    int64_t                last_b_pool_hp_sent;
    int32_t                last_b_pool_team_lp_sent;
    char                  *last_damage_json;
    size_t                 last_damage_len;
    ShPendingMsg           pending_msgs[SH_PENDING_MSG_CAP];
    int32_t                pending_msg_count;
    int32_t                pending_afk_removed_seat;
    char                   end_reason[24];
    uint32_t               seat_follow_field_pending_mask; /* send prep-scout m.field on next tick */
} ShLiveMatch;

/* =========================================================================
 * Lifecycle API
 * ========================================================================= */

SH_API void          sh_live_match_config_default(ShLiveMatchConfig *cfg);
SH_API ShLiveErr     sh_live_match_init(ShLiveMatch *lm, const ShLiveMatchConfig *cfg);
SH_API void          sh_live_match_deinit(ShLiveMatch *lm);
SH_API ShLiveMatch  *sh_live_match_create(const ShLiveMatchConfig *cfg);
SH_API void          sh_live_match_destroy(ShLiveMatch *lm);

/* Optional socket binding for ShStateDelta integration */
SH_API void          sh_live_match_bind_socket(ShLiveMatch *lm, int32_t seat, uint32_t socket_id);
SH_API void          sh_live_match_unbind_socket(ShLiveMatch *lm, int32_t seat);

/* Optional per-seat string playerId and display name override */
SH_API void          sh_live_match_set_player_identity(ShLiveMatch *lm, int32_t seat,
                                                       const char *player_id_str,
                                                       const char *name);

/* Live INFO_CHECK updates for player loadout/ops and skins; spectator-to-AI handover */
SH_API ShLiveErr     sh_live_match_set_seat_loadout(ShLiveMatch *lm, int32_t seat,
                                                    const char *loadout_json, const char *ops_json);
SH_API ShLiveErr     sh_live_match_set_seat_skins(ShLiveMatch *lm, int32_t seat,
                                                  const char *skins_json);
SH_API ShLiveErr     sh_live_match_adopt_ai_seat(ShLiveMatch *lm, int32_t seat,
                                                 const char *new_name);
SH_API ShLiveErr     sh_live_match_request_setup_reroll(ShLiveMatch *lm, int32_t seat,
                                                        int32_t revision, int64_t now_ms);
SH_API ShLiveErr     sh_live_match_cancel_setup_reroll(ShLiveMatch *lm, int32_t seat,
                                                       uint32_t vote_id, int64_t now_ms);
SH_API void          sh_live_match_set_connected(ShLiveMatch *lm, int32_t seat,
                                                 bool connected, bool offline_takeover,
                                                 int64_t now_ms);
SH_API int32_t       sh_live_match_take_kicked_seat(ShLiveMatch *lm);
SH_API int32_t       sh_live_match_take_afk_removed_seat(ShLiveMatch *lm);
SH_API int32_t       sh_live_match_resolve_follow_seat(const ShLiveMatch *lm, int32_t pref_seat, int32_t exclude_seat);
SH_API int32_t       sh_live_match_resolve_field_seat(const ShLiveMatch *lm, const char *field_id,
                                                      const char *player_id, bool *out_is_unite);
SH_API size_t        sh_live_match_emit_result_json_for_seat(const ShLiveMatch *lm, int32_t seat,
                                                             const char *recipient_pid,
                                                             char *buf, size_t cap);
SH_API size_t        sh_live_match_emit_snap_for_seat(const ShLiveMatch *lm, int32_t target_seat,
                                                      bool is_unite, char *buf, size_t cap);
SH_API size_t        sh_live_match_emit_damage_snapshot(const ShLiveMatch *lm, char *buf, size_t cap);

/* =========================================================================
 * C2S Command Execution & Direct Raw JSON g.* Routing
 * ========================================================================= */

SH_API ShLiveErr     sh_live_match_handle_cmd(ShLiveMatch *lm, const ShMatchCmd *cmd, int64_t now_ms);
SH_API ShLiveErr     sh_live_match_parse_cmd_json(const char *json, size_t len, int32_t seat,
                                                  ShMatchCmd *out_cmd);
SH_API ShLiveErr     sh_live_match_handle_json(ShLiveMatch *lm, int32_t seat,
                                               const char *json, size_t len, int64_t now_ms);

/* =========================================================================
 * Native Pure-C23 AI Bot Turn Planner
 * ========================================================================= */

/* Runs AI decisions for all alive non-ready bots in the current phase
 * (BAND_DRAFT, SP_DRAFT, INFO_CHECK, PREP). During PREP, executes full
 * economy + shop + star-up + equip + deploy + sh_bot_refine_formation + ready.
 * Returns number of bots that acted. */
SH_API int32_t       sh_live_match_run_bots(ShLiveMatch *lm, int64_t now_ms);

/* =========================================================================
 * Real-Time Match & Combat Stepper
 * ========================================================================= */

/* Advances phase timers, runs bots, steps active ShBattles (via ShBattlePool
 * when attached), emits b.snap/b.sync/b.damage/b.ev/b.ext and dirty
 * m.public/m.private/m.result frames via emit_fn. */
SH_API void          sh_live_match_tick(ShLiveMatch *lm, int64_t now_ms,
                                        ShMatchEmitFn emit_fn, void *emit_ctx);

/* Applies a test-mode command (g.test { cmd, args }) in test/console rooms. */
SH_API ShLiveErr     sh_live_match_apply_test_cmd(ShLiveMatch *lm, int32_t seat,
                                                  const char *cmd, const char *arg_str,
                                                  int64_t arg_int, bool has_int,
                                                  bool arg_bool, bool has_bool,
                                                  int64_t now_ms);
SH_API ShLiveErr     sh_live_match_apply_test_cmd_ex(ShLiveMatch *lm, int32_t seat,
                                                     const char *cmd, const char *arg_str,
                                                     int64_t arg_int, bool has_int,
                                                     bool arg_bool, bool has_bool,
                                                     const char *args_json,
                                                     int64_t now_ms);

/* =========================================================================
 * Direct Wire-Exact JSON Emitters (snprintf-style overflow safe)
 * ========================================================================= */

SH_API size_t        sh_live_match_emit_public_json(const ShLiveMatch *lm, int64_t now_ms,
                                                    char *buf, size_t cap);
SH_API size_t        sh_live_match_emit_private_json(const ShLiveMatch *lm, int32_t seat,
                                                     char *buf, size_t cap);
SH_API size_t        sh_live_match_emit_b_start_json(const ShLiveMatch *lm, int32_t seat,
                                                     int64_t now_ms, char *buf, size_t cap);
SH_API size_t        sh_live_match_emit_field_json(const ShLiveMatch *lm, int32_t seat,
                                                   char *buf, size_t cap);
SH_API size_t        sh_live_match_emit_prep_field_json(const ShLiveMatch *lm, int32_t seat,
                                                        char *buf, size_t cap);
SH_API size_t        sh_live_match_emit_result_json(const ShLiveMatch *lm,
                                                    char *buf, size_t cap);

/* Interns current m.public or m.private directly into lm->state_delta (returns snap_id or 0). */
SH_API uint64_t      sh_live_match_intern_public_delta(ShLiveMatch *lm, int64_t now_ms);
SH_API uint64_t      sh_live_match_intern_private_delta(ShLiveMatch *lm, int32_t seat);

/* =========================================================================
 * Full Live-Match CRC-32 Checkpoint Save & Restore
 * ========================================================================= */

SH_API size_t        sh_live_match_checkpoint_size(const ShLiveMatch *lm);
SH_API ShLiveErr     sh_live_match_checkpoint_save(const ShLiveMatch *lm,
                                                   uint8_t *buf, size_t buf_cap,
                                                   size_t *out_len);
SH_API ShLiveErr     sh_live_match_checkpoint_load(ShLiveMatch *lm,
                                                   const ShLiveMatchConfig *resources_cfg,
                                                   const uint8_t *buf, size_t buf_len);

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_LIVE_MATCH_H */
