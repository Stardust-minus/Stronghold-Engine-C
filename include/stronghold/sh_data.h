#ifndef STRONGHOLD_SH_DATA_H
#define STRONGHOLD_SH_DATA_H

#include "sh_types.h"
#include "sh_grid.h"
#include "sh_sim.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Immutable Read-Only GameData Store Capacities
 * ========================================================================= */

#define SH_DATA_MAX_STAGES          32
#define SH_DATA_MAX_STAGE_DEVICES   80
#define SH_DATA_MAX_ENEMIES         512
#define SH_DATA_MAX_WAVES           128
#define SH_DATA_MAX_WAVE_ROUTES     32
#define SH_DATA_MAX_WAVE_CKPTS      24
#define SH_DATA_MAX_WAVE_SPAWNS     64
#define SH_DATA_MAX_CHESS           512
#define SH_DATA_MAX_BONDS           64
#define SH_DATA_MAX_ITEMS           256
#define SH_DATA_MAX_BANDS           64
#define SH_DATA_MAX_BOSSES          32
#define SH_DATA_MAX_TOKENS          64
#define SH_DATA_MAX_GARRISONS       512

#define SH_DATA_MAX_BB              32
#define SH_DATA_MAX_CHESS_BONDS     6
#define SH_DATA_MAX_CHESS_GARRISONS 4
#define SH_DATA_MAX_BOND_THRESHOLDS 4
#define SH_DATA_MAX_TIERS           6

/* Open-addressed FNV-1a lookup table sizes (power-of-2, >= 2x max count) */
#define SH_DATA_HT_STAGES           64
#define SH_DATA_HT_ENEMIES          1024
#define SH_DATA_HT_WAVES            256
#define SH_DATA_HT_CHESS            1024
#define SH_DATA_HT_BONDS            128
#define SH_DATA_HT_ITEMS            512
#define SH_DATA_HT_BANDS            128
#define SH_DATA_HT_BOSSES           64
#define SH_DATA_HT_TOKENS           128
#define SH_DATA_HT_GARRISONS        1024

/* =========================================================================
 * Enemy Ability & Race Tag Bitmasks (O(1) dispatch for content modules)
 * ========================================================================= */

#define SH_EAB_FLY                  (UINT64_C(1) << 0)
#define SH_EAB_RANGED               (UINT64_C(1) << 1)
#define SH_EAB_NO_ATTACK            (UINT64_C(1) << 2)
#define SH_EAB_STATIC_BODY          (UINT64_C(1) << 3)
#define SH_EAB_NOT_COUNT_IN_TOTAL   (UINT64_C(1) << 4)
#define SH_EAB_TOKEN_ONLY           (UINT64_C(1) << 5)
#define SH_EAB_HAS_HIT_AREA         (UINT64_C(1) << 6)
#define SH_EAB_HAS_SKILLS           (UINT64_C(1) << 7)
#define SH_EAB_HAS_TALENT           (UINT64_C(1) << 8)
#define SH_EAB_HAS_SUMMONS          (UINT64_C(1) << 9)
#define SH_EAB_ARTS_DMG             (UINT64_C(1) << 10)
#define SH_EAB_STEALTH              (UINT64_C(1) << 11)
#define SH_EAB_UNBLOCKABLE          (UINT64_C(1) << 12)
#define SH_EAB_FLOAT                (UINT64_C(1) << 13)
#define SH_EAB_EXPLODE              (UINT64_C(1) << 14)
#define SH_EAB_SPLIT                (UINT64_C(1) << 15)
#define SH_EAB_SHIELD               (UINT64_C(1) << 16)
#define SH_EAB_HEAL                 (UINT64_C(1) << 17)
#define SH_EAB_REVIVE               (UINT64_C(1) << 18)
#define SH_EAB_ELEMENTAL            (UINT64_C(1) << 19)
#define SH_EAB_AURA                 (UINT64_C(1) << 20)
#define SH_EAB_BOSS                 (UINT64_C(1) << 21)
#define SH_EAB_ELITE                (UINT64_C(1) << 22)

#define SH_ETAG_ANIMATED            (UINT32_C(1) << 0)
#define SH_ETAG_COLLAPSAL           (UINT32_C(1) << 1)
#define SH_ETAG_DRONE               (UINT32_C(1) << 2)
#define SH_ETAG_INFECTION           (UINT32_C(1) << 3)
#define SH_ETAG_MACHINE             (UINT32_C(1) << 4)
#define SH_ETAG_MUTANT              (UINT32_C(1) << 5)
#define SH_ETAG_ORIGEN              (UINT32_C(1) << 6)
#define SH_ETAG_ORIGINIUMARTS       (UINT32_C(1) << 7)
#define SH_ETAG_SARKAZ              (UINT32_C(1) << 8)
#define SH_ETAG_SEAMONSTER          (UINT32_C(1) << 9)

/* Boss difficulty index for blood_point[4] */
typedef enum ShDifficultyIdx {
    SH_DIFF_FUNNY  = 0,
    SH_DIFF_NORMAL = 1,
    SH_DIFF_HARD   = 2,
    SH_DIFF_ABYSS  = 3
} ShDifficultyIdx;

/* =========================================================================
 * Blackboard Key-Value Entry
 * ========================================================================= */

typedef struct ShBbEntry {
    char key[48];
    double val;
} ShBbEntry;

/* =========================================================================
 * Data Records
 * ========================================================================= */

typedef struct ShStageDevice {
    char key[48];
    int32_t r;
    int32_t c;
    uint8_t dir;       /* ShDir */
    bool hidden;
    bool active;
    char type[32];     /* role / device type */
} ShStageDevice;

typedef struct ShStageDef {
    char id[48];
    char name[64];
    int32_t weight;
    bool active;
    char rows[SH_ROWS][SH_COLS + 1];
    ShGrid grid;       /* parsed rows + custom legend + finalized + sh_grid_prewarm() */
    int32_t device_count;
    ShStageDevice devices[SH_DATA_MAX_STAGE_DEVICES];
} ShStageDef;

typedef struct ShEnemyDef {
    char key[64];
    char name[64];
    uint8_t rank;      /* ShEnemyRank */
    bool apply_way_melee;
    bool not_count_in_total;
    bool static_body;
    ShUnitBase base;
    ShAttackProfile profile;
    ShHitArea hit_area;
    uint8_t motion;    /* ShMotion */
    int32_t lpr;
    int32_t block_weight;
    uint64_t ability_flags; /* SH_EAB_* */
    uint32_t ability_tags;  /* SH_ETAG_* */
    ShBbEntry bb[SH_DATA_MAX_BB];
    int32_t bb_count;
} ShEnemyDef;

typedef struct ShWaveCheckpoint {
    uint8_t type;      /* ShLegType */
    int16_t r;
    int16_t c;
    double wait_time;
} ShWaveCheckpoint;

typedef struct ShWaveRoute {
    uint8_t motion;    /* ShMotion */
    int16_t start_r;
    int16_t start_c;
    int16_t end_r;
    int16_t end_c;
    int32_t checkpoint_count;
    ShWaveCheckpoint checkpoints[SH_DATA_MAX_WAVE_CKPTS];
} ShWaveRoute;

typedef struct ShWaveSpawn {
    double time;
    char enemy_key[64];
    int32_t enemy_idx; /* resolved index into ShDataStore.enemies[], or -1 */
    int32_t count;
    double interval;
    int32_t route_idx;
    char tag[24];
} ShWaveSpawn;

typedef struct ShWaveDef {
    char id[48];
    uint8_t kind;      /* ShBattleKind (normal|unite|boss|hidden) */
    bool solo;
    char boss_id[32];
    double max_play_time;
    double dp_init;
    double dp_per_sec;
    double dp_max;
    int32_t char_limit;
    double move_mul;
    int32_t route_count;
    ShWaveRoute routes[SH_DATA_MAX_WAVE_ROUTES];
    int32_t spawn_count;
    ShWaveSpawn spawns[SH_DATA_MAX_WAVE_SPAWNS];
} ShWaveDef;

typedef struct ShChessDef {
    char chess_id[48];
    char base_id[48];
    char golden_id[48];
    char char_id[48];
    char name[64];
    char profession[24];
    char sub_profession[32];
    bool is_golden;
    bool is_diy;
    bool visible;
    int32_t tier;      /* 1..6 */
    int32_t price;
    int32_t pool_copies;
    bool position_ground;
    int8_t skill_index;          /* 0-based skill index from skill.index / backup.skillIndex, or -1 */
    char projectile[24];         /* official projectile key from chess.json (arrow/bolt/orb/bomb/...) */
    ShUnitBase base;
    ShAttackProfile profile;
    ShSkill skill;
    int32_t rel_range_rc[SH_MAX_RANGE_CELLS * 2];
    int32_t rel_range_count;
    char bond_ids[SH_DATA_MAX_CHESS_BONDS][32];
    int32_t bond_count;
    char garrison_ids[SH_DATA_MAX_CHESS_GARRISONS][32];
    int32_t garrison_count;
    ShBbEntry bb[SH_DATA_MAX_BB];
    int32_t bb_count;
} ShChessDef;

typedef struct ShBondDef {
    char bond_id[32];
    char name[64];
    bool is_core;
    int32_t active_count;
    int32_t thresholds[SH_DATA_MAX_BOND_THRESHOLDS];
    int32_t threshold_count;
    int32_t weight;
    bool counts_hand;
    bool counts_golden_only;
} ShBondDef;

typedef struct ShItemDef {
    char id[48];
    char base_id[48];
    char golden_id[48];
    char name[64];
    int32_t tier;
    int32_t price;
    bool is_golden;
    bool hide_in_shop;
    bool mergeable;
    char give_bond_id[32];
    char effect_id[48];
    ShBbEntry bb[SH_DATA_MAX_BB];
    int32_t bb_count;
} ShItemDef;

typedef struct ShBandDef {
    char band_id[32];
    char name[64];
    int32_t total_hp;
    char effect_id[48];
    char buff_key[48];
    ShBbEntry bb[SH_DATA_MAX_BB];
    int32_t bb_count;
} ShBandDef;

typedef struct ShBossDef {
    char boss_id[32];
    char enemy_key[64];
    int32_t enemy_idx; /* resolved index into ShDataStore.enemies[], or -1 */
    char name[64];
    int32_t weight;
    bool hidden;
    int32_t lpr;
    double blood_point[4]; /* [FUNNY, NORMAL, HARD, ABYSS] */
} ShBossDef;

typedef struct ShTokenDef {
    char token_id[48];
    char name[64];
    bool placeable;
    bool owner_range;
    ShUnitBase base;
    ShAttackProfile profile;
    int32_t rel_range_rc[SH_MAX_RANGE_CELLS * 2];
    int32_t rel_range_count;
} ShTokenDef;

typedef struct ShGarrisonDef {
    char garrison_id[32];
    char effect_key[64];
    char event_type[24];
    ShBbEntry bb[SH_DATA_MAX_BB];
    int32_t bb_count;
} ShGarrisonDef;

typedef struct ShGameConfig {
    char season[32];
    int32_t lp_cap_per_round;
    double boss_overtime_after;
    double boss_overtime_drain_per_sec;
    double dp_init;
    double dp_per_sec;
    double dp_max;
    int32_t default_start_lp;
    int32_t deploy_cap;
    int32_t bench_size;
    int32_t store_cnt_max;
    int32_t refresh_price;
    int32_t pool_copies_by_tier[SH_DATA_MAX_TIERS + 1]; /* 1..6 */
    int32_t item_pool_copies_by_tier[SH_DATA_MAX_TIERS + 1]; /* 1..6 */
    int32_t hidden_core_single;
    int32_t hidden_core_multi;
    int32_t choice_event_count;
} ShGameConfig;

/* =========================================================================
 * Immutable Shared Read-Only ShDataStore
 * ========================================================================= */

typedef struct ShDataStore {
    ShGameConfig config;

    int32_t stage_count;
    ShStageDef stages[SH_DATA_MAX_STAGES];

    int32_t enemy_count;
    ShEnemyDef enemies[SH_DATA_MAX_ENEMIES];

    int32_t wave_count;
    ShWaveDef waves[SH_DATA_MAX_WAVES];

    int32_t chess_count;
    ShChessDef chess[SH_DATA_MAX_CHESS];

    int32_t bond_count;
    ShBondDef bonds[SH_DATA_MAX_BONDS];

    int32_t item_count;
    ShItemDef items[SH_DATA_MAX_ITEMS];

    int32_t band_count;
    ShBandDef bands[SH_DATA_MAX_BANDS];

    int32_t boss_count;
    ShBossDef bosses[SH_DATA_MAX_BOSSES];

    int32_t token_count;
    ShTokenDef tokens[SH_DATA_MAX_TOKENS];

    int32_t garrison_count;
    ShGarrisonDef garrisons[SH_DATA_MAX_GARRISONS];

    /* Open-addressed FNV-1a index tables (-1 = empty) */
    int16_t ht_stages[SH_DATA_HT_STAGES];
    int16_t ht_enemies[SH_DATA_HT_ENEMIES];
    int16_t ht_waves[SH_DATA_HT_WAVES];
    int16_t ht_chess[SH_DATA_HT_CHESS];
    int16_t ht_bonds[SH_DATA_HT_BONDS];
    int16_t ht_items[SH_DATA_HT_ITEMS];
    int16_t ht_bands[SH_DATA_HT_BANDS];
    int16_t ht_bosses[SH_DATA_HT_BOSSES];
    int16_t ht_tokens[SH_DATA_HT_TOKENS];
    int16_t ht_garrisons[SH_DATA_HT_GARRISONS];
} ShDataStore;

/* =========================================================================
 * Public API
 * ========================================================================= */

SH_API ShDataStore *sh_data_load_dir(const char *data_dir);
SH_API void sh_data_destroy(ShDataStore *ds);

/* O(1) FNV-1a lookup APIs (return index >= 0, or -1 if not found) */
SH_API int32_t sh_data_find_stage(const ShDataStore *ds, const char *id);
SH_API int32_t sh_data_find_wave(const ShDataStore *ds, const char *id);
SH_API int32_t sh_data_find_enemy(const ShDataStore *ds, const char *key);
SH_API int32_t sh_data_find_chess(const ShDataStore *ds, const char *chess_id);
SH_API int32_t sh_data_find_bond(const ShDataStore *ds, const char *bond_id);
SH_API int32_t sh_data_find_item(const ShDataStore *ds, const char *id);
SH_API int32_t sh_data_find_band(const ShDataStore *ds, const char *band_id);
SH_API int32_t sh_data_find_boss(const ShDataStore *ds, const char *boss_id);
SH_API int32_t sh_data_find_token(const ShDataStore *ds, const char *token_id);
SH_API int32_t sh_data_find_garrison(const ShDataStore *ds, const char *garrison_id);

/* Blackboard lookup */
SH_API double sh_data_bb_get(const ShBbEntry *bb, int32_t count, const char *key, double def_val);

/* Wave-to-Battle builder (caller frees returned template with sh_wave_template_destroy) */
SH_API ShWaveTemplate *sh_data_build_wave_template(const ShDataStore *ds, int32_t wave_idx,
                                                   int32_t player_idx, double hp_mul, double atk_mul);

/* Chess-to-Battle spawner (returns ally unit slot >= 0, or -1 on error) */
SH_API int32_t sh_data_add_chess_ally(const ShDataStore *ds, ShBattle *b, int32_t player_idx,
                                      int32_t chess_idx, int32_t board_r, int32_t board_c, ShDir dir);

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_DATA_H */
