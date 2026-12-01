#ifndef STRONGHOLD_SH_LOBBY_H
#define STRONGHOLD_SH_LOBBY_H

#include "stronghold/sh_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Constants & Protocol Limits
 * ========================================================================= */

#define SH_LOBBY_MAX_SEATS        20
#define SH_LOBBY_SOLO_DTO_SEATS   4
#define SH_LOBBY_DEFAULT_CAPACITY 4
#define SH_ROOM_CODE_LEN          4
#define SH_ROOM_LIST_MAX          50
#define SH_ROOM_LIST_MIN_CAPACITY 8
#define SH_PRESENCE_SLICE         200
#define SH_PRESENCE_IN_MATCH_MS   10000
#define SH_LOBBY_GRACE_MS_DEFAULT 60000

#define SH_PLAYER_ID_MAX          24
#define SH_PLAYER_NAME_MAX        40
#define SH_BAND_ID_MAX            24
#define SH_VERSION_STR_MAX        32
#define SH_MODE_ID_MAX            32
#define SH_ROOM_INLINE_SPECS      4

#define SH_LOBBY_DEFAULT_VERSION  "act2autochess"
#define SH_LOBBY_VANILLA_CS       "d59ffff760e1cd27ac5f1154416136b9a1dbfbe330e64a6ab4fd3709e59d0730"
#define SH_VERSION_VOTE_MS_DEFAULT 60000

#define SH_MM_WAIT_MS_DEFAULT     600000
#define SH_MM_ACCEPT_MS_DEFAULT   30000
#define SH_MM_MAX_CAPS            5

#define SH_CDIR_ID_MAX            64
#define SH_CDIR_MAX_VERSIONS      16
#define SH_CDIR_VERSION_WEIGHT    4
#define SH_CDIR_HEARTBEAT_MS      30000
#define SH_CDIR_PREPARE_MS        15000
#define SH_CDIR_TOMBSTONE_MS      60000

#define SH_CODE_ALPHABET          "ABCDEFGHJKLMNPQRSTUVWXYZ"
#define SH_CODE_ALPHABET_LEN      24

/* Experimental option flags bitmask */
#define SH_EXP_REVIVAL             (UINT32_C(1) << 0)
#define SH_EXP_DISABLE_SHARED      (UINT32_C(1) << 1)
#define SH_EXP_DISABLE_DUCK_LORD   (UINT32_C(1) << 2)
#define SH_EXP_DISABLE_LAYER_CAP   (UINT32_C(1) << 3)
#define SH_EXP_DISABLE_HIT_LIMIT   (UINT32_C(1) << 4)
#define SH_EXP_COLLAB_OPS          (UINT32_C(1) << 5)
#define SH_EXP_CONSOLE             (UINT32_C(1) << 6)
#define SH_EXP_UNITE_HUMANS_FIRST  (UINT32_C(1) << 7)
#define SH_EXP_STATIC_POOL_SPLIT   (UINT32_C(1) << 8)
#define SH_EXP_ELO                 (UINT32_C(1) << 9)
#define SH_EXP_ALL_VALID_MASK      ((UINT32_C(1) << 10) - 1u)
#define SH_EXP_PRIVATE_ONLY_MASK   (SH_EXP_COLLAB_OPS | SH_EXP_CONSOLE | SH_EXP_ELO)
#define SH_EXP_QUEUE_ALLOWED_MASK  (SH_EXP_ALL_VALID_MASK & ~SH_EXP_PRIVATE_ONLY_MASK)

/* Matchmaking rule scope bitmask */
#define SH_RULE_STANDARD           (UINT8_C(1) << 0)
#define SH_RULE_EXPERIMENTAL       (UINT8_C(1) << 1)
#define SH_RULE_CUSTOM             (UINT8_C(1) << 2)
#define SH_RULE_WILDCARD_MASK      (SH_RULE_STANDARD | SH_RULE_EXPERIMENTAL)

/* Presence slice selection flags */
#define SH_PRESENCE_LOBBY_ONLY     (UINT32_C(1) << 0)
#define SH_PRESENCE_MATCH_DUE      (UINT32_C(1) << 1)
#define SH_PRESENCE_FORCE_ALL      (UINT32_C(1) << 2)

/* =========================================================================
 * Shared Enums
 * ========================================================================= */

typedef enum ShRoomMode {
    SH_ROOM_SOLO = 0,
    SH_ROOM_COOP = 1
} ShRoomMode;

typedef enum ShDifficulty {
    SH_DIFF_FUNNY  = 0,
    SH_DIFF_NORMAL = 1,
    SH_DIFF_HARD   = 2,
    SH_DIFF_ABYSS  = 3,
    SH_DIFF_COUNT  = 4
} ShDifficulty;

typedef enum ShRoomSource {
    SH_SRC_PRIVATE     = 0,
    SH_SRC_MATCHMAKING = 1
} ShRoomSource;

typedef enum ShLobbyErr {
    SH_LOBBY_OK = 0,
    SH_LOBBY_ERR_BAD_MSG,
    SH_LOBBY_ERR_NOT_FOUND,
    SH_LOBBY_ERR_NOT_IN_ROOM,
    SH_LOBBY_ERR_NOT_HOST,
    SH_LOBBY_ERR_ROOM_FULL,
    SH_LOBBY_ERR_ROOM_STARTED,
    SH_LOBBY_ERR_QUEUED,
    SH_LOBBY_ERR_NOT_READY,
    SH_LOBBY_ERR_SPECTATOR,
    SH_LOBBY_ERR_BAD_TARGET,
    SH_LOBBY_ERR_LIMIT,
    SH_LOBBY_ERR_RATE,
    SH_LOBBY_ERR_MAINTENANCE,
    SH_LOBBY_ERR_SERVER_FULL,
    SH_LOBBY_ERR_ROOM_CODE_TAKEN,
    SH_LOBBY_ERR_WRONG_PHASE,
    SH_LOBBY_ERR_CONTENT_NOT_READY,
    SH_LOBBY_ERR_NO_NODE,
    SH_LOBBY_ERR_ROOM_BUSY,
    SH_LOBBY_ERR_SESSION_BUSY,
    SH_LOBBY_ERR_NODE_CONFLICT,
    SH_LOBBY_ERR_NODE_UNAVAILABLE,
    SH_LOBBY_ERR_ASSIGNMENT_CONFLICT,
    SH_LOBBY_ERR_STALE_ASSIGNMENT,
    SH_LOBBY_ERR_ROLE_CONFLICT,
    SH_LOBBY_ERR_OOM,
    SH_LOBBY_ERR_ALREADY,
    SH_LOBBY_ERR_VERSION_UNKNOWN,
    SH_LOBBY_ERR_VERSION_UNSUPPORTED,
    SH_LOBBY_ERR_VERSION_VOTE,
    SH_LOBBY_ERR_PLUGIN_UNKNOWN
} ShLobbyErr;

typedef enum ShMmReason {
    SH_MM_REASON_NONE = 0,
    SH_MM_REASON_CANCELLED,
    SH_MM_REASON_DISCONNECTED,
    SH_MM_REASON_EXPIRED,
    SH_MM_REASON_UNAVAILABLE,
    SH_MM_REASON_CONFIRMATION_TIMEOUT,
    SH_MM_REASON_ALLOCATION_FAILED,
    SH_MM_REASON_ALLOCATION_TIMEOUT,
    SH_MM_REASON_PEER_CANCELLED,
    SH_MM_REASON_PEER_DISCONNECTED,
    SH_MM_REASON_PEER_LEFT,
    SH_MM_REASON_MAINTENANCE,
    SH_MM_REASON_SHUTDOWN
} ShMmReason;

/* =========================================================================
 * Helper Utilities (Code Packing & Experimental Canonicalization)
 * ========================================================================= */

SH_API uint32_t sh_room_code_pack(const char *code4);
SH_API void     sh_room_code_unpack(uint32_t code_key, char out_code[5]);
SH_API bool     sh_room_code_valid(const char *code4);

SH_API bool     sh_exp_valid_capacity(uint8_t mode, uint8_t capacity);
SH_API bool     sh_exp_valid_multiplier(uint16_t mul_x100);
SH_API uint32_t sh_exp_canonicalize(uint32_t exp_flags, uint8_t mode, uint8_t capacity);
SH_API bool     sh_exp_rule_changed(uint32_t exp_flags, uint16_t hp_mul_x100, uint16_t atk_mul_x100);
SH_API uint64_t sh_exp_option_key(uint32_t exp_flags, uint8_t capacity, uint16_t hp_mul_x100, uint16_t atk_mul_x100);
SH_API bool     sh_exp_key_is_ruled(uint64_t option_key);

/* =========================================================================
 * Part A: O(1) Coop Lobby & Cap Registry (ShLobby)
 * ========================================================================= */

typedef struct ShLobbyCaps {
    uint32_t online_limit;
    uint32_t max_rooms;
    uint32_t max_rooms_per_addr;
    uint32_t max_matches_per_addr;
    uint32_t max_bots;
    uint32_t max_bots_per_addr;
    uint8_t  maintenance;
    uint8_t  max_spectators; /* 0 = default (2); valid range 1..8 (SP_MAX_SPECTATORS) */
} ShLobbyCaps;

#define SH_LOBBY_DEFAULT_MAX_SPECTATORS 2u
#define SH_LOBBY_SPECTATORS_CAP         8u

typedef struct ShCard {
    char     char_id[48];
    char     avatar[48];
    char     bg[64];
    char     look[64];
    char     avatar_look[64];
    int16_t  bg_x;
    int16_t  bg_y;
    int16_t  bg_zoom;
    int16_t  art_x;
    int16_t  art_y;
    int16_t  art_zoom;
    uint32_t trophies;
    uint8_t  has_card;
} ShCard;

typedef struct ShSession {
    uint32_t session_id;
    int32_t  room_idx;
    int32_t  presence_slot;
    int32_t  grace_heap_idx;
    int64_t  last_seen_ms;
    int64_t  disconnected_at_ms;
    int64_t  grace_deadline_ms;
    int64_t  presence_sent_ms;
    int64_t  claim_at_ms;
    uint8_t  has_claim_at;
    uint64_t presence_seq;
    uint64_t addr_hash;
    char     player_id[SH_PLAYER_ID_MAX];
    char     name[SH_PLAYER_NAME_MAX];
    ShCard   card;
    int64_t  card_bucket_ms;
    uint32_t card_bucket_tokens_x100;
    int8_t   seat_idx;
    uint8_t  connected;
    uint8_t  owner;
    uint8_t  in_match;
    uint8_t  is_spectator;
    uint8_t  presence_bucket; /* 0 = offline, 1 = lobby, 2 = match */
    uint8_t  supports_capacity;
    uint8_t  active;
    /* Per-session player settings (heap JSON strings; copied to ShSeat on join/create) */
    char    *loadout_json;
    char    *ops_json;
    char    *not_owned_json;
    char    *diy_json;
    char    *skins_json;
    char     loadout_cs[65];
    char     not_owned_cs[65];
    char     diy_cs[65];
} ShSession;

typedef struct ShSeat {
    int32_t  session_idx; /* -1 for bot or empty */
    uint64_t addr_hash;
    char     player_id[SH_PLAYER_ID_MAX];
    char     name[SH_PLAYER_NAME_MAX];
    char     band_id[SH_BAND_ID_MAX];
    ShCard   card;
    uint8_t  occupied;
    uint8_t  is_bot;
    uint8_t  ready;
    uint8_t  connected;
    uint8_t  left;
    uint8_t  owner;
    uint8_t  revival_vote;  /* 0 = null, 1 = false, 2 = true */
    uint8_t  content_state; /* 0 = ready/default, 1 = loading, 2 = failed */
    char    *loadout_json;
    char    *ops_json;
    char    *not_owned_json;
    char    *diy_json;
    char    *skins_json;
    char     loadout_cs[65];
    char     not_owned_cs[65];
    char     diy_cs[65];
} ShSeat;

typedef struct ShSpectator {
    int32_t  session_idx;
    char     player_id[SH_PLAYER_ID_MAX];
    char     name[SH_PLAYER_NAME_MAX];
    uint8_t  connected;
    uint8_t  owner;
    uint8_t  content_state; /* 0 = ready/default, 1 = loading, 2 = failed */
} ShSpectator;

typedef struct ShAiTakeoverVote {
    uint8_t  active;
    uint32_t vote_id;
    int32_t  applicant_session_idx;
    char     applicant_id[SH_PLAYER_ID_MAX];
    char     applicant_name[SH_PLAYER_NAME_MAX];
    char     bot_id[SH_PLAYER_ID_MAX];
    int32_t  round;
    int64_t  expires_ms;
    uint8_t  eligible_count;
    char     eligible_ids[SH_LOBBY_MAX_SEATS][SH_PLAYER_ID_MAX];
    uint32_t yes_mask;
    uint32_t no_mask;
} ShAiTakeoverVote;

#define SH_AI_TAKEOVER_MAX_VOTES 4u
#define SH_MAX_HP_PLAN_SEGS      6u

typedef struct ShEnemyHpSeg {
    uint8_t  from_round; /* 1..20, first segment == 1, strictly ascending */
    uint16_t mul_x100;   /* one of {100, 125, 150, 200, 250, 300, 500} */
} ShEnemyHpSeg;

typedef struct ShRoom {
    uint32_t code_key;
    uint32_t version_hash;
    uint32_t exp_flags;
    uint32_t dirty_gen;
    int32_t  host_session_idx;
    int32_t  listed_slot;
    int64_t  created_at_ms;
    uint64_t owner_addr_hash;
    uint64_t charged_addrs[SH_LOBBY_MAX_SEATS];
    uint64_t match_addrs[SH_LOBBY_MAX_SEATS];
    uint16_t enemy_hp_mul_x100;
    uint16_t enemy_atk_mul_x100;
    uint8_t  enemy_hp_plan_len;
    ShEnemyHpSeg enemy_hp_plan[SH_MAX_HP_PLAN_SEGS];
    uint8_t  mode;
    uint8_t  difficulty;
    uint8_t  source;
    uint8_t  capacity;
    uint8_t  charged_addr_count;
    uint8_t  match_addr_count;
    uint8_t  bot_count;
    uint8_t  filled_count;
    uint8_t  active_human_count;
    uint8_t  listed;
    uint8_t  test;
    uint8_t  modded;
    uint8_t  queued;
    uint8_t  in_match;
    uint8_t  manual_pending;
    uint8_t  ai_picks_last;
    uint8_t  ai_takeover;
    uint8_t  disposed;
    uint8_t  active;
    char     code[5];
    char     version_str[SH_VERSION_STR_MAX];
    ShSeat   seats[SH_LOBBY_MAX_SEATS];
    uint32_t spectator_count;
    uint32_t spectator_cap;
    ShSpectator  spec_inline[SH_ROOM_INLINE_SPECS];
    ShSpectator *spec_heap;

    /* Extended room settings, official version vote & post-match likes */
    uint8_t  solo_unlimited;
    char     mode_id[SH_MODE_ID_MAX];
    uint8_t  version_vote_active;
    uint32_t version_vote_id;
    uint32_t version_vote_seq;
    int64_t  version_vote_expires_ms;
    int64_t  version_propose_at_ms;
    int64_t  version_retry_at_ms;
    uint8_t  version_vote_voided;
    char     version_vote_proposer[SH_PLAYER_ID_MAX];
    char     version_vote_target[SH_VERSION_STR_MAX];
    uint8_t  version_vote_voter_count;
    char     version_vote_voters[SH_LOBBY_MAX_SEATS][SH_PLAYER_ID_MAX];
    uint32_t version_vote_agreed_mask;
    uint32_t match_no;
    uint8_t  likes_active;
    uint8_t  likes_player_count;
    char     likes_players[SH_LOBBY_MAX_SEATS][SH_PLAYER_ID_MAX];
    uint8_t  likes_counts[SH_LOBBY_MAX_SEATS];
    uint32_t likes_given_mask[SH_LOBBY_MAX_SEATS];

    /* AI takeover votes & post-match result replay */
    uint32_t         ai_takeover_seq;
    ShAiTakeoverVote ai_takeover_votes[SH_AI_TAKEOVER_MAX_VOTES];
    char            *last_result_pub_json;
    char            *last_result_json;
    uint32_t         result_replay_mask;
} ShRoom;

typedef struct ShRoomListEntry {
    int32_t  room_idx;
    uint32_t code_key;
    uint32_t version_hash;
    uint32_t exp_flags;
    int64_t  created_at_ms;
    uint16_t enemy_hp_mul_x100;
    uint16_t enemy_atk_mul_x100;
    uint8_t  enemy_hp_plan_len;
    ShEnemyHpSeg enemy_hp_plan[SH_MAX_HP_PLAN_SEGS];
    uint8_t  humans;
    uint8_t  filled;
    uint8_t  capacity;
    uint8_t  free_seats;
    uint8_t  difficulty;
    char     code[5];
    char     host_name[SH_PLAYER_NAME_MAX];
    char     version_str[SH_VERSION_STR_MAX];
} ShRoomListEntry;

typedef struct ShLobbyExpireEvent {
    int32_t  session_idx;
    uint32_t session_id;
    int32_t  room_idx;
    uint32_t room_code_key;
    int32_t  new_host_session_idx;
    uint8_t  room_disposed;
} ShLobbyExpireEvent;

typedef struct ShLobbyRoomCreateOpts {
    uint8_t  mode;
    uint8_t  difficulty;
    uint8_t  source;
    uint8_t  capacity;
    uint32_t exp_flags;
    uint16_t enemy_hp_mul_x100;
    uint16_t enemy_atk_mul_x100;
    uint8_t  enemy_hp_plan_len;
    ShEnemyHpSeg enemy_hp_plan[SH_MAX_HP_PLAN_SEGS];
    uint32_t version_hash;
    const char *version_str;
    const char *fixed_code;
    uint8_t  test;
    uint8_t  modded;
    uint8_t  listed;
    uint8_t  solo_unlimited;
    const char *mode_id;
} ShLobbyRoomCreateOpts;

typedef struct ShLobby ShLobby;

SH_API ShLobby *sh_lobby_create(uint32_t initial_sessions, uint32_t initial_rooms);
SH_API void     sh_lobby_destroy(ShLobby *lobby);
SH_API void     sh_lobby_seed_rng(ShLobby *lobby, uint64_t seed);
SH_API void     sh_lobby_set_caps(ShLobby *lobby, const ShLobbyCaps *caps);
SH_API void     sh_lobby_get_caps(const ShLobby *lobby, ShLobbyCaps *out_caps);
SH_API void     sh_lobby_set_grace_ms(ShLobby *lobby, int64_t grace_ms);

/* Session lifecycle */
SH_API int32_t  sh_lobby_register_session(ShLobby *lobby, const char *player_id, const char *name,
                                          uint64_t addr_hash, bool owner, int64_t now_ms,
                                          ShLobbyErr *out_err);
SH_API void     sh_lobby_unregister_session(ShLobby *lobby, int32_t session_idx, int64_t now_ms);
SH_API int32_t  sh_lobby_find_session_by_id(const ShLobby *lobby, uint32_t session_id);
SH_API int32_t  sh_lobby_find_session_by_player(const ShLobby *lobby, const char *player_id);
SH_API const ShSession *sh_lobby_get_session(const ShLobby *lobby, int32_t session_idx);
SH_API ShLobbyErr sh_lobby_set_connected(ShLobby *lobby, int32_t session_idx, bool connected, int64_t now_ms);

/* O(1) Cap checks & counters */
SH_API ShLobbyErr sh_lobby_check_room_cap(const ShLobby *lobby, uint64_t addr_hash, int32_t leaving_room_idx);
SH_API ShLobbyErr sh_lobby_check_batch_room_cap(const ShLobby *lobby, const uint64_t *addr_hashes, uint32_t count,
                                                const int32_t *leaving_room_idxs, uint32_t leaving_count);
SH_API ShLobbyErr sh_lobby_check_match_cap(const ShLobby *lobby, const uint64_t *addr_hashes, uint32_t count);
SH_API ShLobbyErr sh_lobby_check_bot_cap(const ShLobby *lobby, int32_t room_idx);

SH_API uint32_t sh_lobby_online_count(const ShLobby *lobby);
SH_API uint32_t sh_lobby_room_count(const ShLobby *lobby);
SH_API uint32_t sh_lobby_bot_count(const ShLobby *lobby);
SH_API uint32_t sh_lobby_listed_count(const ShLobby *lobby);
SH_API uint64_t sh_lobby_presence_seq(const ShLobby *lobby);

/* Room lookup & mutations */
SH_API int32_t  sh_lobby_find_room_by_code(const ShLobby *lobby, const char *code4);
SH_API int32_t  sh_lobby_find_room_by_key(const ShLobby *lobby, uint32_t code_key);
SH_API const ShRoom *sh_lobby_get_room(const ShLobby *lobby, int32_t room_idx);
SH_API const ShSpectator *sh_lobby_room_spectators(const ShRoom *room, uint32_t *out_count);

SH_API int32_t    sh_lobby_create_room(ShLobby *lobby, int32_t host_session_idx,
                                       const ShLobbyRoomCreateOpts *opts, int64_t now_ms,
                                       ShLobbyErr *out_err);
SH_API int32_t    sh_lobby_create_matchmade_room(ShLobby *lobby, const int32_t *session_idxs, uint32_t count,
                                                 const ShLobbyRoomCreateOpts *opts, int64_t now_ms,
                                                 ShLobbyErr *out_err);
SH_API ShLobbyErr sh_lobby_join_room(ShLobby *lobby, int32_t session_idx, uint32_t code_key, int64_t now_ms);
SH_API ShLobbyErr sh_lobby_leave_room(ShLobby *lobby, int32_t session_idx, int64_t now_ms, bool *out_disposed);
SH_API ShLobbyErr sh_lobby_dispose_room(ShLobby *lobby, int32_t room_idx);
SH_API ShLobbyErr sh_lobby_set_ready(ShLobby *lobby, int32_t session_idx, bool ready);
SH_API ShLobbyErr sh_lobby_add_bot(ShLobby *lobby, int32_t host_session_idx, const char *bot_name,
                                   const char *band_id, int8_t *out_seat);
SH_API ShLobbyErr sh_lobby_remove_bot(ShLobby *lobby, int32_t host_session_idx, int8_t seat_idx);
SH_API ShLobbyErr sh_lobby_set_experimental(ShLobby *lobby, int32_t host_session_idx,
                                            uint32_t exp_flags, uint8_t new_capacity,
                                            uint16_t enemy_hp_mul_x100, uint16_t enemy_atk_mul_x100);
SH_API ShLobbyErr sh_lobby_set_experimental_ex(ShLobby *lobby, int32_t host_session_idx,
                                               uint32_t exp_flags, uint8_t new_capacity,
                                               uint16_t enemy_hp_mul_x100, uint16_t enemy_atk_mul_x100,
                                               const ShEnemyHpSeg *hp_plan, uint8_t hp_plan_len);
SH_API size_t     sh_lobby_format_experimental_json(uint32_t exp_flags, uint8_t mode, uint8_t capacity,
                                                    uint16_t hp_mul_x100, uint16_t atk_mul_x100,
                                                    const ShEnemyHpSeg *hp_plan, uint8_t hp_plan_len,
                                                    char *buf, size_t cap);
SH_API bool       sh_exp_valid_hp_plan(const ShEnemyHpSeg *plan, uint8_t len);
SH_API uint8_t    sh_exp_canonical_hp_plan(const ShEnemyHpSeg *in, uint8_t in_len,
                                           ShEnemyHpSeg *out, uint16_t *out_flat_mul);
SH_API uint16_t   sh_exp_hp_mul_for_round(uint16_t hp_mul_x100, const ShEnemyHpSeg *plan,
                                          uint8_t plan_len, int32_t round);
SH_API uint64_t   sh_exp_option_key_ex(uint32_t exp_flags, uint8_t capacity,
                                       uint16_t hp_mul_x100, uint16_t atk_mul_x100,
                                       const ShEnemyHpSeg *hp_plan, uint8_t hp_plan_len);
SH_API ShLobbyErr sh_lobby_set_listed(ShLobby *lobby, int32_t host_session_idx, bool listed);
SH_API ShLobbyErr sh_lobby_set_queued(ShLobby *lobby, int32_t room_idx, bool queued);
SH_API ShLobbyErr sh_lobby_set_manual_pending(ShLobby *lobby, int32_t room_idx, bool manual_pending);
SH_API ShLobbyErr sh_lobby_start_match(ShLobby *lobby, int32_t room_idx, int64_t now_ms);
SH_API ShLobbyErr sh_lobby_end_match(ShLobby *lobby, int32_t room_idx, int64_t now_ms);
SH_API ShLobbyErr sh_lobby_spectate(ShLobby *lobby, int32_t session_idx, uint32_t code_key);
SH_API ShLobbyErr sh_lobby_become_spectator(ShLobby *lobby, int32_t session_idx);

/* Extended room settings, moderation, likes & version voting */
SH_API const char *sh_lobby_mode_id(uint8_t mode, uint8_t difficulty);
SH_API ShLobbyErr sh_lobby_set_difficulty(ShLobby *lobby, int32_t host_session_idx, uint8_t difficulty);
SH_API ShLobbyErr sh_lobby_set_mode(ShLobby *lobby, int32_t host_session_idx, uint8_t new_mode);
SH_API ShLobbyErr sh_lobby_set_mode_id(ShLobby *lobby, int32_t host_session_idx, const char *mode_id);
SH_API ShLobbyErr sh_lobby_set_solo_unlimited(ShLobby *lobby, int32_t host_session_idx, bool on);
SH_API ShLobbyErr sh_lobby_set_bot_band(ShLobby *lobby, int32_t host_session_idx, int8_t seat_idx, const char *band_id);
SH_API ShLobbyErr sh_lobby_set_ai_picks_last(ShLobby *lobby, int32_t host_session_idx, bool on);
SH_API ShLobbyErr sh_lobby_set_ai_takeover(ShLobby *lobby, int32_t host_session_idx, bool on);
SH_API ShLobbyErr sh_lobby_rebind_ai_seat(ShLobby *lobby, int32_t room_idx,
                                          int32_t applicant_session_idx, const char *bot_pid,
                                          int8_t *out_seat_idx);
SH_API void       sh_lobby_set_result_replay(ShLobby *lobby, int32_t room_idx,
                                             const char *pub_json, const char *res_json,
                                             uint32_t seat_mask);
SH_API void       sh_lobby_clear_result_replay_seat(ShLobby *lobby, int32_t room_idx, int8_t seat_idx);
SH_API ShLobbyErr sh_lobby_kick_seat(ShLobby *lobby, int32_t host_session_idx, int8_t seat_idx,
                                     const char *opt_player_id, int64_t now_ms,
                                     int32_t *out_kicked_session_idx);
SH_API ShLobbyErr sh_lobby_remove_spectator(ShLobby *lobby, int32_t host_session_idx,
                                            const char *player_id, int32_t *out_removed_session_idx);
SH_API ShLobbyErr sh_lobby_like(ShLobby *lobby, int32_t session_idx, const char *target_player_id,
                                char *out_likes_json, size_t out_cap, int32_t *out_json_len);
SH_API int32_t    sh_lobby_emit_likes_mine_json(const ShLobby *lobby, int32_t room_idx,
                                                const char *player_id, char *buf, size_t cap);
SH_API ShLobbyErr sh_lobby_set_loadout(ShLobby *lobby, int32_t session_idx,
                                       const char *loadout_json, const char *ops_json, const char *cs);
SH_API ShLobbyErr sh_lobby_set_ownership(ShLobby *lobby, int32_t session_idx,
                                         const char *not_owned_json, const char *cs);
SH_API ShLobbyErr sh_lobby_set_diy(ShLobby *lobby, int32_t session_idx,
                                   const char *diy_json, const char *cs);
SH_API ShLobbyErr sh_lobby_set_skins(ShLobby *lobby, int32_t session_idx, const char *skins_json);
SH_API ShLobbyErr sh_lobby_set_content_ready(ShLobby *lobby, int32_t session_idx, const char *cs, bool ok);
SH_API ShLobbyErr sh_lobby_set_supports_capacity(ShLobby *lobby, int32_t session_idx, bool supported);
SH_API ShLobbyErr sh_lobby_set_card(ShLobby *lobby, int32_t session_idx, const ShCard *card,
                                    int64_t now_ms, bool *out_broadcast);
SH_API ShLobbyErr sh_lobby_propose_version(ShLobby *lobby, int32_t host_session_idx, const char *version,
                                           int64_t now_ms, bool *out_switched);
SH_API ShLobbyErr sh_lobby_version_vote(ShLobby *lobby, int32_t session_idx, uint32_t vote_id, bool agree,
                                        int64_t now_ms, bool *out_switched, bool *out_declined);
SH_API ShLobbyErr sh_lobby_cancel_version_vote(ShLobby *lobby, int32_t host_session_idx, uint32_t vote_id);

struct ShVersionSets;
SH_API void     sh_lobby_set_versions(ShLobby *lobby, const struct ShVersionSets *versions,
                                      int64_t version_vote_ms, int64_t version_retry_ms);
SH_API uint32_t sh_lobby_sweep_version_votes(ShLobby *lobby, int64_t now_ms,
                                             int32_t *out_expired_rooms, uint32_t max_out);

/* Public listed room directory & direct JSON emitters */
SH_API uint32_t sh_lobby_list_rooms(ShLobby *lobby, ShRoomListEntry *out_entries, uint32_t max_out);
SH_API int32_t  sh_lobby_emit_room_list_json(ShLobby *lobby, char *buf, size_t cap);
SH_API int32_t  sh_lobby_emit_presence_json(const ShLobby *lobby, uint64_t seq, int64_t now_ms, char *buf, size_t cap);
SH_API uint32_t sh_lobby_max_spectators(const ShLobby *lobby);
SH_API int32_t  sh_lobby_emit_room_state_json(const ShLobby *lobby, int32_t room_idx, int64_t now_ms, char *buf, size_t cap);

/* Presence slicing & O(expired log N) grace timer sweeper */
SH_API uint32_t sh_lobby_collect_presence_slice(ShLobby *lobby, int64_t now_ms, uint32_t flags,
                                                uint32_t *cursor_inout, int32_t *out_session_idxs, uint32_t max_out);
SH_API uint32_t sh_lobby_sweep_expired(ShLobby *lobby, int64_t now_ms,
                                       ShLobbyExpireEvent *out_events, uint32_t max_events);

/* =========================================================================
 * Part B: Exact Coop Matchmaking Engine (ShMatchmaker)
 * ========================================================================= */

typedef struct ShMmConfig {
    uint32_t max_entries;
    uint32_t max_per_addr;
    int64_t  wait_ms;
    int64_t  accept_ms;
} ShMmConfig;

typedef struct ShMmJoinReq {
    uint32_t matchmaking_ver;
    uint32_t version_hash;
    uint32_t room_code_key;  /* 0 = lone ticket, non-zero = room party */
    uint8_t  is_room_party;
    uint8_t  member_count;   /* 1..20 */
    uint32_t member_session_ids[SH_LOBBY_MAX_SEATS];
    uint64_t member_addr_hashes[SH_LOBBY_MAX_SEATS];
    uint8_t  diff_count;     /* 1..4 */
    uint8_t  diffs[SH_DIFF_COUNT];
    uint8_t  cap_count;      /* 1..5 */
    uint8_t  caps[SH_MM_MAX_CAPS];
    uint8_t  rules_mask;     /* SH_RULE_STANDARD | SH_RULE_EXPERIMENTAL | SH_RULE_CUSTOM */
    uint32_t exp_flags;
    uint16_t enemy_hp_mul_x100;
    uint16_t enemy_atk_mul_x100;
    uint8_t  enemy_hp_plan_len;
    ShEnemyHpSeg enemy_hp_plan[SH_MAX_HP_PLAN_SEGS];
} ShMmJoinReq;

typedef struct ShMmParty {
    uint32_t party_id;
    uint64_t sequence;
    uint32_t matchmaking_ver;
    uint32_t version_hash;
    uint32_t room_code_key;
    int32_t  offer_idx;
    int64_t  joined_at_ms;
    int64_t  expires_at_ms;
    uint32_t exp_flags;
    uint16_t enemy_hp_mul_x100;
    uint16_t enemy_atk_mul_x100;
    uint8_t  enemy_hp_plan_len;
    ShEnemyHpSeg enemy_hp_plan[SH_MAX_HP_PLAN_SEGS];
    uint8_t  size;
    uint8_t  is_room_party;
    uint8_t  has_custom_config;
    uint8_t  rules_mask;   /* wildcards only: STANDARD / EXPERIMENTAL */
    uint8_t  asked_mask;   /* STANDARD / EXPERIMENTAL / CUSTOM */
    uint8_t  diff_count;
    uint8_t  diffs[SH_DIFF_COUNT];
    uint8_t  cap_count;
    uint8_t  caps[SH_MM_MAX_CAPS];
    uint8_t  active_diff;
    uint8_t  active_required;
    uint8_t  last_reason;
    uint8_t  active;
    uint32_t member_session_ids[SH_LOBBY_MAX_SEATS];
    uint64_t member_addr_hashes[SH_LOBBY_MAX_SEATS];
    uint32_t member_ticket_ids[SH_LOBBY_MAX_SEATS];
    uint8_t  member_accepted[SH_LOBBY_MAX_SEATS];
} ShMmParty;

typedef struct ShMmOffer {
    uint32_t offer_id;
    uint32_t matchmaking_ver;
    uint32_t version_hash;
    uint64_t option_key;
    uint32_t exp_flags;
    uint16_t enemy_hp_mul_x100;
    uint16_t enemy_atk_mul_x100;
    uint8_t  enemy_hp_plan_len;
    ShEnemyHpSeg enemy_hp_plan[SH_MAX_HP_PLAN_SEGS];
    int64_t  deadline_ms;
    uint8_t  difficulty;
    uint8_t  required;
    uint8_t  party_count;
    uint8_t  accepted_count;
    uint8_t  allocation_pending;
    uint8_t  active;
    int32_t  party_idxs[SH_LOBBY_MAX_SEATS];
} ShMmOffer;

typedef struct ShMatchmaker ShMatchmaker;

SH_API ShMatchmaker *sh_mm_create(const ShMmConfig *cfg);
SH_API void          sh_mm_destroy(ShMatchmaker *mm);
SH_API void          sh_mm_set_paused(ShMatchmaker *mm, bool paused);
SH_API void          sh_mm_clear(ShMatchmaker *mm, ShMmReason reason);

SH_API int32_t    sh_mm_join(ShMatchmaker *mm, const ShMmJoinReq *req, int64_t now_ms, ShLobbyErr *out_err);
SH_API uint32_t   sh_mm_pump_pools(ShMatchmaker *mm, int64_t now_ms, int32_t *out_offer_idxs, uint32_t max_out);
SH_API ShLobbyErr sh_mm_accept(ShMatchmaker *mm, uint32_t session_id, uint32_t ticket_id, uint32_t offer_id,
                               int64_t now_ms, bool *out_all_accepted);
SH_API ShLobbyErr sh_mm_set_allocation_pending(ShMatchmaker *mm, int32_t offer_idx, int64_t deadline_ms);
SH_API ShLobbyErr sh_mm_commit_offer(ShMatchmaker *mm, int32_t offer_idx);
SH_API uint32_t   sh_mm_break_offer(ShMatchmaker *mm, int32_t offer_idx, uint32_t removed_party_mask,
                                    ShMmReason reason);
SH_API ShLobbyErr sh_mm_cancel(ShMatchmaker *mm, uint32_t session_id, uint32_t ticket_id, int64_t now_ms);
SH_API bool       sh_mm_remove_session(ShMatchmaker *mm, uint32_t session_id, ShMmReason reason, int64_t now_ms);
SH_API uint32_t   sh_mm_sweep(ShMatchmaker *mm, int64_t now_ms);

/* Queries (O(1)) */
SH_API uint32_t         sh_mm_waiting_population(const ShMatchmaker *mm, uint32_t matchmaking_ver,
                                                 uint32_t version_hash, uint8_t difficulty, uint8_t required);
SH_API uint32_t         sh_mm_entry_count(const ShMatchmaker *mm);
SH_API uint32_t         sh_mm_party_count(const ShMatchmaker *mm);
SH_API uint32_t         sh_mm_offer_count(const ShMatchmaker *mm);
SH_API int32_t          sh_mm_find_party_by_session(const ShMatchmaker *mm, uint32_t session_id);
SH_API const ShMmParty *sh_mm_get_party(const ShMatchmaker *mm, int32_t party_idx);
SH_API const ShMmOffer *sh_mm_get_offer(const ShMatchmaker *mm, int32_t offer_idx);

/* =========================================================================
 * Part C: Exact Cluster Node Directory (ShClusterDir)
 * ========================================================================= */

typedef struct ShClusterDirConfig {
    int64_t heartbeat_ms;
    int64_t prepare_ms;
    int64_t tombstone_ms;
} ShClusterDirConfig;

typedef struct ShClusterNodeReg {
    const char *node_id;
    const char *generation;
    const char *build;
    uint32_t    protocol;
    uint32_t    capacity;
} ShClusterNodeReg;

typedef struct ShClusterHeartbeat {
    const char     *generation;
    bool            ready;
    uint32_t        matches;
    const uint32_t *versions;
    uint8_t         version_count;
    const uint32_t *host_versions;
    const uint32_t *host_matches;
    uint8_t         host_count;
    uint8_t         version_host_limit;
} ShClusterHeartbeat;

typedef struct ShClusterPrepareReq {
    const char     *assignment_id;
    uint32_t        room_code_key;
    const char     *build;
    uint32_t        protocol;
    uint8_t         mode;
    uint8_t         capacity;
    uint32_t        exp_flags;
    uint16_t        enemy_hp_mul_x100;
    uint16_t        enemy_atk_mul_x100;
    uint32_t        version_hash;     /* 0 = default version */
    const char     *pin_node_id;      /* NULL = auto-place */
    const uint32_t *session_ids;
    uint8_t         session_count;
    uint32_t        departed_mask;    /* bitmask over session_ids[0..session_count-1] */
} ShClusterPrepareReq;

typedef enum ShClusterAssignState {
    SH_CDIR_PREPARED  = 0,
    SH_CDIR_COMMITTED = 1
} ShClusterAssignState;

typedef struct ShClusterAssignment {
    char     assignment_id[SH_CDIR_ID_MAX];
    char     node_id[SH_CDIR_ID_MAX];
    char     generation[SH_CDIR_ID_MAX];
    char     build[SH_CDIR_ID_MAX];
    uint32_t room_code_key;
    uint32_t protocol;
    uint32_t exp_flags;
    uint32_t version_hash;
    uint16_t enemy_hp_mul_x100;
    uint16_t enemy_atk_mul_x100;
    int64_t  created_at_ms;
    int64_t  expires_at_ms;
    uint8_t  mode;
    uint8_t  capacity;
    uint8_t  state;
    uint8_t  session_count;
    uint32_t session_ids[SH_LOBBY_MAX_SEATS];
    uint8_t  owner_available;
} ShClusterAssignment;

typedef struct ShClusterDir ShClusterDir;

SH_API ShClusterDir *sh_cdir_create(const ShClusterDirConfig *cfg);
SH_API void          sh_cdir_destroy(ShClusterDir *dir);

SH_API ShLobbyErr sh_cdir_register(ShClusterDir *dir, const ShClusterNodeReg *reg, int64_t now_ms);
SH_API bool       sh_cdir_heartbeat(ShClusterDir *dir, const char *node_id, const ShClusterHeartbeat *hb, int64_t now_ms);
SH_API bool       sh_cdir_disable(ShClusterDir *dir, const char *node_id);

SH_API ShLobbyErr sh_cdir_prepare(ShClusterDir *dir, const ShClusterPrepareReq *req, int64_t now_ms,
                                  ShClusterAssignment *out_view);
SH_API ShLobbyErr sh_cdir_commit(ShClusterDir *dir, const char *assignment_id, int64_t now_ms,
                                 ShClusterAssignment *out_view);
SH_API bool       sh_cdir_abort(ShClusterDir *dir, const char *assignment_id, int64_t now_ms);
SH_API bool       sh_cdir_release(ShClusterDir *dir, const char *assignment_id, int64_t now_ms);

SH_API ShLobbyErr sh_cdir_attach_spectator(ShClusterDir *dir, const char *assignment_id, uint32_t session_id);
SH_API bool       sh_cdir_detach_spectator(ShClusterDir *dir, const char *assignment_id, uint32_t session_id);
SH_API ShLobbyErr sh_cdir_attach_player(ShClusterDir *dir, const char *assignment_id, uint32_t session_id);
SH_API bool       sh_cdir_detach_player(ShClusterDir *dir, const char *assignment_id, uint32_t session_id);

SH_API bool       sh_cdir_by_room(const ShClusterDir *dir, uint32_t room_code_key, ShClusterAssignment *out_view);
SH_API bool       sh_cdir_by_session(const ShClusterDir *dir, uint32_t session_id, ShClusterAssignment *out_view);
SH_API uint32_t   sh_cdir_sweep(ShClusterDir *dir, int64_t now_ms);
SH_API uint32_t   sh_cdir_node_load(const ShClusterDir *dir, const char *node_id);

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_LOBBY_H */
