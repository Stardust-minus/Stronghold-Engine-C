#ifndef STRONGHOLD_SH_HOOKS_H
#define STRONGHOLD_SH_HOOKS_H

#include "sh_sim.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Priority Hook Bus & Deterministic Timer Scheduler
 * (exact semantics of server/sim/battle/hooks.js & deploy.js _releaseRemoved)
 * ========================================================================= */

#ifndef SH_MAX_HOOK_DEPTH
#define SH_MAX_HOOK_DEPTH 32
#endif

#define SH_SCHED_MAX_CATCHUP 8

typedef enum ShHookEvent {
    SH_HOOK_BATTLE_START = 0,
    SH_HOOK_TICK,
    SH_HOOK_BATTLE_END,
    SH_HOOK_DEPLOY,
    SH_HOOK_ENEMY_SPAWN,
    SH_HOOK_ENEMY_LEAK,
    SH_HOOK_BLOCKED,
    SH_HOOK_ENEMY_ATTACK_START,
    SH_HOOK_PALSY_TRIGGER,
    SH_HOOK_BEFORE_ATTACK,
    SH_HOOK_ATTACK,
    SH_HOOK_PROJECTILE_STEP,
    SH_HOOK_BOOMERANG_CAUGHT,
    SH_HOOK_HIT,
    SH_HOOK_DAMAGE_CALCULATE,
    SH_HOOK_DAMAGE_CALCULATE_TARGET,
    SH_HOOK_DAMAGE_OUTPUT,
    SH_HOOK_DAMAGE_BEFORE_APPLY,
    SH_HOOK_DAMAGE_APPLYING,
    SH_HOOK_DODGE,
    SH_HOOK_BLOCK,
    SH_HOOK_HP_DAMAGE,
    SH_HOOK_FATAL,
    SH_HOOK_HP_CHANGED,
    SH_HOOK_MODIFIER_APPLIED,
    SH_HOOK_DAMAGE_APPLIED,
    SH_HOOK_DAMAGED,
    SH_HOOK_HEAL,
    SH_HOOK_ELEMENT_HIT,
    SH_HOOK_ELEMENT_APPLIED,
    SH_HOOK_ELEMENT_BURST,
    SH_HOOK_KILL,
    SH_HOOK_DEATH,
    SH_HOOK_SP_GAIN,
    SH_HOOK_SKILL_START,
    SH_HOOK_AMMO_USED,
    SH_HOOK_SKILL_END,
    SH_HOOK_BEFORE_STATUS,
    SH_HOOK_STATUS_APPLIED,
    SH_HOOK_LAYER_GAIN,
    SH_HOOK_BOND_LAYERS_CHANGED,
    SH_HOOK_TEMP_LAYER_GAIN,
    SH_HOOK_MERCHANT_PAY,
    SH_HOOK_DOLL_SWAP,
    SH_HOOK_BARD_REGEN,
    SH_HOOK_SUMMON_KILL,
    SH_HOOK_LP_LOSS,
    SH_HOOK_COUNT
} ShHookEvent;

typedef struct ShHookCtx {
    bool stop_propagation;
    bool cancel;
    bool prevented;
    bool keep;
    bool entered;
    bool initial;
    bool cancelled;
    bool visual_attack;
    int32_t source_slot;
    int32_t target_slot;
    int32_t credit_slot;
    int32_t unit_slot;
    const int32_t *targets;
    int32_t target_count;
    double amount;
    double mul;
    ShDmgType dmg_type;
    double def_ign_flat;
    double def_ign_pct;
    double res_ign_flat;
    double res_ign_pct;
    ShStatusId status;
    double duration;
    double value;
    ShElemId elem_id;
    double dt;
    double n;
    void *user_data;
} ShHookCtx;

static inline void sh_hook_ctx_init(ShHookCtx *ctx) {
    if (!ctx) return;
    ctx->stop_propagation = false;
    ctx->cancel = false;
    ctx->prevented = false;
    ctx->keep = false;
    ctx->entered = false;
    ctx->initial = false;
    ctx->cancelled = false;
    ctx->visual_attack = false;
    ctx->source_slot = -1;
    ctx->target_slot = -1;
    ctx->credit_slot = -1;
    ctx->unit_slot = -1;
    ctx->targets = NULL;
    ctx->target_count = 0;
    ctx->amount = 0.0;
    ctx->mul = 1.0;
    ctx->dmg_type = SH_DMG_PHYS;
    ctx->def_ign_flat = 0.0;
    ctx->def_ign_pct = 0.0;
    ctx->res_ign_flat = 0.0;
    ctx->res_ign_pct = 0.0;
    ctx->status = SH_STATUS_NONE;
    ctx->duration = 0.0;
    ctx->value = 0.0;
    ctx->elem_id = SH_ELEM_BURN;
    ctx->dt = 0.0;
    ctx->n = 0.0;
    ctx->user_data = NULL;
}

typedef void (*ShHookFn)(ShBattle *b, ShHookCtx *ctx, void *user_ctx);
typedef void (*ShSchedFn)(ShBattle *b, uint32_t sched_id, int32_t fire_count, void *user_ctx);

typedef struct ShHookEntry {
    uint32_t handle_id;
    uint64_t seq;
    int32_t priority;
    int32_t owner_slot;
    int32_t next_free;
    ShHookEvent event;
    bool once;
    bool removed;
    ShHookFn fn;
    void *user_ctx;
} ShHookEntry;

typedef struct ShHookList {
    int32_t *indices;
    int32_t count;
    int32_t cap;
} ShHookList;

typedef struct ShHookSnap {
    int32_t pool_idx;
    uint32_t handle_id;
} ShHookSnap;

typedef struct ShHookSnapBuf {
    ShHookSnap *items;
    int32_t cap;
} ShHookSnapBuf;

typedef struct ShSchedEntry {
    uint32_t id;
    uint64_t seq;
    double due;
    double interval;
    int32_t owner_slot;
    int32_t count;
    bool cancelled;
    bool holds_battle;
    ShSchedFn fn;
    void *user_ctx;
} ShSchedEntry;

typedef struct ShSchedDue {
    uint32_t id;
    double due;
    uint64_t seq;
} ShSchedDue;

typedef struct ShSchedDueBuf {
    ShSchedDue *items;
    int32_t cap;
} ShSchedDueBuf;

typedef struct ShHookBus {
    uint64_t active_mask;
    uint32_t next_handle_id;
    uint64_t next_hook_seq;

    ShHookEntry *entries;
    int32_t entry_count;
    int32_t entry_cap;
    int32_t entry_free_head;

    ShHookList lists[SH_HOOK_COUNT];
    ShHookSnapBuf emit_bufs[SH_MAX_HOOK_DEPTH];

    int32_t emit_depth;
    uint32_t depth_overflows;
    uint64_t emit_counts[SH_HOOK_COUNT];

    /* Deterministic timer scheduler */
    uint32_t next_sched_id;
    uint64_t next_sched_seq;
    ShSchedEntry *scheds;
    int32_t sched_count;
    int32_t sched_cap;
    ShSchedDueBuf due_bufs[SH_MAX_HOOK_DEPTH];
    int32_t run_depth;
} ShHookBus;

/* Hook bus lifecycle */
SH_API void sh_hooks_init(ShHookBus *bus);
SH_API void sh_hooks_destroy(ShHookBus *bus);
SH_API void sh_hooks_reset(ShHookBus *bus);

/* Single bit test for active listeners */
static inline bool sh_hooks_has(const ShHookBus *bus, ShHookEvent ev) {
    return bus != NULL && (unsigned int)ev < (unsigned int)SH_HOOK_COUNT &&
           ((bus->active_mask & (UINT64_C(1) << (unsigned int)ev)) != 0u);
}

/* Registration & removal */
SH_API uint32_t sh_hooks_on(ShHookBus *bus, ShHookEvent ev, ShHookFn fn, void *user_ctx,
                            int32_t priority, int32_t owner_slot, bool once);
SH_API bool sh_hooks_off(ShHookBus *bus, uint32_t handle_id);
SH_API void sh_hooks_off_owner(ShHookBus *bus, int32_t owner_slot);
SH_API void sh_hooks_release_removed(ShHookBus *bus, int32_t owner_slot);

/* Synchronous priority-ordered emission with re-entrancy depth guard */
SH_API void sh_hooks_emit(ShHookBus *bus, ShBattle *b, ShHookEvent ev, ShHookCtx *ctx);

/* Deterministic timer scheduler */
SH_API uint32_t sh_sched_after(ShHookBus *bus, double now, double delay, ShSchedFn fn,
                               void *user_ctx, int32_t owner_slot, bool holds_battle);
SH_API uint32_t sh_sched_every(ShHookBus *bus, double now, double interval, ShSchedFn fn,
                               void *user_ctx, int32_t owner_slot, bool immediate);
SH_API bool sh_sched_cancel(ShHookBus *bus, uint32_t sched_id);
SH_API bool sh_sched_holds_battle(const ShHookBus *bus);
SH_API void sh_sched_run(ShHookBus *bus, ShBattle *b, double now);

/* =========================================================================
 * Extended Injury, Element & Status APIs (implemented in attack.c / buffs.c)
 * ========================================================================= */

/* HP loss (bypasses shields, dodge, mitigation and on-hit SP) */
SH_API double sh_deal_hp_lose(ShBattle *b, int32_t src_slot, int32_t dst_slot, double amount);

/* Element gauge recovery (pass SH_ELEM_COUNT or negative to recover all elements) */
SH_API double sh_heal_element(ShBattle *b, int32_t dst_slot, ShElemId elem, double amount);

/* Element burst interval tick helper (APOPTOSIS / NECROSIS DoT, weaken decay, SP loss) */
SH_API void sh_elem_burst_on_tick(ShBattle *b, int32_t unit_slot, ShBuff *bf);
SH_API void sh_tick_elem_bursts(ShBattle *b, double dt);

/* "Same-name takes strongest" buff application & extended status options */
SH_API bool sh_unit_apply_strongest(ShBattle *b, ShUnit *u, const ShBuff *buff);
SH_API bool sh_unit_apply_status_ex(ShBattle *b, ShUnit *u, ShStatusId status,
                                    double duration, double value, int32_t source_slot,
                                    bool force, bool resist_applied);

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_HOOKS_H */
