#ifndef STRONGHOLD_SH_WIRE_H
#define STRONGHOLD_SH_WIRE_H

/* =========================================================================
 * sh_wire.h — Pure C23 Shared Read-Only GameData Registry & Zero-Alloc
 *             Direct Linear-Memory Combat Wire Frame Streamer
 *
 * Emits wire-exact JSON frames directly from ShBattle linear memory into
 * caller buffers with zero V8/JS objects and zero heap allocations:
 *   - b.snap   (10 Hz unit state, DP, boss HP, down ops, elemental gauges)
 *   - b.sync   (periodic Murmur3 state digest + done flag)
 *   - b.damage (damage/healing leaderboard per owner & operator)
 *   - b.ev     (coalesced combat event ring buffer)
 *   - b.ext    (shared boss HP change log)
 * ========================================================================= */

#include "sh_sim.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Snapshot Unit Flag Bitmask (UF) & Animation State (ANIM)
 * ========================================================================= */

#define SH_UF_BLOCKED   (UINT32_C(1) << 0)  /* 1   */
#define SH_UF_STUNNED   (UINT32_C(1) << 1)  /* 2   */
#define SH_UF_FROZEN    (UINT32_C(1) << 2)  /* 4   */
#define SH_UF_STEALTH   (UINT32_C(1) << 3)  /* 8   */
#define SH_UF_SKILL     (UINT32_C(1) << 4)  /* 16  */
#define SH_UF_SHIELD    (UINT32_C(1) << 5)  /* 32  */
#define SH_UF_INVULN    (UINT32_C(1) << 6)  /* 64  */
#define SH_UF_COLD      (UINT32_C(1) << 7)  /* 128 */
#define SH_UF_SLEEP     (UINT32_C(1) << 8)  /* 256 */
#define SH_UF_FLYING    (UINT32_C(1) << 9)  /* 512 */

typedef enum ShAnimState {
    SH_ANIM_IDLE   = 0,
    SH_ANIM_MOVE   = 1,
    SH_ANIM_ATTACK = 2,
    SH_ANIM_SKILL  = 3,
    SH_ANIM_DIE    = 4,
    SH_ANIM_STUN   = 5,
    SH_ANIM_DEPLOY = 6
} ShAnimState;

/* =========================================================================
 * A. Shared Immutable GameData Registry (lock-free read across all matches)
 * ========================================================================= */

#define SH_UNIT_ID_MAX     48
#define SH_UNIT_MAX_BONDS  4

typedef struct ShUnitDefEntry {
    int32_t def_id;
    char id_str[SH_UNIT_ID_MAX];
    ShUnitBase base;
    ShAttackProfile profile;
    ShSkill skill;
    int32_t rel_range_rc[SH_MAX_RANGE_CELLS * 2];
    int32_t rel_range_count;
    uint8_t tier;
    uint8_t pool_copies;
    uint8_t bond_ids[SH_UNIT_MAX_BONDS];
    uint8_t bond_count;
} ShUnitDefEntry;

typedef struct ShGameData {
    ShUnitDefEntry *entries;
    int32_t count;
    int32_t cap;
    /* Open-addressing FNV-1a string map: id_str -> entry index in entries[] */
    uint32_t *str_hashes;
    int32_t  *str_slots;
    uint32_t  str_mask;
    /* Open-addressing integer map: def_id -> entry index in entries[] */
    int32_t  *id_keys;
    int32_t  *id_slots;
    uint32_t  id_mask;
} ShGameData;

/* Create / destroy a shared unit definition registry. */
SH_API ShGameData *sh_gd_create(int32_t initial_cap);
SH_API void sh_gd_destroy(ShGameData *gd);

/* Register (or update by id_str) a unit definition.
 * If entry->def_id < 0, assigns a positive sequential def_id automatically.
 * Returns the assigned def_id, or -1 on error. */
SH_API int32_t sh_gd_register_unit(ShGameData *gd, const ShUnitDefEntry *entry);

/* O(1) lock-free FNV-1a lookup by string ID; returns def_id or -1 if absent. */
SH_API int32_t sh_gd_find_unit(const ShGameData *gd, const char *id_str);

/* O(1) lock-free lookup by integer def_id; returns read-only entry or NULL. */
SH_API const ShUnitDefEntry *sh_gd_get_unit(const ShGameData *gd, int32_t def_id);

/* Number of registered definitions. */
SH_API int32_t sh_gd_count(const ShGameData *gd);

/* Instantiate an ally directly from def_id into ShBattle with zero marshalling.
 * Copies base/profile/skill/range directly from read-only registry and sets
 * u->def_id = def->def_id. Returns unit slot index or -1 on failure. */
SH_API int32_t sh_gd_spawn_ally_into_battle(const ShGameData *gd, ShBattle *b,
                                            int32_t def_id, int32_t player_idx,
                                            ShUnitKind kind, int32_t board_r,
                                            int32_t board_c, ShDir dir, bool ground);

/* =========================================================================
 * B. Combat Event Ring Buffer (SH_EVENT_RING_CAP = 2048, drops oldest half)
 * ========================================================================= */

#define SH_EVENT_RING_CAP 2048u

typedef enum ShEventType {
    SH_EV_SPAWN  = 0,
    SH_EV_DEPLOY = 1,
    SH_EV_DIE    = 2,
    SH_EV_LEAK   = 3,
    SH_EV_ATK    = 4,
    SH_EV_DMG    = 5,
    SH_EV_HEAL   = 6,
    SH_EV_SKILL  = 7,
    SH_EV_STATUS = 8,
    SH_EV_FX     = 9,
    SH_EV_ENGAGE = 10,
    SH_EV_RATE   = 11
} ShEventType;

typedef enum ShAtkVisKind {
    SH_ATK_VIS_NONE       = 0,
    SH_ATK_VIS_ARROW      = 1,
    SH_ATK_VIS_ORB        = 2,
    SH_ATK_VIS_BOLT       = 3,
    SH_ATK_VIS_ENEMY      = 4,
    SH_ATK_VIS_BEAM       = 5,
    SH_ATK_VIS_BOMB       = 6,
    SH_ATK_VIS_LOB        = 7,
    SH_ATK_VIS_DRONE      = 8,
    SH_ATK_VIS_BOOMERANG  = 9,
    SH_ATK_VIS_DRONE_BOMB = 10,
    SH_ATK_VIS_CHAIN      = 11,
    SH_ATK_VIS_CHAIN_HEAL = 12
} ShAtkVisKind;

typedef struct ShEvent {
    uint8_t type;       /* ShEventType */
    uint8_t subtype;    /* ShDmgType / ShStatusId / fx kind */
    uint8_t flags;      /* extra flags (e.g. skill on/off, crit) */
    uint8_t _pad;
    int32_t src_id;     /* primary / source unit id (-1 if none) */
    int32_t dst_id;     /* target / killer unit id (-1 if none) */
    int32_t arg_i;      /* def_id / dir / lpr / extra integer */
    double  val;        /* damage / heal / duration / magnitude */
    double  x;          /* world x */
    double  y;          /* world y */
} ShEvent;

typedef struct ShEventRing {
    ShEvent  items[SH_EVENT_RING_CAP];
    uint32_t head;
    uint32_t count;
    uint64_t dropped;
} ShEventRing;

SH_API void sh_ev_ring_init(ShEventRing *ring);
SH_API void sh_ev_ring_clear(ShEventRing *ring);
SH_API void sh_ev_ring_push(ShEventRing *ring, const ShEvent *ev);

/* Convenience event recorders */
static inline void sh_ev_push_spawn(ShEventRing *r, int32_t id, int32_t def_id, double x, double y) {
    ShEvent e = { .type = SH_EV_SPAWN, .src_id = id, .dst_id = -1, .arg_i = def_id, .x = x, .y = y };
    sh_ev_ring_push(r, &e);
}
static inline void sh_ev_push_deploy(ShEventRing *r, int32_t id, double x, double y, int32_t dir) {
    ShEvent e = { .type = SH_EV_DEPLOY, .src_id = id, .dst_id = -1, .arg_i = dir, .x = x, .y = y };
    sh_ev_ring_push(r, &e);
}
static inline void sh_ev_push_die(ShEventRing *r, int32_t id, int32_t killer_id) {
    ShEvent e = { .type = SH_EV_DIE, .src_id = id, .dst_id = killer_id };
    sh_ev_ring_push(r, &e);
}
static inline void sh_ev_push_leak(ShEventRing *r, int32_t id, int32_t lpr) {
    ShEvent e = { .type = SH_EV_LEAK, .src_id = id, .dst_id = -1, .arg_i = lpr };
    sh_ev_ring_push(r, &e);
}
static inline void sh_ev_push_atk(ShEventRing *r, int32_t src_id, int32_t dst_id) {
    ShEvent e = { .type = SH_EV_ATK, .subtype = SH_ATK_VIS_NONE, .src_id = src_id, .dst_id = dst_id };
    sh_ev_ring_push(r, &e);
}
static inline void sh_ev_push_atk_vis(ShEventRing *r, int32_t src_id, int32_t dst_id, uint8_t vis) {
    ShEvent e = { .type = SH_EV_ATK, .subtype = vis, .src_id = src_id, .dst_id = dst_id };
    sh_ev_ring_push(r, &e);
}
static inline void sh_ev_push_engage(ShEventRing *r, int32_t id) {
    ShEvent e = { .type = SH_EV_ENGAGE, .src_id = id, .dst_id = -1 };
    sh_ev_ring_push(r, &e);
}
static inline void sh_ev_push_rate(ShEventRing *r, int32_t id, double interval) {
    ShEvent e = { .type = SH_EV_RATE, .src_id = id, .dst_id = -1, .val = interval };
    sh_ev_ring_push(r, &e);
}
static inline void sh_ev_push_dmg(ShEventRing *r, int32_t src_id, int32_t dst_id, double amount, uint8_t dmg_type) {
    ShEvent e = { .type = SH_EV_DMG, .subtype = dmg_type, .src_id = src_id, .dst_id = dst_id, .val = amount };
    sh_ev_ring_push(r, &e);
}
static inline void sh_ev_push_heal(ShEventRing *r, int32_t src_id, int32_t dst_id, double amount) {
    ShEvent e = { .type = SH_EV_HEAL, .src_id = src_id, .dst_id = dst_id, .val = amount };
    sh_ev_ring_push(r, &e);
}
static inline void sh_ev_push_skill(ShEventRing *r, int32_t id, bool active) {
    ShEvent e = { .type = SH_EV_SKILL, .flags = active ? 1u : 0u, .src_id = id, .dst_id = -1 };
    sh_ev_ring_push(r, &e);
}
static inline void sh_ev_push_status(ShEventRing *r, int32_t dst_id, uint8_t status_id, double duration) {
    ShEvent e = { .type = SH_EV_STATUS, .subtype = status_id, .src_id = -1, .dst_id = dst_id, .val = duration };
    sh_ev_ring_push(r, &e);
}
static inline void sh_ev_push_fx(ShEventRing *r, uint8_t fx_id, double x, double y, double val) {
    ShEvent e = { .type = SH_EV_FX, .subtype = fx_id, .src_id = -1, .dst_id = -1, .val = val, .x = x, .y = y };
    sh_ev_ring_push(r, &e);
}

/* =========================================================================
 * C. Direct Linear-Memory Wire Frame Encoders (snprintf-style overflow safe)
 *
 * Every emitter writes NUL-terminated JSON into `out[0..cap-1]` when `out`
 * and `cap > 0`, and returns the EXACT byte length required (excluding NUL).
 * If return value >= cap, output was truncated and caller may resize to
 * `ret + 1` and re-invoke (drain-on-success emitters preserve state on
 * truncation or size query `cap == 0`).
 * ========================================================================= */

/* Compute UF bitmask and ANIM state for a unit (read-only, thread-safe). */
SH_API uint32_t sh_wire_unit_flags(const ShBattle *b, const ShUnit *u);
SH_API uint32_t sh_wire_unit_anim(const ShBattle *b, const ShUnit *u);

/* Emit b.snap JSON directly from ShBattle linear memory. */
SH_API size_t sh_wire_emit_snap(const ShBattle *b, const char *field_id,
                                char *out, size_t cap);

/* Emit b.sync JSON with Murmur3 state hash (and "done":true when finished). */
SH_API size_t sh_wire_emit_sync(const ShBattle *b, const char *battle_id,
                                char *out, size_t cap);

/* Emit m.damage JSON matching match damageBoard format. `gd` may be NULL. */
SH_API size_t sh_wire_emit_damage(const ShBattle *b, const char *field_id,
                                  const char *kind, int32_t round_num,
                                  const ShGameData *gd,
                                  char *out, size_t cap);

/* Emit m.damage JSON with canonical string matchId, phase, status ("live"|"frozen"),
 * available:true, and real string playerIds/names/seats. */
SH_API size_t sh_wire_emit_match_damage(const ShBattle *b, const char *match_id,
                                        const char *phase, int32_t round_num,
                                        bool frozen,
                                        const char *const *player_ids,
                                        const char *const *player_names,
                                        const int32_t *player_seats,
                                        int32_t player_str_count,
                                        const ShGameData *gd,
                                        char *out, size_t cap);

/* Emit aggregated m.damage JSON across multiple per-seat battles. */
SH_API size_t sh_wire_emit_match_damage_multi(const ShBattle *const *battles,
                                              int32_t seat_count,
                                              const char *match_id,
                                              const char *phase, int32_t round_num,
                                              bool frozen,
                                              const char *const *player_ids,
                                              const char *const *player_names,
                                              const ShGameData *gd,
                                              char *out, size_t cap);

/* Emit aggregated m.damage JSON with explicit per-seat player_idx (supports shared 2P Boss & UNITE battles). */
SH_API size_t sh_wire_emit_match_damage_multi_ex(const ShBattle *const *battles,
                                                 const int32_t *player_idxs,
                                                 int32_t seat_count,
                                                 const char *match_id,
                                                 const char *phase, int32_t round_num,
                                                 bool frozen,
                                                 const char *const *player_ids,
                                                 const char *const *player_names,
                                                 const ShGameData *gd,
                                                 char *out, size_t cap);

/* Emit b.ev JSON from event ring. Returns 0 if ring is empty.
 * Drains ring only when `out != NULL && ret < cap`. */
SH_API size_t sh_wire_emit_events(ShEventRing *ring, const char *field_id,
                                  double gt, char *out, size_t cap);

/* =========================================================================
 * D. Cadence, Coalescing & Shared-Boss b.ext Tracker
 * ========================================================================= */

#define SH_BOSS_LOG_CAP         1024
#define SH_WIRE_DAMAGE_MS       1000

typedef struct ShBossHpEntry {
    int32_t tick;
    int64_t hp;
} ShBossHpEntry;

typedef struct ShWireTracker {
    double   speed;
    double   snap_hz;
    int32_t  snapshot_every;
    int32_t  last_snap_tick;
    int32_t  last_sync_tick;
    int64_t  damage_at_ms;
    int64_t  damage_interval_ms;
    int64_t  last_boss_hp;
    int32_t  boss_log_count;
    ShBossHpEntry boss_log[SH_BOSS_LOG_CAP];
} ShWireTracker;

/* Exact snapshot cadence: max(3, ceil(speed / (SH_TICK * hz * 3)) * 3). */
SH_API int32_t sh_wire_snapshot_every(double speed, double hz);

SH_API void sh_wire_tracker_init(ShWireTracker *tr, double speed, double snap_hz, int64_t now_ms);
SH_API void sh_wire_tracker_set_speed(ShWireTracker *tr, double speed, double snap_hz);

/* Snapshot & sync cadence checks */
SH_API bool sh_wire_tracker_should_snap(const ShWireTracker *tr, const ShBattle *b);
SH_API void sh_wire_tracker_mark_snap(ShWireTracker *tr, const ShBattle *b);
SH_API bool sh_wire_tracker_is_sync(const ShWireTracker *tr, const ShBattle *b);
SH_API void sh_wire_tracker_mark_sync(ShWireTracker *tr, const ShBattle *b);

/* Returns true when `now_ms >= tr->damage_at_ms` and schedules next window. */
SH_API bool sh_wire_tracker_poll_damage(ShWireTracker *tr, int64_t now_ms);

/* Records shared boss HP change into b.ext log. Returns true if HP changed. */
SH_API bool sh_wire_tracker_record_boss(ShWireTracker *tr, const ShBattle *b);

/* Emit b.ext JSON: {"t":"b.ext","battleId":"...","bossHp":[[tick,hp],...]}.
 * Returns 0 if no boss HP changes pending. Drains log only if `out && ret < cap`. */
SH_API size_t sh_wire_emit_ext(ShWireTracker *tr, const char *battle_id,
                               char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_WIRE_H */
