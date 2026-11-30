#ifndef STRONGHOLD_SH_ENEMIES_FULL_H
#define STRONGHOLD_SH_ENEMIES_FULL_H

/* Complete Pure-C23 Enemy, Bounty Leader, Boss, Regulation Enemy/Boss & Salt Cannon System.
 * Zero per-tick heap allocation; deterministic IEEE-754 arithmetic; exact hook priorities. */

#include "sh_sim.h"
#include "sh_hooks.h"
#include "sh_data.h"
#include "sh_mechanics.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Fixed Pool Capacities & Official Gameplay Constants
 * ========================================================================= */

#define SH_ENEMY_FULL_MAX_SKILLS      4
#define SH_ENEMY_FULL_MAX_PASSENGERS  8
#define SH_ENEMY_FULL_MAX_ZONES       128
#define SH_ENEMY_FULL_MAX_DELAYED     256
#define SH_ENEMY_FULL_MAX_DOTS        128
#define SH_ENEMY_FULL_MAX_CANNONS     16

/* Exact Hook Priorities */
#define SH_EF_PRIO_KILL               1000
#define SH_EF_PRIO_HIT_OUT            200
#define SH_EF_PRIO_ENEMY_SPAWN        100
#define SH_EF_PRIO_BOSS_EROSION       100
#define SH_EF_PRIO_CANNON_FATAL       100
#define SH_EF_PRIO_BOSS_SPAWN         90
#define SH_EF_PRIO_DISPATCH           50
#define SH_EF_PRIO_PARASITE_EP        20
#define SH_EF_PRIO_HEAL_BLEED         (-50)
#define SH_EF_PRIO_CHALICE_SHARE      (-400)
#define SH_EF_PRIO_HIT_IN             (-500)

/* Shared Gameplay Constants */
#define SH_EF_HUSK_REBIRTH            1.0
#define SH_EF_BOOM_RADIUS             1.25
#define SH_EF_POLLUTION_INTERVAL      1.0
#define SH_EF_TEA_SPLASH_RADIUS       1.0
#define SH_EF_TEA_BOOM_RADIUS         1.25
#define SH_EF_SHELL_SPLASH_RADIUS     1.0
#define SH_EF_NTH_ATTACK_DEFAULT      3
#define SH_EF_PARASITE_SPREAD         1000.0
#define SH_EF_BOARD_RADIUS            0.5
#define SH_EF_UNLOAD_HALF             0.2
#define SH_EF_CAMEL_SPEED_FLOOR       0.1
#define SH_EF_BOMBD_RELEASE           (8.0 / 30.0)
#define SH_EF_BOMBD_POST_DELAY        0.667
#define SH_EF_SHELL_FLIGHT            3.0
#define SH_EF_SHELL_RADIUS            1.2
#define SH_EF_SHELL_REACH             (SH_EF_SHELL_RADIUS + SH_ALLY_COLLIDER_RADIUS)
#define SH_EF_TRANSLATOR_CHANGE       2.0
#define SH_EF_PART_TRANSFER           1.0
#define SH_EF_BOSS_HIT_LIMIT          300000.0
#define SH_EF_LUCIEN_AOE_RADIUS       2.0
#define SH_EF_ECHO_PULSE_RADIUS       1.6
#define SH_EF_ECHO_BLOCK_WEIGHT       2
#define SH_EF_ASPD_FLOOR              20.0
#define SH_EF_CHARGE_RADIUS           0.35
#define SH_EF_LINK_WIDTH              0.5
#define SH_EF_CANNON_BOARD_RADIUS     1.1
#define SH_EF_CANNON_MAX_WEIGHT       3
#define SH_EF_CANNON_BLAST_RADIUS     1.5
#define SH_EF_CANNON_SHOT_SPEED       5.0
#define SH_EF_CANNON_REBOARD_DELAY    0.1

/* =========================================================================
 * Family, Form & Handler Kind Enums
 * ========================================================================= */

typedef enum ShEnemyFamily {
    SH_EFAM_NONE = 0,
    SH_EFAM_INVISIBLE,
    SH_EFAM_TIMES,
    SH_EFAM_ELEMENT,
    SH_EFAM_DOT,
    SH_EFAM_REFLECTION,
    SH_EFAM_FLY,
    SH_EFAM_SPECIAL,
    SH_EFAM_LEADER,
    SH_EFAM_BOSS,
    SH_EFAM_REGULATION,
    SH_EFAM_REGULATION_BOSS,
    SH_EFAM_DEVICE,
    SH_EFAM_STATS_ONLY
} ShEnemyFamily;

typedef enum ShEnemyForm {
    SH_EFORM_DEFAULT = 0,
    SH_EFORM_CRAWL,
    SH_EFORM_BOMBED,
    SH_EFORM_HOVER,
    SH_EFORM_FLYING,
    SH_EFORM_REBORN,
    SH_EFORM_FORM2,
    SH_EFORM_HUSK,
    SH_EFORM_REVIVED,
    SH_EFORM_STONE,
    SH_EFORM_LIBERTY,
    SH_EFORM_WARNING,
    SH_EFORM_STOPPED,
    SH_EFORM_TRANSLATOR_FUCHOU,
    SH_EFORM_TRANSLATOR_SHUSHI,
    SH_EFORM_TRANSLATOR_YOULING,
    SH_EFORM_OVERLOAD,
    SH_EFORM_ECHO_GOLD,
    SH_EFORM_ECHO_DARK,
    SH_EFORM_GROUNDED,
    SH_EFORM_SHOT_DOWN
} ShEnemyForm;

typedef enum ShEnemyHandlerKind {
    SH_EK_NONE = 0,
    SH_EK_STATS_ONLY,

    /* INVISIBLE (invisible.js) */
    SH_EK_STEALTH,
    SH_EK_SHADOW_KILLER,
    SH_EK_CROSSBOW,
    SH_EK_JAZZ,
    SH_EK_SHADOW_BLADE,
    SH_EK_BONE_SPIKE,
    SH_EK_STEALTH_STUN,

    /* TIMES (times.js) */
    SH_EK_TIMES,
    SH_EK_TIMES_ARTS,
    SH_EK_DEATH_SPAWN,
    SH_EK_BLADES,
    SH_EK_INVIS_SHIELD,
    SH_EK_TEAPOT,
    SH_EK_EMBER,
    SH_EK_REGEN,

    /* ELEMENT (element.js) */
    SH_EK_EP_NEURAL,
    SH_EK_EP_BURN,
    SH_EK_EP_EROSION,
    SH_EK_EP_APOPTOSIS,
    SH_EK_DEEPSEA_SWIM,
    SH_EK_DEEPSEA_DROWN_STUN3,
    SH_EK_TIDMAG,
    SH_EK_MAGMOT,
    SH_EK_SYUFO,
    SH_EK_DEATH_EYE,
    SH_EK_NUCLEUS,
    SH_EK_PARASITE,
    SH_EK_IGNITABLE,
    SH_EK_FLAME_VINE,

    /* DOT (dot.js) */
    SH_EK_DSUBRL,
    SH_EK_POLLUTED,
    SH_EK_BLEED,
    SH_EK_TANK,
    SH_EK_ACTOXI,
    SH_EK_UACANN,
    SH_EK_CJHOT,

    /* REFLECTION (reflection.js) */
    SH_EK_REFRACTION,
    SH_EK_PHALANX,
    SH_EK_STATUE,
    SH_EK_HOLY_GUARD,
    SH_EK_ACREFR,

    /* FLY (fly.js) */
    SH_EK_ENEMY_DEF_AURA,
    SH_EK_ENEMY_RES_AURA,
    SH_EK_FROST_AURA,
    SH_EK_BOMBD,
    SH_EK_SELF_FEAR,
    SH_EK_STEAL_AMMO,
    SH_EK_ROAR,
    SH_EK_EXPOSE_ON_DEATH,
    SH_EK_BLACK_CLOUD,
    SH_EK_SHELL_MORTAR,
    SH_EK_BORN_BUGS,
    SH_EK_SEED_DIVE,

    /* SPECIAL (special.js) */
    SH_EK_STUN3,
    SH_EK_PRISONER,
    SH_EK_PRISONER_FREE_ALL,
    SH_EK_RUSH_LANCER,
    SH_EK_FIRST_AOE,
    SH_EK_PASSENGER_BUS,
    SH_EK_PASSENGER_CAMEL,
    SH_EK_DEF_DECAY,
    SH_EK_HIT_SHIELD,
    SH_EK_EXPOSE_ON_HIT,
    SH_EK_TAUNT,
    SH_EK_NAZG,
    SH_EK_INFECTION_ARTS,
    SH_EK_CHIMERA,
    SH_EK_CHALICE,
    SH_EK_REVENG,
    SH_EK_BSLIME,
    SH_EK_SNSLIME,
    SH_EK_ICEBRK,
    SH_EK_UNBLOCKABLE,
    SH_EK_RAGER,
    SH_EK_MLASRT,
    SH_EK_STMGUN,
    SH_EK_SPNAXE,
    SH_EK_DSEED,
    SH_EK_MAX_TARGETS_2,
    SH_EK_DUCK_RUN,
    SH_EK_CSDCR,
    SH_EK_TRSLIM,
    SH_EK_VTSK,
    SH_EK_WINTUN,
    SH_EK_PARROT,
    SH_EK_HLCHGR,
    SH_EK_CRSHD,
    SH_EK_CRHRO,
    SH_EK_YMGTOP,
    SH_EK_YMGPRC,
    SH_EK_RKMBST,
    SH_EK_MNCRER,
    SH_EK_MNCTPT,

    /* LEADERS (leaders.js) */
    SH_EK_POMPEII,
    SH_EK_SKULSR,
    SH_EK_CROWNS,
    SH_EK_CQBW,
    SH_EK_MOUSEK,
    SH_EK_MDROCK,
    SH_EK_DEKGHT,
    SH_EK_DEKGHT_2,
    SH_EK_REID,
    SH_EK_ROCKMAN,
    SH_EK_BALLOON,
    SH_EK_AXETRO,
    SH_EK_FLKING,
    SH_EK_SMGRD,
    SH_EK_SMSHA,
    SH_EK_SMGIA,
    SH_EK_MCMSTR,
    SH_EK_JAKILL,
    SH_EK_XI,
    SH_EK_BLKSWB,
    SH_EK_WLFMSTER,
    SH_EK_MPPLAI,
    SH_EK_XDELK,
    SH_EK_YUANZAI,
    SH_EK_CBJEDI,
    SH_EK_YMGDS,
    SH_EK_XDSNOW,
    SH_EK_XDPENG,

    /* OFFICIAL BOSSES & PARTS (bosses.js) */
    SH_EK_BOSS_HELM,
    SH_EK_BOSS_BLADE,
    SH_EK_BOSS_SHELL,
    SH_EK_BOSS_GUN,
    SH_EK_BOSS_SPRING_ARTS,
    SH_EK_BOSS_SPRING_ELEM,
    SH_EK_BOSS_SPRING_HITS,
    SH_EK_BOSS_PIPE,
    SH_EK_BOSS_STRING,
    SH_EK_BOSS_ECHO,
    SH_EK_BOSS_QUINTUS,
    SH_EK_BOSS_LUCIEN,
    SH_EK_BOSS_PHANTOM,
    SH_EK_BOSS_LION,
    SH_EK_BOSS_EQUIP,
    SH_EK_BOSS_DEER,

    /* REGULATION ENEMIES (enemies/regulation.js) */
    SH_EK_REG_CHGHMR,
    SH_EK_REG_LTNCLR,
    SH_EK_REG_WINBOM,
    SH_EK_REG_WINGNT,
    SH_EK_REG_KRGRG,
    SH_EK_REG_SNSBR,
    SH_EK_REG_MTRBTY,
    SH_EK_REG_BDGUAD,
    SH_EK_REG_LRWZRD,
    SH_EK_REG_LRMZRD,
    SH_EK_REG_ACCRIT,
    SH_EK_REG_REBORN_CREATION,
    SH_EK_REG_DEATHRATTLE,
    SH_EK_REG_DTHROW,
    SH_EK_REG_SPNSHD,
    SH_EK_REG_DFELLO,
    SH_EK_REG_DSUPLY,
    SH_EK_REG_GUNSHO,
    SH_EK_REG_BOOMER,
    SH_EK_REG_MHBOAR,
    SH_EK_REG_MNCTUR,
    SH_EK_REG_DSDIVI,
    SH_EK_REG_DKLORD,
    SH_EK_REG_DFAT,
    SH_EK_REG_DKMAGE,
    SH_EK_REG_DSFULL,
    SH_EK_REG_LFKGHT,
    SH_EK_REG_WDKGHT,
    SH_EK_REG_HARCHN,
    SH_EK_REG_ACPARA,
    SH_EK_REG_ACBLK,
    SH_EK_REG_ACREFM,
    SH_EK_REG_ACREFD,
    SH_EK_REG_ACHEST,

    /* REGULATION BOSSES & PARTS (regulation-bosses.js) */
    SH_EK_REGBOSS_MECH,
    SH_EK_REGBOSS_GEAR,
    SH_EK_REGBOSS_ARMOR,
    SH_EK_REGBOSS_SPIDER,
    SH_EK_REGBOSS_WEB,
    SH_EK_REGBOSS_EEL,
    SH_EK_REGBOSS_BEAST,
    SH_EK_REGBOSS_TAIL,

    /* DEVICES (saltCannon.js) */
    SH_EK_SALT_CANNON,

    SH_EK_COUNT
} ShEnemyHandlerKind;

/* Skill slot flags */
#define SH_ESK_FLAG_ATK_TURN    (UINT8_C(1) << 0)
#define SH_ESK_FLAG_OWN_TURN    (UINT8_C(1) << 1)
#define SH_ESK_FLAG_SILENCEABLE (UINT8_C(1) << 2)
#define SH_ESK_FLAG_SP_DRIVEN   (UINT8_C(1) << 3)
#define SH_ESK_FLAG_ONCE_DONE   (UINT8_C(1) << 4)

/* Extended enemy state flags */
#define SH_EEXT_FLAG_REBORN_DONE      (UINT64_C(1) << 0)
#define SH_EEXT_FLAG_LOW_HP_DONE      (UINT64_C(1) << 1)
#define SH_EEXT_FLAG_POWER_READY      (UINT64_C(1) << 2)
#define SH_EEXT_FLAG_FREED            (UINT64_C(1) << 3)
#define SH_EEXT_FLAG_RAGING           (UINT64_C(1) << 4)
#define SH_EEXT_FLAG_GROUNDED         (UINT64_C(1) << 5)
#define SH_EEXT_FLAG_CHILL_PENDING    (UINT64_C(1) << 6)
#define SH_EEXT_FLAG_IGNITED          (UINT64_C(1) << 7)
#define SH_EEXT_FLAG_SPLIT_CHILD      (UINT64_C(1) << 8)
#define SH_EEXT_FLAG_REBORN_CREATION  (UINT64_C(1) << 9)
#define SH_EEXT_FLAG_CHALICE_REG      (UINT64_C(1) << 10)
#define SH_EEXT_FLAG_DUCK_TAG         (UINT64_C(1) << 11)
#define SH_EEXT_FLAG_WAND_ARMED       (UINT64_C(1) << 12)
#define SH_EEXT_FLAG_ARMOR_LAUNCHED   (UINT64_C(1) << 13)
#define SH_EEXT_FLAG_ARMOR_STOPPED    (UINT64_C(1) << 14)
#define SH_EEXT_FLAG_OVERLOAD         (UINT64_C(1) << 15)
#define SH_EEXT_FLAG_DRONE_LINKED     (UINT64_C(1) << 16)
#define SH_EEXT_FLAG_CAMEL_BUS        (UINT64_C(1) << 17)
#define SH_EEXT_FLAG_FIRST_DONE       (UINT64_C(1) << 18)
#define SH_EEXT_FLAG_CRAWL            (UINT64_C(1) << 19)
#define SH_EEXT_FLAG_COMBAT_ON        (UINT64_C(1) << 20)
#define SH_EEXT_FLAG_HIDDEN_VARIANT   (UINT64_C(1) << 21)

/* Status immunity bitmask (per-enemy dynamic immunities for SH_HOOK_BEFORE_STATUS) */
#define SH_ESTAT_IMM_STUN       (UINT32_C(1) << 0)
#define SH_ESTAT_IMM_FREEZE     (UINT32_C(1) << 1)
#define SH_ESTAT_IMM_COLD       (UINT32_C(1) << 2)
#define SH_ESTAT_IMM_SLEEP      (UINT32_C(1) << 3)
#define SH_ESTAT_IMM_SILENCE    (UINT32_C(1) << 4)
#define SH_ESTAT_IMM_FEAR       (UINT32_C(1) << 5)
#define SH_ESTAT_IMM_LEVITATE   (UINT32_C(1) << 6)
#define SH_ESTAT_IMM_SLUGGISH   (UINT32_C(1) << 7)

/* =========================================================================
 * Per-Enemy Extended Runtime State (Zero Per-Tick Malloc)
 * ========================================================================= */

typedef struct ShEnemySkillSlot {
    bool enabled;
    uint8_t flags;           /* SH_ESK_FLAG_* */
    uint8_t sub_id;          /* handler-specific skill index */
    int32_t priority;
    int32_t casts;
    double cd;
    double icd;
    double left;
    double clip;
    double sp_cost;
    double acc;
} ShEnemySkillSlot;

typedef struct ShEnemyExtState {
    bool active;
    int32_t unit_id;
    int32_t handler_idx;
    uint16_t family;         /* ShEnemyFamily */
    uint16_t kind;           /* ShEnemyHandlerKind */
    uint8_t phase;           /* 0=initial, 1=transition/stage1, 2=form2/stage2, 3=husk/stage3 */
    uint8_t form;            /* ShEnemyForm */
    char form_str[24];
    char enemy_key[64];

    /* Reborn / Invuln / Action lock timers */
    double invuln_until;
    double reborn_until;
    double reborn_t0;
    double held_until;

    /* Stealth / Reveal */
    bool stealth_active;
    bool was_blocked;
    double stealth_restore;
    double stealth_off_until;

    /* Passenger cargo (carriers & salt cannon passengers) */
    int32_t passenger_slots[SH_ENEMY_FULL_MAX_PASSENGERS];
    int32_t passenger_ids[SH_ENEMY_FULL_MAX_PASSENGERS];
    int32_t passenger_count;
    int32_t passenger_max;
    int32_t carrier_slot;
    int32_t carrier_id;
    double cannon_board_after;
    int32_t seats;

    /* Counters */
    int32_t hit_count;
    int32_t atk_count;
    int32_t phys_hits;
    int32_t arts_hits;
    int32_t last_stat_attacks;

    /* Shields / Barriers / Reflection */
    double arts_barrier;
    double arts_barrier_max;
    int32_t shield_hits;
    bool spring_up;
    double spring_down_at;
    double vest_side;
    double vest_cut;
    bool refraction_on;
    bool refraction_hp_lost;
    int32_t facing;          /* -1 = left, +1 = right */

    /* Skill Cooldowns */
    ShEnemySkillSlot skills[SH_ENEMY_FULL_MAX_SKILLS];
    int32_t skill_count;

    /* Periodic Timers & Position Tracking */
    double tick_acc;
    double aura_acc;
    double dot_acc;
    double sp;
    double last_hp;
    double prev_x;
    double prev_y;
    bool prev_hidden;
    bool has_prev_pos;
    int32_t prev_blocked_by;

    /* Combat & Lifecycle Bookkeeping */
    int32_t atk_dmg_type_override; /* -1 = none, else ShDmgType */
    bool watch_deaths;
    bool death_fired;
    bool has_tick;
    bool own_turn;
    bool no_attack_saved;
    uint32_t immune_mask;    /* SH_ESTAT_IMM_* */
    double orig_max_hp;
    int32_t link_slot;       /* boss/parasite host/leader slot */
    int32_t link_id;

    /* Generic / Boss-specific Scratch Fields */
    double f[8];
    int32_t i[8];
    uint64_t flags;          /* SH_EEXT_FLAG_* */
} ShEnemyExtState;

/* =========================================================================
 * Fixed-Size Auxiliary Pools (Zones, Delayed Strikes/Spawns, Ally DoTs, Salt Cannons)
 * ========================================================================= */

typedef enum ShEnemyZoneKind {
    SH_EZONE_POLLUTION = 0,
    SH_EZONE_DAMAGE,
    SH_EZONE_BARREL_BUFF,
    SH_EZONE_ACID_RAIN
} ShEnemyZoneKind;

typedef struct ShEnemyZone {
    bool active;
    uint8_t kind;            /* ShEnemyZoneKind */
    uint8_t dmg_type;        /* ShDmgType */
    int8_t elem_id;          /* -1 = none */
    bool no_air;
    bool ignore_select;
    int32_t src_slot;
    int32_t src_id;
    int32_t target_player_idx; /* for AcidRain (-1 = any) */
    double x;
    double y;
    double radius;
    double life_left;
    double interval;
    double acc;
    double dmg_low;
    double dmg_high;
    double elem_amount;
    double buff_aspd;
    double buff_dodge;
} ShEnemyZone;

typedef enum ShEnemyDelayedKind {
    SH_EDELAY_NONE = 0,
    SH_EDELAY_SHELL_BLAST,       /* 帝国炮火先兆者 3s mortar */
    SH_EDELAY_BOMBD_RELEASE,     /* 暴鸰 bomb release */
    SH_EDELAY_BOMBD_LAND,        /* 暴鸰 bomb landing */
    SH_EDELAY_BOMBD_FINISH,      /* 暴鸰 post delay -> 2x speed */
    SH_EDELAY_CROSSBOW_BOLT,     /* 重弩突袭者 delayed bolt */
    SH_EDELAY_DEVOUR_KILL,       /* 假想敌：黑云 devour -> +ammo + kill */
    SH_EDELAY_CANNON_SHOT,       /* 自行炮 10-shot bombardment */
    SH_EDELAY_VTSK_BARRAGE,      /* 帝国的甲胄 entrance barrage */
    SH_EDELAY_CATAPULT_STONE,    /* 自制投石机 extra stone */
    SH_EDELAY_C4_BLAST,          /* W C4 fuse */
    SH_EDELAY_CHARGE_BLAST,      /* 腐败骑士 ChargeAttack */
    SH_EDELAY_TRIPLE_ARROW,      /* 凋零骑士 TripleAttack */
    SH_EDELAY_MCMSTR_BOMB,       /* 巨大的丑东西 2.17s self-destruct */
    SH_EDELAY_ROCKFALL,          /* 昆图斯 1s delayed rockfall */
    SH_EDELAY_SPECIES_DOOM,      /* 昆图斯 4s delayed LP loss */
    SH_EDELAY_PIPE_STRIKE,       /* 假想敌：管 裂管之奏 */
    SH_EDELAY_SPAWN_REPLACE,     /* 规程 delayed death replacement */
    SH_EDELAY_DTHROW_BLAST,      /* 萨卡兹子裔轰击者 4s bomb */
    SH_EDELAY_GUNSHO_BOLT,       /* 速射轻弩手 follow-up bolts */
    SH_EDELAY_MNCTUR_RUN,        /* 帕拉杜利斯 enter run mode */
    SH_EDELAY_BDGUAD_SHOT,       /* 马特奥的近卫 second shot */
    SH_EDELAY_HUSK_START,        /* Husk 1s rebirth complete */
    SH_EDELAY_HUSK_REVIVE,       /* Husk timeout revive */
    SH_EDELAY_STATUE_FLY,        /* 守墓石像 10s stone -> fly */
    SH_EDELAY_TRANSLATOR_FINISH, /* 转译基底 2s change finish */
    SH_EDELAY_BLADE_REPLACE,     /* 斩胄之剑/破胄之锤 downed -> replace */
    SH_EDELAY_BOOMER_LIGHT       /* 无畏掷弹兵 light mode */
} ShEnemyDelayedKind;

typedef struct ShEnemyDelayed {
    bool active;
    bool holds_battle;
    uint8_t kind;            /* ShEnemyDelayedKind */
    uint8_t dmg_type;        /* ShDmgType */
    int8_t elem_id;
    uint8_t status_id;       /* ShStatusId */
    int32_t src_slot;
    int32_t src_id;
    int32_t target_slot;
    int32_t target_deploy_seq;
    int32_t count;
    double due;
    double x;
    double y;
    double dx;
    double dy;
    double radius;
    double amount;
    double extra;
    double status_dur;
    char spawn_key[64];
} ShEnemyDelayed;

typedef enum ShEnemyDotKind {
    SH_EDOT_BLEED = 0,
    SH_EDOT_BURN_DOT,
    SH_EDOT_SANDSTORM,
    SH_EDOT_PARASITE,
    SH_EDOT_FEAR_CAGE,
    SH_EDOT_SHELL_DOT,
    SH_EDOT_SURGE,
    SH_EDOT_POISON
} ShEnemyDotKind;

typedef struct ShEnemyAllyDot {
    bool active;
    uint8_t kind;            /* ShEnemyDotKind */
    uint8_t dmg_type;        /* ShDmgType */
    bool is_hp_loss;
    int32_t target_slot;
    int32_t target_deploy_seq;
    int32_t src_slot;
    int32_t src_id;
    uint32_t buff_key_hash;
    double time_left;        /* INFINITY for FearCage / Parasite */
    double interval;
    double acc;
    double amount;           /* damage or peak HP ratio */
    double ramp_dur;         /* FearCage ramp (40s) */
    double started_at;
    double src_hp0;          /* FearCage boss HP ratio at cast */
    double cure_drop;        /* FearCage boss HP loss ratio to cure (0.2) */
    double spread_ep;        /* Parasite burst spread (1000) */
    double ep_mul;           /* Parasite element multiplier (1.3) */
} ShEnemyAllyDot;

typedef struct ShSaltCannonRuntime {
    bool active;
    int32_t unit_slot;
    int32_t unit_id;
    int32_t row;
    int32_t col;
    uint8_t dir;             /* ShDir */
    double to_x;
    double to_y;
    double sp;
    double sp_cost;
    double sp_recovery;
    double blast_radius;
    int32_t passenger_slot;
    int32_t passenger_id;
    bool floor_hit;
    bool dying;
    bool flight_active;
    bool flight_final;
    double flight_time_left;
    int32_t flight_passenger_slot;
    int32_t flight_passenger_id;
    uint32_t shots_fired;
    uint32_t impacts;
} ShSaltCannonRuntime;

/* =========================================================================
 * Master Per-Battle Context
 * ========================================================================= */

typedef struct ShEnemyFullCtx {
    ShBattle *battle;
    ShHookBus *bus;
    ShHookBus owned_bus;
    bool owns_bus;
    const ShDataStore *ds;
    bool installed;

    /* Fixed-size pools (zero per-tick malloc) */
    ShEnemyExtState ext[SH_MAX_UNITS];
    ShEnemyZone zones[SH_ENEMY_FULL_MAX_ZONES];
    ShEnemyDelayed delayed[SH_ENEMY_FULL_MAX_DELAYED];
    ShEnemyAllyDot dots[SH_ENEMY_FULL_MAX_DOTS];
    ShSaltCannonRuntime cannons[SH_ENEMY_FULL_MAX_CANNONS];

    /* Per-ally shared deduplication timestamps */
    double ally_polluted_at[SH_MAX_UNITS];
    double ally_chimera_at[SH_MAX_UNITS];

    /* Battle-wide shared enemy flags */
    int32_t chalice_count;
    bool freed_all_prisoners;
    int32_t fair_turn;
    double lp_loss_total;

    /* Registered hook handles */
    uint32_t hook_handles[20];
    int32_t hook_count;

    /* Telemetry counters */
    int32_t attached_units;
    int32_t reborn_procs;
    int32_t husk_procs;
    int32_t statue_procs;
    int32_t passenger_boards;
    int32_t passenger_unloads;
    int32_t reflection_counters;
    int32_t chalice_shares;
    int32_t erosion_blocked;
    int32_t boss_phase_shifts;
    int32_t boss_skill_casts;
    int32_t boss_part_transfers;
    double boss_part_transfer_total;
    int32_t split_spawns;
    int32_t death_booms;
    int32_t dot_ticks;
    int32_t elem_procs;
    int32_t zone_ticks;
    int32_t salt_cannon_shots;
} ShEnemyFullCtx;

/* =========================================================================
 * Public API
 * ========================================================================= */

/* Allocate, initialize & attach full enemy/boss/regulation/saltCannon runtime to a battle.
 * If b->hooks is NULL, ctx creates and attaches its own internal ShHookBus. */
SH_API ShEnemyFullCtx *sh_enemies_full_attach(ShBattle *b, const ShDataStore *ds);

/* In-place init / detach / destroy */
SH_API bool sh_enemies_full_init(ShEnemyFullCtx *ctx, ShBattle *b, const ShDataStore *ds);
SH_API void sh_enemies_full_detach(ShEnemyFullCtx *ctx);
SH_API void sh_enemies_full_destroy(ShEnemyFullCtx *ctx);

/* Attach an enemy handler by string ID directly to a live unit slot (works with or without ds). */
SH_API bool sh_enemies_full_attach_unit(ShEnemyFullCtx *ctx, ShBattle *b, int32_t unit_slot, const char *enemy_id);

/* Query per-unit extended runtime state (returns NULL if unattached or slot recycled). */
SH_API ShEnemyExtState *sh_enemies_full_get_ext(ShEnemyFullCtx *ctx, const ShBattle *b, int32_t unit_slot);

/* Spawn an official Salt Cannon (trap_196_cnnon) enemy-side device on (row, col). Returns unit slot or -1. */
SH_API int32_t sh_enemies_full_spawn_salt_cannon(ShEnemyFullCtx *ctx, ShBattle *b,
                                                 int32_t row, int32_t col, ShDir dir, double distance,
                                                 double hp, double atk, double sp_cost,
                                                 double init_sp, double sp_recovery);

/* Master Registry Introspection & Coverage Audit (O(1) FNV-1a lookup) */
SH_API int32_t sh_enemies_full_registered_count(void);
SH_API int32_t sh_enemies_full_active_kit_count(void);
SH_API int32_t sh_enemies_full_boss_count(void);
SH_API bool sh_enemies_full_has_handler(const char *enemy_id);
SH_API int32_t sh_enemies_full_lookup_handler(const char *enemy_id);
SH_API const char *sh_enemies_full_handler_id(int32_t handler_idx);
SH_API ShEnemyFamily sh_enemies_full_handler_family(int32_t handler_idx);
SH_API ShEnemyHandlerKind sh_enemies_full_handler_kind(int32_t handler_idx);
SH_API bool sh_enemies_full_is_boss_key(const char *enemy_id);
SH_API bool sh_enemies_full_is_self_bound(const char *enemy_id);
SH_API bool sh_enemies_full_is_hover_key(const char *enemy_id);
SH_API double sh_enemies_full_stealth_restore_for(const char *enemy_id);

/* Shared Helpers */
SH_API const char *sh_enemies_full_form_name(ShEnemyForm form);
SH_API bool sh_enemies_full_set_form(ShEnemyFullCtx *ctx, ShBattle *b, int32_t unit_slot, ShEnemyForm form);
SH_API bool sh_enemies_full_blink_forward(ShBattle *b, int32_t unit_slot, double dist,
                                          double *out_from_x, double *out_from_y);
SH_API void sh_enemies_full_expose(ShBattle *b, int32_t unit_slot, double duration, double dmg_scale);
SH_API void sh_enemies_full_lp_loss(ShEnemyFullCtx *ctx, ShBattle *b, double amount, int32_t src_slot);

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_ENEMIES_FULL_H */
