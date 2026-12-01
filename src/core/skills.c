/* src/core/skills.c — Full skill runtime (exact port of server/sim/skills.js) */

#include "stronghold/sh_skills.h"
#include "stronghold/sh_hooks.h"
#include <math.h>
#include <string.h>

static inline bool is_timed_kind(ShSkillKind k) {
    return k == SH_SK_DURATION || k == SH_SK_AMMO || k == SH_SK_TOGGLE;
}

static inline double unit_sp_cost_flat(const ShBattle *b, ShUnit *u) {
    if (!b || !u) return 0.0;
    return sh_unit_stats_fast(b, u)->sp_cost_flat;
}

static void skill_apply_buff(ShSkillRuntime *rt, ShBattle *b, ShUnit *u) {
    if (!rt || !b || !u) return;
    if (rt->has_skill_buff) {
        ShBuff bf = rt->skill_buff;
        if (rt->buff_key_hash == 0u) {
            rt->buff_key_hash = 0x5C110000u ^ (uint32_t)(u->id > 0 ? u->id : (u->slot + 1));
        }
        bf.key_hash = rt->buff_key_hash;
        bf.source_uid = u->slot;
        bf.duration = INFINITY;
        sh_unit_add_buff(b, u, &bf);
    }
    if (rt->has_range_override && u->ally_idx >= 0 && b->ally_ranges) {
        sh_unit_refresh_range(b, u);
    }
}

static void skill_remove_buff(ShSkillRuntime *rt, ShBattle *b, ShUnit *u) {
    if (!rt || !b || !u) return;
    if (rt->has_skill_buff && rt->buff_key_hash != 0u) {
        int32_t idx = sh_unit_find_buff(b, u, rt->buff_key_hash);
        if (idx >= 0) sh_unit_remove_buff_idx(b, u, idx);
    }
    if (rt->has_range_override && u->ally_idx >= 0 && b->ally_ranges) {
        sh_unit_refresh_range(b, u);
    }
}

void sh_skill_rt_init(ShSkillRuntime *rt, ShSkillKind kind, ShSkillTrigger trigger,
                      ShSkillSpType sp_type, double sp_cost, double init_sp,
                      double duration, int32_t ammo_max, int32_t max_charges) {
    if (!rt) return;
    memset(rt, 0, sizeof(*rt));

    rt->kind = kind;
    rt->trigger = trigger;
    rt->sp_type = sp_type;
    rt->sp_cost = (isfinite(sp_cost) && sp_cost > 0.0) ? sp_cost : 0.0;
    rt->sp_cost_mul = 1.0;
    rt->init_sp = (isfinite(init_sp) && init_sp > 0.0) ? init_sp : 0.0;
    rt->duration = (isfinite(duration) && duration > 0.0) ? duration : 0.0;
    rt->ammo_max = ammo_max > 0 ? ammo_max : 0;
    rt->max_charges = max_charges > 1 ? max_charges : 1;
    rt->manual = (trigger == SH_TRIG_MANUAL ||
                  trigger == SH_TRIG_SKILL_RANGE ||
                  trigger == SH_TRIG_ACTIVE_RANGE);
    rt->next_cast_at = -INFINITY;
    rt->op_ready_at = -INFINITY;
    rt->last_start_at = -INFINITY;
    rt->ally_hp_threshold = 1.0;

    if (kind == SH_SK_PASSIVE) {
        rt->sp_cost = 0.0;
        rt->active = true;
        return;
    }

    if (rt->sp_cost <= 0.0) {
        rt->charges = rt->max_charges;
    } else if (rt->init_sp > 0.0) {
        sh_skill_rt_gain_sp(rt, NULL, NULL, rt->init_sp, SH_SP_REASON_INIT);
    }
}

void sh_skill_rt_reset(ShSkillRuntime *rt, ShBattle *b, ShUnit *u, double carry_sp) {
    if (!rt) return;
    if (rt->active) {
        skill_remove_buff(rt, b, u);
    }
    rt->active = false;
    rt->pending_attack = false;
    rt->overdrive = false;
    rt->time_left = 0.0;
    rt->ammo_left = 0;
    rt->charges = 0;
    rt->sp = 0.0;
    rt->op_ready_at = -INFINITY;
    rt->next_cast_at = -INFINITY;

    if (rt->kind == SH_SK_PASSIVE) {
        rt->active = true;
        skill_apply_buff(rt, b, u);
        if (rt->on_start) rt->on_start(rt, b, u, rt->user_data);
        return;
    }

    double seed_sp = (isfinite(carry_sp) && carry_sp >= 0.0) ? carry_sp : rt->init_sp;
    if (rt->sp_cost <= 0.0) {
        rt->charges = rt->max_charges;
    } else if (seed_sp > 0.0) {
        sh_skill_rt_gain_sp(rt, b, u, seed_sp, SH_SP_REASON_INIT);
    }
    if (b && u && u->ally_idx >= 0 && b->ally_ranges && rt->kind != SH_SK_PASSIVE) {
        ShSkill *sk = &b->ally_ranges[u->ally_idx].skill;
        double cost = sh_skill_rt_effective_cost(rt, unit_sp_cost_flat(b, u));
        sk->sp = rt->sp;
        sk->sp_cost = cost;
        sk->active = rt->active;
        sk->duration = rt->duration;
        sk->active_left = isfinite(rt->time_left) ? rt->time_left : 0.0;
        sk->ammo_max = rt->ammo_max;
        sk->ammo_left = rt->ammo_left;
        if (cost > 0.0) u->has_skill = true;
    }
}

static inline void skill_sync_mirror(const ShSkillRuntime *rt, ShBattle *b, ShUnit *u) {
    if (!rt || !b || !u || u->ally_idx < 0 || !b->ally_ranges || rt->kind == SH_SK_PASSIVE) return;
    ShSkill *sk = &b->ally_ranges[u->ally_idx].skill;
    double cost = sh_skill_rt_effective_cost(rt, unit_sp_cost_flat(b, u));
    sk->sp = rt->sp;
    sk->sp_cost = cost;
    sk->active = rt->active;
    sk->duration = rt->duration;
    sk->active_left = isfinite(rt->time_left) ? rt->time_left : 0.0;
    sk->ammo_max = rt->ammo_max;
    sk->ammo_left = rt->ammo_left;
    if (cost > 0.0) u->has_skill = true;
}

double sh_skill_rt_effective_cost(const ShSkillRuntime *rt, double sp_cost_flat) {
    if (!rt || rt->kind == SH_SK_PASSIVE || rt->sp_cost <= 0.0) return 0.0;
    double mul = (isfinite(rt->sp_cost_mul) && rt->sp_cost_mul >= 0.0) ? rt->sp_cost_mul : 1.0;
    double flat = isfinite(sp_cost_flat) ? sp_cost_flat : 0.0;
    double c = floor(rt->sp_cost * mul + flat);
    if (!isfinite(c)) c = rt->sp_cost;
    return c < 1.0 ? 1.0 : c;
}

void sh_skill_rt_normalize(ShSkillRuntime *rt, const ShBattle *b, ShUnit *u) {
    if (!rt || rt->kind == SH_SK_PASSIVE) return;
    double cost = sh_skill_rt_effective_cost(rt, unit_sp_cost_flat(b, u));
    if (cost <= 0.0) {
        if (rt->sp > 0.0) {
            rt->sp = 0.0;
            rt->charges = rt->max_charges;
        }
        return;
    }
    while (rt->sp > cost - 1e-9 && rt->charges < rt->max_charges) {
        rt->charges++;
        if (rt->charges < rt->max_charges) {
            rt->sp -= cost;
            if (rt->sp < 0.0) rt->sp = 0.0;
        } else {
            rt->sp = cost;
        }
    }
    if (rt->charges >= rt->max_charges) {
        rt->charges = rt->max_charges;
        rt->sp = cost;
    } else if (rt->sp > cost) {
        rt->sp = cost;
    }
}

void sh_skill_rt_set_cost_mul(ShSkillRuntime *rt, const ShBattle *b, ShUnit *u, double mul) {
    if (!rt) return;
    rt->sp_cost_mul = (isfinite(mul) && mul >= 0.0) ? mul : 1.0;
    sh_skill_rt_normalize(rt, b, u);
}

double sh_skill_rt_sp_total(const ShSkillRuntime *rt, const ShBattle *b, ShUnit *u) {
    if (!rt || rt->kind == SH_SK_PASSIVE) return 0.0;
    double cost = sh_skill_rt_effective_cost(rt, unit_sp_cost_flat(b, u));
    if (rt->charges >= rt->max_charges) return (double)rt->max_charges * cost;
    return (double)rt->charges * cost + rt->sp;
}

double sh_skill_rt_gain_sp(ShSkillRuntime *rt, ShBattle *b, ShUnit *u,
                           double amount, ShSpGainReason reason) {
    if (!rt || rt->kind == SH_SK_PASSIVE || !(amount > 0.0) || !isfinite(amount)) return 0.0;

    bool ignore_lock = (reason == SH_SP_REASON_INIT || reason == SH_SP_REASON_IGNORE_LOCK);
    bool timed = is_timed_kind(rt->kind);

    if (!ignore_lock) {
        /* Blocked while timed skill is active */
        if (rt->active && timed) return 0.0;
        /* Blocked while pending attack unless multi-charge with spare charge capacity */
        if (rt->pending_attack && (rt->max_charges <= 1 || rt->charges >= rt->max_charges)) {
            return 0.0;
        }
        /* Blocked by noSp flag (apoptosis burst / doll substitute) */
        if (b && u) {
            const ShUnitStats *s = sh_unit_stats_fast(b, u);
            if (s->flags & SH_FLAG_NO_SP) return 0.0;
        }
    }

    double cost = sh_skill_rt_effective_cost(rt, unit_sp_cost_flat(b, u));
    if (cost <= 0.0) return 0.0;
    if (rt->charges >= rt->max_charges && rt->sp >= cost) return 0.0;

    rt->sp += amount;
    while (rt->sp > cost - 1e-9 && rt->charges < rt->max_charges) {
        rt->charges++;
        if (rt->charges < rt->max_charges) {
            rt->sp -= cost;
            if (rt->sp < 0.0) rt->sp = 0.0;
        } else {
            rt->sp = cost;
        }
    }
    if (rt->charges >= rt->max_charges) {
        rt->charges = rt->max_charges;
        rt->sp = cost;
    }
    skill_sync_mirror(rt, b, u);
    return amount;
}

bool sh_skill_rt_end(ShSkillRuntime *rt, ShBattle *b, ShUnit *u, ShSkillEndReason reason) {
    if (!rt || !rt->active) return false;
    if (rt->kind == SH_SK_PASSIVE && reason != SH_SK_END_DEATH) return false;

    uint32_t prev_activations = rt->activations;
    rt->active = false;
    rt->pending_attack = false;
    rt->overdrive = false;
    rt->time_left = 0.0;
    rt->ammo_left = 0;

    /* on_end runs while skill buffs/range are still applied (exact match to skills.js) */
    if (rt->on_end) rt->on_end(rt, b, u, reason, rt->user_data);

    /* If on_end re-activated the skill, the new activation owns the buffs */
    if (rt->active || rt->activations != prev_activations) return true;

    skill_sync_mirror(rt, b, u);
    skill_remove_buff(rt, b, u);
    if (b && u && b->hooks && sh_hooks_has(b->hooks, SH_HOOK_SKILL_END) && rt->kind != SH_SK_PASSIVE) {
        ShHookCtx sc;
        sh_hook_ctx_init(&sc);
        sc.unit_slot = u->slot;
        sc.source_slot = u->slot;
        sh_hooks_emit(b->hooks, b, SH_HOOK_SKILL_END, &sc);
    }
    return true;
}

void sh_skill_rt_tick(ShSkillRuntime *rt, ShBattle *b, ShUnit *u, double dt) {
    if (!rt || !(dt > 0.0) || !isfinite(dt)) return;

    if (rt->kind != SH_SK_PASSIVE && rt->sp > 0.0) {
        double c0 = sh_skill_rt_effective_cost(rt, unit_sp_cost_flat(b, u));
        if (c0 > 0.0 && rt->sp > c0) sh_skill_rt_normalize(rt, b, u);
    }

    bool timed = is_timed_kind(rt->kind);
    bool was_active_timed = (rt->active && timed);

    if (rt->active && rt->kind != SH_SK_PASSIVE) {
        if (rt->on_tick) rt->on_tick(rt, b, u, dt, rt->user_data);
        if (!rt->active) return;

        if (rt->kind == SH_SK_DURATION || (rt->kind == SH_SK_AMMO && isfinite(rt->time_left) && rt->duration > 0.0)) {
            rt->time_left -= dt;
            if (rt->time_left <= 1e-9) {
                sh_skill_rt_end(rt, b, u, SH_SK_END_DURATION);
            } else if (rt->duration > 0.0) {
                rt->overdrive = (rt->time_left <= rt->duration * 0.5 + 1e-9);
            }
        } else if (rt->kind == SH_SK_TOGGLE) {
            if (rt->toggle_sp_drain_per_sec > 0.0) {
                rt->sp -= rt->toggle_sp_drain_per_sec * dt;
                if (rt->sp <= 1e-9) {
                    rt->sp = 0.0;
                    sh_skill_rt_end(rt, b, u, SH_SK_END_TOGGLE_OFF);
                }
            }
        }
    } else if (rt->active && rt->kind == SH_SK_PASSIVE) {
        if (rt->on_tick) rt->on_tick(rt, b, u, dt, rt->user_data);
    }

    /* Natural time SP recovery (continues even when stunned; paused only by active timed skill or noSp) */
    if (rt->sp_type == SH_SP_TIME && !was_active_timed && !(rt->active && timed) &&
        (!u || (u->alive && u->deployed && !u->hidden))) {
        const ShUnitStats *s = (b && u) ? sh_unit_stats_fast(b, u) : NULL;
        if (!s || !(s->flags & SH_FLAG_NO_SP)) {
            double rate = s ? s->sp_recovery : 1.0;
            if (rate > 0.0) {
                sh_skill_rt_gain_sp(rt, b, u, rate * dt, SH_SP_REASON_TIME);
            }
        }
    }
    skill_sync_mirror(rt, b, u);
}

bool sh_skill_rt_can_cast(const ShSkillRuntime *rt, const ShBattle *b, ShUnit *u,
                          bool has_target, bool ally_low_hp) {
    if (!rt || rt->kind == SH_SK_PASSIVE) return false;
    if (rt->charges < 1) return false;

    bool timed = is_timed_kind(rt->kind);
    if (rt->active && timed) return false;
    if (rt->pending_attack) return false;

    if (u) {
        if (!u->alive || !u->deployed || u->hidden) return false;
        if (b) {
            const ShUnitStats *s = sh_unit_stats_fast(b, u);
            if (s->flags & (SH_FLAG_STUN | SH_FLAG_SILENCE)) return false;
        }
    }

    double now = b ? b->time : 0.0;
    if (rt->manual && now < rt->op_ready_at - 1e-9) return false;
    if (!timed && !rt->has_attack_override && now < rt->next_cast_at - 1e-9) return false;

    switch (rt->trigger) {
        case SH_TRIG_SP_FULL:
            return true;
        case SH_TRIG_MANUAL:
        case SH_TRIG_NEVER:
        case SH_TRIG_TAKE_DAMAGE:
            return false;
        case SH_TRIG_ALLY_LOW_HP:
            return ally_low_hp;
        case SH_TRIG_AUTO_RANGE:
        case SH_TRIG_SKILL_RANGE:
        case SH_TRIG_ACTIVE_RANGE:
        case SH_TRIG_DEFAULT:
        case SH_TRIG_SEARCH:
        case SH_TRIG_CUSTOM_RANGE:
        case SH_TRIG_GDGLOW_SKILL_2:
        case SH_TRIG_AUTO_STOP:
        default:
            return has_target;
    }
}

bool sh_skill_rt_cast(ShSkillRuntime *rt, ShBattle *b, ShUnit *u) {
    if (!rt || rt->kind == SH_SK_PASSIVE) return false;
    if (rt->charges < 1) return false;

    bool timed = is_timed_kind(rt->kind);
    if (rt->active && timed) return false;
    if (u && (!u->alive || !u->deployed)) return false;

    bool was_full = (rt->charges >= rt->max_charges);
    double cost = sh_skill_rt_effective_cost(rt, unit_sp_cost_flat(b, u));
    rt->charges--;
    if (rt->max_charges == 1 || was_full) rt->sp = 0.0;

    rt->activations++;
    double now = b ? b->time : 0.0;
    rt->last_start_at = now;
    if (rt->manual) rt->op_ready_at = now + SH_AUTO_OP_COOLDOWN;

    if (timed) {
        rt->active = true;
        rt->overdrive = false;
        if (rt->kind == SH_SK_DURATION) {
            rt->time_left = rt->duration > 0.01 ? rt->duration : 0.01;
            rt->ammo_left = 0;
        } else if (rt->kind == SH_SK_AMMO) {
            rt->time_left = (rt->duration > 0.0) ? rt->duration : INFINITY;
            rt->ammo_left = rt->ammo_max > 0 ? rt->ammo_max : 1;
            if (rt->ammo_left > rt->ammo_max) rt->ammo_max = rt->ammo_left;
        } else { /* SH_SK_TOGGLE */
            rt->time_left = INFINITY;
            rt->ammo_left = 0;
            if (rt->toggle_sp_drain_per_sec > 0.0 && rt->sp <= 0.0 && cost > 0.0) {
                rt->sp = cost;
            }
        }
    } else {
        /* SH_SK_INSTANT (including multi-charge instants) */
        rt->active = true;
        rt->overdrive = false;
        rt->pending_attack = rt->has_attack_override;
    }

    skill_sync_mirror(rt, b, u);
    skill_apply_buff(rt, b, u);
    if (b && u && b->hooks && sh_hooks_has(b->hooks, SH_HOOK_SKILL_START) && rt->kind != SH_SK_PASSIVE) {
        ShHookCtx sc;
        sh_hook_ctx_init(&sc);
        sc.unit_slot = u->slot;
        sc.source_slot = u->slot;
        sh_hooks_emit(b->hooks, b, SH_HOOK_SKILL_START, &sc);
    }

    if (rt->on_start) rt->on_start(rt, b, u, rt->user_data);

    if (!timed && !rt->pending_attack) {
        sh_skill_rt_end(rt, b, u, SH_SK_END_INSTANT);
        if (!rt->active && !rt->has_attack_override) {
            double iv = (b && u && u->alive) ? sh_unit_stats_fast(b, u)->interval : 1.0;
            if (iv > 0.0 && isfinite(iv)) rt->next_cast_at = now + iv;
        }
    }
    return true;
}

bool sh_skill_rt_toggle(ShSkillRuntime *rt, ShBattle *b, ShUnit *u) {
    if (!rt || rt->kind != SH_SK_TOGGLE) return false;
    if (rt->active) {
        return sh_skill_rt_end(rt, b, u, SH_SK_END_TOGGLE_OFF);
    }
    return sh_skill_rt_cast(rt, b, u);
}

bool sh_skill_rt_consume_ammo(ShSkillRuntime *rt, ShBattle *b, ShUnit *u) {
    if (!rt || !rt->active || rt->kind != SH_SK_AMMO) return false;
    rt->ammo_left--;
    if (rt->ammo_left <= 0) {
        rt->ammo_left = 0;
        sh_skill_rt_end(rt, b, u, SH_SK_END_AMMO);
    } else {
        skill_sync_mirror(rt, b, u);
    }
    return true;
}

void sh_skill_rt_on_attack(ShSkillRuntime *rt, ShBattle *b, ShUnit *u) {
    if (!rt) return;
    bool timed = is_timed_kind(rt->kind);
    /* Attacks made by the skill itself (pending instant or during timed skill) never recover attack-type SP */
    bool skill_attack = rt->active && (timed || rt->pending_attack);

    bool no_ammo = false;
    if (rt->active && rt->on_attack) {
        rt->on_attack(rt, b, u, &no_ammo, rt->user_data);
    }

    if (rt->active && rt->kind == SH_SK_AMMO) {
        if (!no_ammo) sh_skill_rt_consume_ammo(rt, b, u);
    } else if (rt->pending_attack && !timed) {
        rt->pending_attack = false;
        sh_skill_rt_end(rt, b, u, SH_SK_END_INSTANT);
    }

    if (rt->sp_type == SH_SP_ATTACK && !skill_attack && !(rt->active && timed)) {
        sh_skill_rt_gain_sp(rt, b, u, 1.0, SH_SP_REASON_ATTACK);
    }
}

bool sh_skill_rt_on_hit_taken(ShSkillRuntime *rt, ShBattle *b, ShUnit *u) {
    if (!rt || rt->kind == SH_SK_PASSIVE) return false;
    bool timed = is_timed_kind(rt->kind);

    if (rt->sp_type == SH_SP_HIT && !(rt->active && timed)) {
        sh_skill_rt_gain_sp(rt, b, u, 1.0, SH_SP_REASON_HIT);
    }

    if (rt->trigger == SH_TRIG_TAKE_DAMAGE && rt->charges >= 1 &&
        !rt->pending_attack && !(rt->active && timed)) {
        if (u) {
            if (!u->alive || !u->deployed || u->hidden) return false;
            if (b) {
                const ShUnitStats *s = sh_unit_stats_fast(b, u);
                if (s->flags & (SH_FLAG_STUN | SH_FLAG_SILENCE)) return false;
            }
        }
        double now = b ? b->time : 0.0;
        if (rt->manual && now < rt->op_ready_at - 1e-9) return false;
        return sh_skill_rt_cast(rt, b, u);
    }
    return false;
}

void sh_skill_rt_on_hit_dealt(ShSkillRuntime *rt, ShBattle *b, ShUnit *u,
                              int32_t target_slot, double dealt) {
    if (!rt || !rt->active || !rt->on_hit) return;
    rt->on_hit(rt, b, u, target_slot, dealt, rt->user_data);
}

void sh_skill_rt_add_ammo(ShSkillRuntime *rt, int32_t delta) {
    if (!rt || !rt->active || rt->kind != SH_SK_AMMO) return;
    rt->ammo_left += delta;
    if (rt->ammo_left < 0) rt->ammo_left = 0;
    if (rt->ammo_left > rt->ammo_max) rt->ammo_max = rt->ammo_left;
}

void sh_skill_rt_extend(ShSkillRuntime *rt, double seconds) {
    if (!rt || !rt->active || !isfinite(rt->time_left) || !isfinite(seconds)) return;
    rt->time_left += seconds;
    if (rt->time_left < 0.0) rt->time_left = 0.0;
    if (rt->duration > 0.0) {
        rt->overdrive = (rt->time_left <= rt->duration * 0.5 + 1e-9);
    }
}

void sh_skill_rt_add_charge(ShSkillRuntime *rt, const ShBattle *b, ShUnit *u, int32_t delta) {
    if (!rt || rt->kind == SH_SK_PASSIVE) return;
    int32_t nc = rt->charges + delta;
    if (nc < 0) nc = 0;
    if (nc > rt->max_charges) nc = rt->max_charges;
    rt->charges = nc;
    if (rt->charges >= rt->max_charges) {
        rt->sp = sh_skill_rt_effective_cost(rt, unit_sp_cost_flat(b, u));
    }
}

int32_t sh_skill_rt_trigger_keys(const ShSkillRuntime *rt, const ShBattle *b, ShUnit *u,
                                 int32_t *out_keys, int32_t max_keys) {
    if (!rt || !b || !u || !out_keys || max_keys <= 0) return 0;
    int32_t ext = 0;
    if (rt->trigger == SH_TRIG_ACTIVE_RANGE && !rt->no_range_extend) {
        ext = sh_unit_stats_fast(b, u)->base_range_extend;
        if (!rt->has_range_override && rt->has_skill_buff &&
            (rt->skill_buff.add_mask & (1u << SH_ADD_RANGE_EXTEND))) {
            ext += (int32_t)rt->skill_buff.add_vals[SH_ADD_RANGE_EXTEND];
        }
    }
    int32_t rel_tmp[SH_MAX_RANGE_CELLS * 2];
    int32_t cnt = 0;
    if (rt->has_range_override && rt->range_override_count > 0) {
        cnt = rt->range_override_count < SH_MAX_RANGE_CELLS ? rt->range_override_count : SH_MAX_RANGE_CELLS;
        for (int32_t i = 0; i < cnt * 2; i++) rel_tmp[i] = (int32_t)rt->range_override_rc[i];
    } else if (u->ally_idx >= 0 && b->ally_ranges) {
        const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
        cnt = ar->rel_range_count < SH_MAX_RANGE_CELLS ? ar->rel_range_count : SH_MAX_RANGE_CELLS;
        for (int32_t i = 0; i < cnt * 2; i++) rel_tmp[i] = (int32_t)ar->rel_range_rc[i];
    } else {
        return 0;
    }
    return sh_absolute_range_keys(rel_tmp, cnt, u->tile_r, u->tile_c, (ShDir)u->dir, ext, out_keys, max_keys);
}
