#ifndef STRONGHOLD_SH_TYPES_H
#define STRONGHOLD_SH_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__EMSCRIPTEN__)
#  include <emscripten/emscripten.h>
#  define SH_API EMSCRIPTEN_KEEPALIVE
#elif defined(_WIN32)
#  define SH_API __declspec(dllexport)
#elif defined(__GNUC__) || defined(__clang__)
#  define SH_API __attribute__((visibility("default")))
#else
#  define SH_API
#endif

/* =========================================================================
 * Geometry & Simulation Constants (exact match to server/sim/constants.js
 * and shared/constants.js @ Stronghold-Protocol c6f76bcd4)
 * ========================================================================= */

#define SH_ROWS 19
#define SH_COLS 21
#define SH_TILES (SH_ROWS * SH_COLS) /* 399 */

#define SH_TICK (1.0 / 30.0)
#define SH_SNAPSHOT_EVERY 3
#define SH_SYNC_TICKS 60

#define SH_MOVE_SCALE 0.5
#define SH_ATTACK_PAUSE 0.35
#define SH_ALLY_COLLIDER_RADIUS 0.25
#define SH_ENEMY_COLLIDER_RADIUS 0.1

#define SH_BLOCK_RADIUS_GROUND 0.70709997
#define SH_BLOCK_RADIUS_FLY 0.8944
#define SH_BLOCK_RADIUS_DEVICE 0.4472
#define SH_BLOCK_RADIUS_SQ_GROUND 0.49999037
#define SH_BLOCK_RADIUS_SQ_FLY 0.79995137
#define SH_BLOCK_RADIUS_SQ_DEVICE (0.4472 * 0.4472)

#define SH_STEALTH_RESTORE 3.0
#define SH_PROJECTILE_SPEED 12.0
#define SH_BOOMERANG_RETURN_SPEED 3.75
#define SH_MIN_DAMAGE_RATIO 0.05

#define SH_ELEMENT_GAUGE_MAX 1000.0
#define SH_ELEMENT_GAUGE_MAX_LEADER 2000.0
#define SH_PALSY_MAX 3

#define SH_COLD_FREEZE_DURATION 3.0
#define SH_LEVITATE_HALF_WEIGHT 3.0
#define SH_RESIST_DEFAULT 0.5
#define SH_RESIST_PALSY_DECAY 5.0
#define SH_COLD_ASPD -30.0
#define SH_FREEZE_RES_DOWN 15.0

#define SH_PULL_WEAK_SHARE 0.35
#define SH_PULL_CRAWL 0.03
#define SH_PULL_ORIGIN 0.5
#define SH_PULL_STOP_RADIUS 0.6708
#define SH_PUSH_DIRECTIONAL_MIN_DIST 0.25
#define SH_PULL_UNBALANCE 1.0
#define SH_PULL_UNBALANCE_WEAK 0.5
#define SH_UNBALANCE_MIN 0.1

#define SH_ASPD_MIN 20.0
#define SH_ASPD_MAX 600.0
#define SH_AUTO_OP_COOLDOWN 3.0
#define SH_MAX_BATTLE_TIME 3600.0
#define SH_MAX_ALIVE_ENEMIES 600
#define SH_MAX_HOOK_DEPTH 32
#define SH_FIELD_EDGE_INSET (1.0 / 1048576.0)
#define SH_BOSS_ROW_OFFSET (-7)
#define SH_BOSS_POOL_MIN_HP 1.0
#define SH_CHAIN_RADIUS 1.7

#define SH_OBSTACLE_COST 1000
#define SH_OB_BLOCK 1u
#define SH_OB_CRATE 2u
#define SH_FIELD_CACHE_MAX 64

/* =========================================================================
 * Core Enums
 * ========================================================================= */

typedef enum ShDir {
    SH_DIR_UP = 0,
    SH_DIR_RIGHT = 1,
    SH_DIR_DOWN = 2,
    SH_DIR_LEFT = 3
} ShDir;

typedef enum ShSide {
    SH_SIDE_ALLY = 0,
    SH_SIDE_ENEMY = 1
} ShSide;

typedef enum ShUnitKind {
    SH_KIND_OP = 0,
    SH_KIND_TOKEN = 1,
    SH_KIND_ENEMY = 2,
    SH_KIND_DEVICE = 3
} ShUnitKind;

typedef enum ShMotion {
    SH_MOTION_GROUND = 0, /* WALK / GROUND */
    SH_MOTION_FLY = 1
} ShMotion;

typedef enum ShDmgType {
    SH_DMG_PHYS = 0,
    SH_DMG_ARTS = 1,
    SH_DMG_TRUE = 2,
    SH_DMG_ELEMENTAL = 3,
    SH_DMG_HEAL = 4
} ShDmgType;

typedef enum ShElemId {
    SH_ELEM_BURN = 0,
    SH_ELEM_NEURAL = 1,
    SH_ELEM_NECROSIS = 2,
    SH_ELEM_APOPTOSIS = 3,
    SH_ELEM_EROSION = 4,
    SH_ELEM_COUNT = 5
} ShElemId;

typedef enum ShTileHeight {
    SH_HEIGHT_LOW = 0,
    SH_HEIGHT_HIGH = 1
} ShTileHeight;

typedef enum ShTileBuild {
    SH_BUILD_NONE = 0,
    SH_BUILD_MELEE = 1,
    SH_BUILD_RANGED = 2,
    SH_BUILD_ALL = 3
} ShTileBuild;

typedef enum ShTilePass {
    SH_PASS_NONE = 0,
    SH_PASS_FLY = 1,
    SH_PASS_ALL = 2
} ShTilePass;

typedef enum ShTerrain {
    SH_TERRAIN_NONE = 0,
    SH_TERRAIN_MIRE = 1,
    SH_TERRAIN_SMOG = 2,
    SH_TERRAIN_DEEPSEA = 3,
    SH_TERRAIN_INFECTION = 4,
    SH_TERRAIN_SPEEDUP = 5,
    SH_TERRAIN_DUEL_GRASS = 6
} ShTerrain;

typedef enum ShSpecial {
    SH_SPECIAL_NONE = 0,
    SH_SPECIAL_START = 1,
    SH_SPECIAL_END = 2,
    SH_SPECIAL_TELIN = 3,
    SH_SPECIAL_TELOUT = 4
} ShSpecial;

typedef enum ShRefreshMode {
    SH_REFRESH_REPLACE = 0,
    SH_REFRESH_EXTEND = 1,
    SH_REFRESH_STACK = 2,
    SH_REFRESH_INDEPENDENT = 3,
    SH_REFRESH_KEEP = 4
} ShRefreshMode;

typedef enum ShPriority {
    SH_PRIO_NONE = 0,
    SH_PRIO_FLY = 1,
    SH_PRIO_LOW_DEF = 2,
    SH_PRIO_HIGH_DEF = 3,
    SH_PRIO_RANGED = 4,
    SH_PRIO_LOWEST_HP = 5,
    SH_PRIO_HIGHEST_HP = 6,
    SH_PRIO_LOWEST_HP_RATIO = 7,
    SH_PRIO_HIGHEST_ATK = 8,
    SH_PRIO_BOSS = 9,
    SH_PRIO_ELITE = 10,
    SH_PRIO_NOT_BURST = 11,
    SH_PRIO_GROUND = 12,
    SH_PRIO_HEAVIEST = 13,
    SH_PRIO_NEAREST = 14,
    SH_PRIO_FARTHEST = 15
} ShPriority;

typedef enum ShEnemyRank {
    SH_RANK_NORMAL = 0,
    SH_RANK_ELITE = 1,
    SH_RANK_BOSS = 2
} ShEnemyRank;

typedef enum ShBattleKind {
    SH_BATTLE_NORMAL = 0,
    SH_BATTLE_UNITE = 1,
    SH_BATTLE_BOSS = 2,
    SH_BATTLE_HIDDEN = 3
} ShBattleKind;

typedef enum ShEndReason {
    SH_END_NONE = 0,
    SH_END_CLEARED = 1,
    SH_END_TIMEOUT = 2,
    SH_END_FORCED = 3
} ShEndReason;

typedef enum ShStatusId {
    SH_STATUS_NONE = 0,
    SH_STATUS_STUN,
    SH_STATUS_FREEZE,
    SH_STATUS_COLD,
    SH_STATUS_SLEEP,
    SH_STATUS_SLOW,
    SH_STATUS_SLUGGISH,
    SH_STATUS_BIND,
    SH_STATUS_FRAGILE,
    SH_STATUS_ARTS_FRAGILE,
    SH_STATUS_PHYS_FRAGILE,
    SH_STATUS_ELEM_FRAGILE,
    SH_STATUS_SILENCE,
    SH_STATUS_FEAR,
    SH_STATUS_TREMBLE,
    SH_STATUS_DISARM,
    SH_STATUS_STEALTH,
    SH_STATUS_CAMOU,
    SH_STATUS_REVEAL,
    SH_STATUS_INVULNERABLE,
    SH_STATUS_LEVITATE,
    SH_STATUS_GROUNDBIND,
    SH_STATUS_PALSY,
    SH_STATUS_TAUNT,
    SH_STATUS_WEAKEN,
    SH_STATUS_ASPD_DOWN,
    SH_STATUS_DEF_DOWN,
    SH_STATUS_RES_DOWN,
    SH_STATUS_UNBLOCKABLE,
    SH_STATUS_ATTRACT,
    SH_STATUS_RESIST,
    SH_STATUS_BURN_BURST,
    SH_STATUS_NEURAL_BURST,
    SH_STATUS_NECROSIS_BURST,
    SH_STATUS_APOPTOSIS_BURST,
    SH_STATUS_EROSION_BURST,
    SH_STATUS_COUNT
} ShStatusId;

/* =========================================================================
 * Unit Flag Bitmask (replaces JS FlagSet object in 1x uint64_t register)
 * ========================================================================= */

#define SH_FLAG_STUN         (UINT64_C(1) << 0)
#define SH_FLAG_FREEZE       (UINT64_C(1) << 1)
#define SH_FLAG_SLEEP        (UINT64_C(1) << 2)
#define SH_FLAG_SILENCE      (UINT64_C(1) << 3)
#define SH_FLAG_DISARM       (UINT64_C(1) << 4)
#define SH_FLAG_STEALTH      (UINT64_C(1) << 5)
#define SH_FLAG_INVULNERABLE (UINT64_C(1) << 6)
#define SH_FLAG_UNBLOCKABLE  (UINT64_C(1) << 7)
#define SH_FLAG_LEVITATE     (UINT64_C(1) << 8)
#define SH_FLAG_FEAR         (UINT64_C(1) << 9)
#define SH_FLAG_COLD         (UINT64_C(1) << 10)
#define SH_FLAG_REVEAL       (UINT64_C(1) << 11)
#define SH_FLAG_BIND         (UINT64_C(1) << 12)
#define SH_FLAG_NO_HEAL      (UINT64_C(1) << 13)
#define SH_FLAG_UNTARGETABLE (UINT64_C(1) << 14)
#define SH_FLAG_BLOCK_FLY    (UINT64_C(1) << 15)
#define SH_FLAG_NO_MOVE      (UINT64_C(1) << 16)
#define SH_FLAG_NO_SP        (UINT64_C(1) << 17)
#define SH_FLAG_BURST_LOCK   (UINT64_C(1) << 18)
#define SH_FLAG_HIDDEN       (UINT64_C(1) << 19)
#define SH_FLAG_NO_BLOCK     (UINT64_C(1) << 20)
#define SH_FLAG_TREMBLE      (UINT64_C(1) << 21)
#define SH_FLAG_HIT_COUNT    (UINT64_C(1) << 22)
#define SH_FLAG_HIT_COUNT_ARTS (UINT64_C(1) << 23)
#define SH_FLAG_ATTRACT      (UINT64_C(1) << 24)
#define SH_FLAG_FLOAT        (UINT64_C(1) << 25)
#define SH_FLAG_NO_DISPLACE  (UINT64_C(1) << 26)
#define SH_FLAG_ISOLATED     (UINT64_C(1) << 27)
#define SH_FLAG_CAMOU        (UINT64_C(1) << 28)
#define SH_FLAG_LIFTOFF      (UINT64_C(1) << 29)
#define SH_FLAG_SELF_BOUND   (UINT64_C(1) << 30)
#define SH_FLAG_HEAL_FREE    (UINT64_C(1) << 31)
#define SH_FLAG_STEALTH_OFF  (UINT64_C(1) << 32)
#define SH_FLAG_GROUNDBIND   (UINT64_C(1) << 33)
#define SH_FLAG_TAUNT        (UINT64_C(1) << 34)
#define SH_FLAG_NO_NEW_BLOCK (UINT64_C(1) << 35)

/* Immunity bitmask on enemy/unit def */
#define SH_IMMUNE_STUN       (UINT32_C(1) << 0)
#define SH_IMMUNE_FROZEN     (UINT32_C(1) << 1)
#define SH_IMMUNE_SLEEP      (UINT32_C(1) << 2)
#define SH_IMMUNE_SILENCE    (UINT32_C(1) << 3)
#define SH_IMMUNE_FEARED     (UINT32_C(1) << 4)
#define SH_IMMUNE_LEVITATE   (UINT32_C(1) << 5)
#define SH_IMMUNE_PALSY      (UINT32_C(1) << 6)
#define SH_IMMUNE_COLD       (UINT32_C(1) << 7)

typedef struct ShRect {
    int32_t r0;
    int32_t r1;
    int32_t c0;
    int32_t c1;
} ShRect;

typedef struct ShHitArea {
    double w;
    double h;
    double dx;
    double dy;
    bool active;
} ShHitArea;

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_TYPES_H */
