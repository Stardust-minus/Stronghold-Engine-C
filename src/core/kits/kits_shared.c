/* src/core/kits/kits_shared.c — Pure-C23 Shared Operator Kit Runtime
 * Zero-per-tick-malloc, deterministic IEEE-754 implementation mirroring
 * kits/shared/{tier1..6,borrow,injury,lord,summoner,version}, kits/index, and traitMods. */

#include "stronghold/sh_kits_shared.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

extern void sh_battle_kill_unit(ShBattle *b, int32_t unit_slot, int32_t killer_slot);

/* =========================================================================
 * Standard Relative Offset Grids
 * ========================================================================= */

const int32_t SH_KIT_GRID_AROUND8[16] = {
    1, -1,  1, 0,  1, 1,
    0, -1,         0, 1,
   -1, -1, -1, 0, -1, 1
};

const int32_t SH_KIT_GRID_NINE[18] = {
    1, -1,  1, 0,  1, 1,
    0, -1,  0, 0,  0, 1,
   -1, -1, -1, 0, -1, 1
};

const int32_t SH_KIT_GRID_X5[10] = {
    0, 0,  1, 0,  -1, 0,  0, 1,  0, -1
};

const int32_t SH_KIT_GRID_N4[8] = {
    1, 0,  -1, 0,  0, 1,  0, -1
};

/* =========================================================================
 * Battle <-> ShKitRuntime Association Table (zero-malloc O(1) lookup)
 * ========================================================================= */

#define SH_RT_BIND_CAP 64

typedef struct ShProfTraitState {
    int32_t prof_tag;       /* 1=geek,2=phalanx,3=librator,4=slower,5=incantation,6=stalker,7=charger,8=bearer */
    double timer;           /* merchant 3s / geek 1s / bard 1s */
    bool fortress_saved;
    double fortress_splash;
    double fortress_proj;
    bool doll_inited;
    ShDollState doll;
} ShProfTraitState;

typedef struct ShRtBinding {
    const ShBattle *battle;
    ShKitRuntime *rt;
    uint32_t h_before_attack;
    uint32_t h_attack;
    uint32_t h_fatal;
} ShRtBinding;

static ShRtBinding g_rt_bindings[SH_RT_BIND_CAP];
static ShProfTraitState g_prof_traits[SH_RT_BIND_CAP][SH_MAX_ALLIES];
static ShOpKitRegistry g_default_opkit_registry;
static bool g_default_opkit_reg_inited = false;

#define SH_KIT_RESET_CB_CAP 16
static ShKitBattleResetFn g_kit_reset_cbs[SH_KIT_RESET_CB_CAP];
static int32_t g_kit_reset_cb_count = 0;

void sh_kit_register_reset_cb(ShKitBattleResetFn fn) {
    if (!fn) return;
    for (int32_t i = 0; i < g_kit_reset_cb_count; i++) {
        if (g_kit_reset_cbs[i] == fn) return;
    }
    if (g_kit_reset_cb_count < SH_KIT_RESET_CB_CAP) {
        g_kit_reset_cbs[g_kit_reset_cb_count++] = fn;
    }
}

static void rt_fire_reset_cbs(const ShBattle *b, const ShKitRuntime *rt) {
    for (int32_t i = 0; i < g_kit_reset_cb_count; i++) {
        if (g_kit_reset_cbs[i]) g_kit_reset_cbs[i](b, rt);
    }
}

static int32_t rt_find_binding_idx(const ShKitRuntime *rt) {
    if (!rt) return -1;
    for (int32_t i = 0; i < SH_RT_BIND_CAP; i++) {
        if (g_rt_bindings[i].rt == rt) return i;
    }
    return -1;
}

static ShRtBinding *rt_find_binding(const ShKitRuntime *rt) {
    int32_t idx = rt_find_binding_idx(rt);
    return idx >= 0 ? &g_rt_bindings[idx] : NULL;
}

static ShProfTraitState *rt_prof_state(const ShKitRuntime *rt, int32_t slot) {
    if (!rt || slot < 0 || slot >= SH_MAX_UNITS) return NULL;
    int32_t bidx = rt_find_binding_idx(rt);
    if (bidx < 0) return NULL;
    int16_t aidx = rt->states[slot].ally_data_idx;
    if (aidx < 0 || aidx >= SH_MAX_ALLIES) return NULL;
    return &g_prof_traits[bidx][aidx];
}

static void rt_bind_battle(const ShBattle *b, ShKitRuntime *rt) {
    if (!b || !rt) return;
    int32_t free_idx = -1;
    for (int32_t i = 0; i < SH_RT_BIND_CAP; i++) {
        if (g_rt_bindings[i].battle == b || g_rt_bindings[i].rt == rt) {
            g_rt_bindings[i].battle = b;
            g_rt_bindings[i].rt = rt;
            g_rt_bindings[i].h_before_attack = 0u;
            g_rt_bindings[i].h_attack = 0u;
            g_rt_bindings[i].h_fatal = 0u;
            memset(g_prof_traits[i], 0, sizeof(g_prof_traits[i]));
            return;
        }
        if (free_idx < 0 && g_rt_bindings[i].battle == NULL) free_idx = i;
    }
    if (free_idx >= 0) {
        g_rt_bindings[free_idx].battle = b;
        g_rt_bindings[free_idx].rt = rt;
        g_rt_bindings[free_idx].h_before_attack = 0u;
        g_rt_bindings[free_idx].h_attack = 0u;
        g_rt_bindings[free_idx].h_fatal = 0u;
        memset(g_prof_traits[free_idx], 0, sizeof(g_prof_traits[free_idx]));
    }
}

static void rt_unbind(const ShKitRuntime *rt) {
    if (!rt) return;
    for (int32_t i = 0; i < SH_RT_BIND_CAP; i++) {
        if (g_rt_bindings[i].rt == rt) {
            g_rt_bindings[i].battle = NULL;
            g_rt_bindings[i].rt = NULL;
            g_rt_bindings[i].h_before_attack = 0u;
            g_rt_bindings[i].h_attack = 0u;
            g_rt_bindings[i].h_fatal = 0u;
            memset(g_prof_traits[i], 0, sizeof(g_prof_traits[i]));
        }
    }
}

ShKitRuntime *sh_kit_runtime_for_battle(const ShBattle *b) {
    if (!b) return NULL;
    for (int32_t i = 0; i < SH_RT_BIND_CAP; i++) {
        if (g_rt_bindings[i].battle == b) return g_rt_bindings[i].rt;
    }
    return NULL;
}

ShKitRuntime *sh_kit_runtime_for_unit(const ShUnit *u) {
    if (!u) return NULL;
    uintptr_t pu = (uintptr_t)u;
    for (int32_t i = 0; i < SH_RT_BIND_CAP; i++) {
        const ShBattle *b = g_rt_bindings[i].battle;
        if (!b || !b->units || b->unit_cap <= 0) continue;
        uintptr_t lo = (uintptr_t)b->units;
        uintptr_t hi = lo + (uintptr_t)b->unit_cap * sizeof(ShUnit);
        if (pu >= lo && pu < hi) return g_rt_bindings[i].rt;
    }
    return NULL;
}

/* =========================================================================
 * Internal Helpers
 * ========================================================================= */

static inline bool valid_slot(const ShBattle *b, int32_t slot) {
    return b != NULL && slot >= 0 && slot < b->unit_count;
}

static inline void copy_str(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void normalize_chess_key(const char *raw, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!raw) return;
    size_t n = strlen(raw);
    if (n >= 2 && raw[n - 2] == '_' && (raw[n - 1] == 'a' || raw[n - 1] == 'b')) {
        n -= 2;
    }
    if (n >= cap) n = cap - 1;
    memcpy(out, raw, n);
    out[n] = '\0';
}

static bool unit_on_key_bits(const ShUnit *u, const uint64_t *bits) {
    if (!u || !u->alive || u->hidden) return false;
    if (u->side == SH_SIDE_ALLY) {
        if (!sh_grid_in_bounds(u->tile_r, u->tile_c)) return false;
        int32_t k = u->tile_r * SH_COLS + u->tile_c;
        return (bits[k >> 6] & (UINT64_C(1) << (k & 63))) != 0u;
    }
    int32_t keys[32];
    int32_t n = sh_collider_keys(u, keys, 32);
    for (int32_t i = 0; i < n; i++) {
        int32_t k = keys[i];
        if (k >= 0 && k < SH_TILES && (bits[k >> 6] & (UINT64_C(1) << (k & 63)))) {
            return true;
        }
    }
    return false;
}

static bool build_range_bits(const ShBattle *b, const ShUnit *src,
                             const int32_t *rel_offsets_rc, int32_t rel_count,
                             uint64_t out_bits[(SH_TILES + 63) / 64]) {
    memset(out_bits, 0, sizeof(uint64_t) * ((SH_TILES + 63) / 64));
    if (!b || !src) return false;
    if (rel_offsets_rc && rel_count > 0) {
        int32_t keys[SH_MAX_RANGE_CELLS];
        int32_t kn = sh_absolute_range_keys(rel_offsets_rc, rel_count,
                                            src->tile_r, src->tile_c, (ShDir)src->dir, 0,
                                            keys, SH_MAX_RANGE_CELLS);
        for (int32_t i = 0; i < kn; i++) {
            int32_t k = keys[i];
            if (k >= 0 && k < SH_TILES) out_bits[k >> 6] |= (UINT64_C(1) << (k & 63));
        }
        return kn > 0;
    }
    if (src->ally_idx >= 0 && b->ally_ranges) {
        memcpy(out_bits, b->ally_ranges[src->ally_idx].range_key_bits,
               sizeof(uint64_t) * ((SH_TILES + 63) / 64));
        return b->ally_ranges[src->ally_idx].range_key_count > 0;
    }
    /* Fallback: unit's own tile */
    if (sh_grid_in_bounds(src->tile_r, src->tile_c)) {
        int32_t k = src->tile_r * SH_COLS + src->tile_c;
        out_bits[k >> 6] |= (UINT64_C(1) << (k & 63));
        return true;
    }
    return false;
}

static bool tile_reserved_check(const ShBattle *b, int32_t r, int32_t c) {
    if (!sh_grid_in_bounds(r, c)) return true;
    int32_t k = r * SH_COLS + c;
    if (b->occ[k] >= 0) return true;
    for (int32_t i = 0; i < b->ally_count; i++) {
        const ShUnit *a = &b->units[b->ally_slots[i]];
        if (a->removed) continue;
        if (!a->alive && a->kind == SH_KIND_OP) {
            if ((a->home_r == r && a->home_c == c) ||
                (a->has_body && a->body_r == r && a->body_c == c)) {
                return true;
            }
        }
    }
    return false;
}

static double enemy_rem_dist_approx(const ShBattle *b, const ShUnit *e) {
    if (!b || !e) return INFINITY;
    if (e->rem_dist_valid) return e->cached_rem_dist;
    if (e->route_idx >= 0 && b->routes) {
        const ShRoute *rt = &b->routes[e->route_idx];
        if (rt->finished) return 0.0;
        const ShRouteSpec *rs = NULL;
        if (rt->spawn_idx >= 0) {
            if (b->shared_wave && rt->spawn_idx < b->shared_wave->count)
                rs = &b->shared_wave->entries[rt->spawn_idx].route;
            else if (b->spawns && rt->spawn_idx < b->spawn_count)
                rs = &b->spawns[rt->spawn_idx].route;
        }
        if (rs && rt->leg_idx < rs->leg_count) {
            double total = 0.0;
            double px = e->x, py = e->y;
            for (int32_t li = rt->leg_idx; li < rs->leg_count; li++) {
                const ShRouteLeg *lg = &rs->legs[li];
                if (lg->type == SH_LEG_MOVE) {
                    double nx = (double)lg->c + lg->reach_offset_x;
                    double ny = (double)lg->r + lg->reach_offset_y;
                    total += sh_hypot_fast(nx - px, ny - py);
                    px = nx; py = ny;
                }
            }
            return total;
        }
    }
    return sh_hypot_fast((double)b->cfg.rect.c1 - e->x, (double)b->cfg.rect.r0 - e->y);
}

static ShAllyKitData *ensure_ally_data(ShKitRuntime *rt, int32_t unit_slot) {
    if (!rt || unit_slot < 0 || unit_slot >= SH_MAX_UNITS) return NULL;
    ShOpKitState *st = &rt->states[unit_slot];
    if (st->ally_data_idx >= 0 && st->ally_data_idx < SH_MAX_ALLIES) {
        ShAllyKitData *ad = &rt->ally_data[st->ally_data_idx];
        if (ad->in_use && ad->unit_slot == unit_slot) return ad;
    }
    for (int32_t i = 0; i < SH_MAX_ALLIES; i++) {
        if (!rt->ally_data[i].in_use) {
            memset(&rt->ally_data[i], 0, sizeof(ShAllyKitData));
            rt->ally_data[i].in_use = true;
            rt->ally_data[i].unit_slot = unit_slot;
            st->ally_data_idx = (int16_t)i;
            st->active = true;
            st->unit_slot = unit_slot;
            if (rt->battle && unit_slot < rt->battle->unit_count) {
                st->unit_id = rt->battle->units[unit_slot].id;
                st->deploy_seq = rt->battle->units[unit_slot].deploy_seq;
                rt->ally_data[i].last_stat_attacks = rt->battle->units[unit_slot].stat_attacks;
                rt->ally_data[i].last_stat_kills = rt->battle->units[unit_slot].stat_kills;
                rt->ally_data[i].was_alive = rt->battle->units[unit_slot].alive && rt->battle->units[unit_slot].deployed;
            }
            return &rt->ally_data[i];
        }
    }
    return NULL;
}

static bool has_status_abnormal(ShStatusId st) {
    switch (st) {
        case SH_STATUS_STUN:
        case SH_STATUS_FREEZE:
        case SH_STATUS_COLD:
        case SH_STATUS_SLEEP:
        case SH_STATUS_SILENCE:
        case SH_STATUS_FEAR:
        case SH_STATUS_ATTRACT:
        case SH_STATUS_TREMBLE:
        case SH_STATUS_BIND:
        case SH_STATUS_LEVITATE:
        case SH_STATUS_DISARM:
        case SH_STATUS_PALSY:
        case SH_STATUS_SLUGGISH:
        case SH_STATUS_SLOW:
            return true;
        default:
            return false;
    }
}

/* Forward declarations for internal hook callbacks */
static void rt_sync_single_aura(ShKitRuntime *rt, ShKitAura *aura);
static void rt_tick_auras(ShKitRuntime *rt, double dt);
static void rt_tick_zones(ShKitRuntime *rt, double dt);
static void rt_tick_skills(ShKitRuntime *rt, double dt);
static void rt_tick_trait_mods(ShKitRuntime *rt, double dt);
static void rt_tick_fears(ShKitRuntime *rt, double dt);
static void rt_tick_decks(ShKitRuntime *rt, double dt);

/* =========================================================================
 * Section A: Runtime Lifecycle, State Access & Blackboard Lookup
 * ========================================================================= */

ShKitRuntime *sh_kit_runtime_create(void) {
    ShKitRuntime *rt = (ShKitRuntime *)calloc(1, sizeof(ShKitRuntime));
    if (!rt) return NULL;
    sh_kit_runtime_init(rt);
    return rt;
}

void sh_kit_runtime_destroy(ShKitRuntime *rt) {
    if (!rt) return;
    sh_kit_runtime_uninstall(rt);
    free(rt);
}

void sh_kit_runtime_init(ShKitRuntime *rt) {
    if (!rt) return;
    memset(rt, 0, sizeof(*rt));
    for (int32_t i = 0; i < SH_MAX_UNITS; i++) {
        rt->states[i].unit_slot = i;
        rt->states[i].ally_data_idx = -1;
        rt->states[i].skill_idx = -1;
    }
    for (int32_t i = 0; i < SH_MAX_ALLIES; i++) {
        rt->ally_data[i].unit_slot = -1;
    }
    sh_tokens_init(&rt->tokens);
}

void sh_kit_runtime_reset(ShKitRuntime *rt) {
    if (!rt) return;
    ShBattle *b = rt->battle;
    ShHookBus *bus = rt->bus;
    const ShOpKitRegistry *reg = rt->registry;
    bool was_installed = rt->installed;
    if (was_installed) sh_kit_runtime_uninstall(rt);
    sh_kit_runtime_init(rt);
    if (was_installed && b && bus) {
        sh_kit_runtime_install(rt, b, bus, reg);
    }
}

/* Master hook callbacks on ShHookBus */
static void rt_on_battle_start(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    (void)b; (void)ctx;
    ShKitRuntime *rt = (ShKitRuntime *)user_ctx;
    if (!rt) return;
    sh_kit_sync_auras(rt);
    rt_tick_trait_mods(rt, 0.0);
    for (int32_t i = 0; i < rt->deck_count; i++) {
        ShSummonDeck *dk = &rt->decks[i];
        if (!dk->active) continue;
        if (valid_slot(rt->battle, dk->owner_slot) && sh_kit_unit_up(&rt->battle->units[dk->owner_slot])) {
            sh_kit_summon_deck_gain(rt, i, dk->charge);
        }
    }
}

static void rt_sync_prof_buffs(ShKitRuntime *rt, ShBattle *b, int32_t slot) {
    if (!rt || !b || slot < 0 || slot >= SH_MAX_UNITS || !valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (!u->alive || !u->deployed) return;
    ShOpKitState *st = &rt->states[slot];
    ShProfTraitState *pt = rt_prof_state(rt, slot);
    bool sk_act = sh_kit_skill_active(rt, slot);

    if (st->subprof == SH_SUBPROF_FORTRESS && u->ally_idx >= 0 && b->ally_ranges && pt) {
        ShAttackProfile *p = &b->ally_ranges[u->ally_idx].profile;
        if (!pt->fortress_saved) {
            pt->fortress_saved = true;
            pt->fortress_splash = p->splash_radius > 0.0 ? p->splash_radius : 1.0;
            pt->fortress_proj = p->projectile_speed > 0.0 ? p->projectile_speed : SH_PROJECTILE_SPEED;
        }
        if (u->blocking_count > 0) {
            p->ranged = false;
            p->splash_radius = 0.0;
            p->projectile_speed = 0.0;
        } else {
            p->ranged = true;
            p->splash_radius = pt->fortress_splash;
            p->projectile_speed = pt->fortress_proj;
            p->ground_only = true;
            p->can_hit_fly = false;
        }
    }
    if (!pt) return;
    if (pt->prof_tag == 2) { /* phalanx */
        if (sk_act) {
            sh_kit_remove_buff_tag(b, slot, "trait:phalanxGuard");
        } else {
            ShKitBuffSpec sp = {0};
            sp.def_pct = 2.0;
            sp.res_flat = 20.0;
            sh_kit_add_buff(b, slot, slot, "trait:phalanxGuard", &sp);
        }
    } else if (pt->prof_tag == 3) { /* librator */
        if (sk_act) {
            sh_kit_remove_buff_tag(b, slot, "trait:libratorBlock");
        } else {
            ShKitBuffSpec sp = {0};
            sp.block_cnt = -99.0;
            sh_kit_add_buff(b, slot, slot, "trait:libratorBlock", &sp);
        }
    } else if (pt->prof_tag == 8) { /* bearer */
        if (sk_act) {
            ShKitBuffSpec sp = {0};
            sp.block_cnt = -99.0;
            sh_kit_add_buff(b, slot, slot, "trait:bearer", &sp);
        } else {
            sh_kit_remove_buff_tag(b, slot, "trait:bearer");
        }
    }
}

static void rt_tick_prof_traits(ShKitRuntime *rt, double dt) {
    if (!rt || !rt->battle) return;
    ShBattle *b = rt->battle;
    for (int32_t i = 0; i < SH_MAX_ALLIES; i++) {
        ShAllyKitData *ad = &rt->ally_data[i];
        if (!ad->in_use) continue;
        int32_t slot = ad->unit_slot;
        if (!valid_slot(b, slot)) continue;
        ShUnit *u = &b->units[slot];
        if (!u->alive || !u->deployed || u->hidden) continue;
        ShOpKitState *st = &rt->states[slot];
        ShProfTraitState *pt = rt_prof_state(rt, slot);
        if (!pt) continue;

        if (st->subprof == SH_SUBPROF_FORTRESS) {
            rt_sync_prof_buffs(rt, b, slot);
        } else if (st->subprof == SH_SUBPROF_MERCHANT) {
            pt->timer += dt;
            if (pt->timer >= 3.0 - 1e-9) {
                pt->timer -= 3.0;
                double cost = 3.0;
                bool waived = false;
                if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_MERCHANT_PAY)) {
                    ShHookCtx mc;
                    sh_hook_ctx_init(&mc);
                    mc.unit_slot = slot;
                    mc.target_slot = slot;
                    mc.amount = cost;
                    sh_hooks_emit(b->hooks, b, SH_HOOK_MERCHANT_PAY, &mc);
                    if (!u->alive || !u->deployed) continue;
                    if (mc.cancel || mc.prevented) waived = true;
                    else if (isfinite(mc.amount) && mc.amount >= 0.0) cost = mc.amount;
                }
                if (!waived && u->player_idx >= 0 && u->player_idx < b->player_count) {
                    if (b->players[u->player_idx].dp + 1e-9 >= cost) {
                        b->players[u->player_idx].dp -= cost;
                    } else {
                        sh_kit_retreat_self(rt, b, slot, false);
                    }
                }
            }
        } else if (st->subprof == SH_SUBPROF_BARD) {
            pt->timer += dt;
            if (pt->timer >= 1.0 - 1e-9) {
                pt->timer -= 1.0;
                double h_amt = sh_unit_stats_fast(b, u)->atk * SH_BARD_AURA_RATIO;
                if (h_amt > 0.0) {
                    int32_t allies[SH_MAX_ALLIES];
                    int32_t an = sh_kit_allies_in_range(b, slot, NULL, 0, true, false, allies, SH_MAX_ALLIES);
                    for (int32_t k = 0; k < an; k++) {
                        sh_kit_heal(b, slot, allies[k], h_amt, false, 0.0, true);
                    }
                    if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_BARD_REGEN)) {
                        ShHookCtx bc;
                        sh_hook_ctx_init(&bc);
                        bc.source_slot = slot;
                        bc.unit_slot = slot;
                        bc.amount = h_amt;
                        sh_hooks_emit(b->hooks, b, SH_HOOK_BARD_REGEN, &bc);
                    }
                }
            }
        } else if (st->subprof == SH_SUBPROF_DOLLKEEPER && pt->doll_inited) {
            if (sh_doll_tick(&pt->doll, b, u, dt)) {
                if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_DOLL_SWAP)) {
                    ShHookCtx dc;
                    sh_hook_ctx_init(&dc);
                    dc.unit_slot = slot;
                    dc.target_slot = slot;
                    dc.value = 0.0;
                    sh_hooks_emit(b->hooks, b, SH_HOOK_DOLL_SWAP, &dc);
                }
            }
        }

        if (pt->prof_tag == 1) { /* geek: 3% maxHP/s non-lethal HP drain */
            pt->timer += dt;
            if (pt->timer >= 1.0 - 1e-9) {
                pt->timer -= 1.0;
                double loss = sh_unit_stats_fast(b, u)->max_hp * 0.03;
                if (u->hp - loss < 1.0) u->hp = u->hp < 1.0 ? u->hp : 1.0;
                else u->hp -= loss;
            }
        }
    }
}

static void rt_on_fatal(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShKitRuntime *rt = (ShKitRuntime *)user_ctx;
    if (!rt || !b || !ctx || ctx->prevented) return;
    int32_t slot = ctx->target_slot >= 0 ? ctx->target_slot : ctx->unit_slot;
    if (!valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (u->side != SH_SIDE_ALLY || !u->alive || !u->deployed) return;
    if (rt->states[slot].subprof != SH_SUBPROF_DOLLKEEPER) return;
    ShProfTraitState *pt = rt_prof_state(rt, slot);
    if (!pt) return;
    if (!pt->doll_inited) {
        sh_doll_init(&pt->doll, SH_DOLL_SWAP_DEFAULT, 1.0, false);
        pt->doll_inited = true;
    }
    if (sh_doll_on_fatal(&pt->doll, b, u)) {
        sh_kit_force_end_skill(rt, slot, SH_SK_END_SUBSTITUTE);
        ctx->prevented = true;
        if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_DOLL_SWAP)) {
            ShHookCtx dc;
            sh_hook_ctx_init(&dc);
            dc.unit_slot = slot;
            dc.target_slot = slot;
            dc.value = 1.0;
            sh_hooks_emit(b->hooks, b, SH_HOOK_DOLL_SWAP, &dc);
        }
    }
}

static void rt_on_tick(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    (void)b;
    ShKitRuntime *rt = (ShKitRuntime *)user_ctx;
    if (!rt || !rt->battle) return;
    double dt = (ctx && ctx->dt > 0.0) ? ctx->dt : rt->battle->dt;
    if (!(dt > 0.0)) dt = SH_TICK;

    rt_tick_skills(rt, dt);
    rt_tick_prof_traits(rt, dt);
    rt_tick_auras(rt, dt);
    rt_tick_zones(rt, dt);
    rt_tick_trait_mods(rt, dt);
    rt_tick_fears(rt, dt);
    rt_tick_decks(rt, dt);
}

static void emit_skill_hook(ShKitRuntime *rt, ShHookEvent ev, int32_t unit_slot);
static bool has_trigger_enemy_or_ally(const ShBattle *b, ShUnit *u, const ShSkillRuntime *sk,
                                      bool *out_has_target, bool *out_ally_low);

static void rt_on_deploy(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShKitRuntime *rt = (ShKitRuntime *)user_ctx;
    if (!rt || !b || !ctx) return;
    int32_t slot = ctx->unit_slot;
    if (valid_slot(b, slot)) {
        ShOpKitState *st = &rt->states[slot];
        ShUnit *u = &b->units[slot];
        st->unit_id = u->id;
        st->deploy_seq = u->deploy_seq;
        ShAllyKitData *ad = sh_kit_ally_data(rt, slot);
        if (ad) {
            bool was_up = ad->was_alive;
            ad->was_alive = true;
            ad->last_stat_attacks = u->stat_attacks;
            ad->last_stat_kills = u->stat_kills;
            if (ad->has_skill_rt) {
                ShSkillRuntime *sk = &ad->skill_rt;
                if (sk->kind == SH_SK_PASSIVE) {
                    sh_skill_rt_reset(sk, b, u, -1.0);
                } else if (!ctx->initial && !was_up) {
                    ad->overdrive_fired = false;
                    st->flags &= ~SH_KIT_ST_FLAG_OVERDRIVE;
                    sh_skill_rt_reset(sk, b, u, -1.0);
                } else if (ctx->initial && sk->manual && b->cfg.start_op_cooldown > 0.0) {
                    double ready = b->time + b->cfg.start_op_cooldown;
                    if (ready > sk->op_ready_at) sk->op_ready_at = ready;
                }
            }
        }
        for (int32_t i = 0; i < rt->deck_count; i++) {
            if (rt->decks[i].active && rt->decks[i].owner_slot == slot) {
                sh_kit_summon_deck_gain(rt, i, rt->decks[i].charge);
            }
        }
        ShProfTraitState *pt = rt_prof_state(rt, slot);
        if (pt) {
            pt->timer = 0.0;
            if (st->subprof == SH_SUBPROF_DOLLKEEPER) {
                sh_doll_init(&pt->doll, SH_DOLL_SWAP_DEFAULT, 1.0, false);
                pt->doll_inited = true;
            }
            if (pt->prof_tag == 6) { /* stalker: 50% dodge */
                ShBuff sb;
                memset(&sb, 0, sizeof(sb));
                sb.key_hash = sh_key_hash("trait:stalker");
                sb.source_uid = slot;
                sb.duration = INFINITY;
                sb.stacks = 1;
                sb.max_stacks = 1;
                sb.refresh = SH_REFRESH_KEEP;
                sb.persist = true;
                sb.add_mask = (1u << SH_ADD_DODGE_PHYS) | (1u << SH_ADD_DODGE_ARTS);
                sb.add_vals[SH_ADD_DODGE_PHYS] = 0.5;
                sb.add_vals[SH_ADD_DODGE_ARTS] = 0.5;
                sh_unit_add_buff(b, u, &sb);
            }
        }
        rt_sync_prof_buffs(rt, b, slot);
    }
    sh_kit_sync_auras(rt);
    rt_tick_trait_mods(rt, 0.0);
}

static void rt_on_before_attack(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShKitRuntime *rt = (ShKitRuntime *)user_ctx;
    if (!rt || !b || !ctx || ctx->cancel || ctx->prevented) return;
    int32_t slot = ctx->source_slot >= 0 ? ctx->source_slot : ctx->unit_slot;
    if (!valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (u->side != SH_SIDE_ALLY || !u->alive || !u->deployed) return;
    ShAllyKitData *ad = sh_kit_ally_data(rt, slot);
    if (!ad || !ad->has_skill_rt) return;
    ShSkillRuntime *sk = &ad->skill_rt;
    ShOpKitState *st = &rt->states[slot];

    /* 1. onAboutToAttack cast for ready non-passive skills */
    if (!sk->active && sk->kind != SH_SK_PASSIVE && !sk->pending_attack &&
        sk->charges >= 1 && sk->trigger != SH_TRIG_NEVER &&
        sk->trigger != SH_TRIG_MANUAL && sk->trigger != SH_TRIG_TAKE_DAMAGE) {
        bool has_tgt = true;
        bool ally_low = false;
        if (sk->trigger == SH_TRIG_ALLY_LOW_HP) {
            has_tgt = false;
            has_trigger_enemy_or_ally(b, u, sk, &has_tgt, &ally_low);
        }
        if (sh_skill_rt_can_cast(sk, b, u, has_tgt, ally_low)) {
            ad->overdrive_fired = false;
            st->flags &= ~SH_KIT_ST_FLAG_OVERDRIVE;
            if (sh_skill_rt_cast(sk, b, u)) {
                emit_skill_hook(rt, SH_HOOK_SKILL_START, slot);
                if (!sk->active && sk->kind == SH_SK_INSTANT && !sk->pending_attack) {
                    emit_skill_hook(rt, SH_HOOK_SKILL_END, slot);
                }
            }
        }
    }

    /* 2. Pending instant attack override replaces normal attack */
    if (sk->active && sk->kind == SH_SK_INSTANT && sk->pending_attack && sk->on_attack) {
        sh_skill_rt_on_attack(sk, b, u);
        if (!sk->active) {
            ad->overdrive_fired = false;
            st->flags &= ~SH_KIT_ST_FLAG_OVERDRIVE;
            emit_skill_hook(rt, SH_HOOK_SKILL_END, slot);
        }
        u->last_attack_at = b->time;
        u->stat_attacks++;
        ad->last_stat_attacks = u->stat_attacks;
        if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_ATTACK)) {
            ShHookCtx ac;
            sh_hook_ctx_init(&ac);
            ac.source_slot = slot;
            ac.unit_slot = slot;
            ac.target_slot = ctx->target_slot;
            sh_hooks_emit(b->hooks, b, SH_HOOK_ATTACK, &ac);
        }
        ctx->visual_attack = true;
        ctx->cancel = true;
    }
}

static void rt_on_attack(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShKitRuntime *rt = (ShKitRuntime *)user_ctx;
    if (!rt || !b || !ctx) return;
    int32_t slot = ctx->source_slot >= 0 ? ctx->source_slot : ctx->unit_slot;
    if (!valid_slot(b, slot)) return;
    ShUnit *u = &b->units[slot];
    if (u->side != SH_SIDE_ALLY) return;
    ShAllyKitData *ad = sh_kit_ally_data(rt, slot);
    if (!ad || !ad->has_skill_rt) return;
    if (u->stat_attacks <= ad->last_stat_attacks) return;

    ShSkillRuntime *sk = &ad->skill_rt;
    ShOpKitState *st = &rt->states[slot];
    int32_t delta = u->stat_attacks - ad->last_stat_attacks;
    ad->last_stat_attacks = u->stat_attacks;
    bool was_active = sk->active;
    for (int32_t a = 0; a < delta; a++) {
        int32_t ammo_before = (sk->active && sk->kind == SH_SK_AMMO) ? sk->ammo_left : -1;
        sh_skill_rt_on_attack(sk, b, u);
        if (ammo_before > 0 && sk->ammo_left < ammo_before) {
            emit_skill_hook(rt, SH_HOOK_AMMO_USED, slot);
        }
    }
    if (was_active && !sk->active) {
        ad->overdrive_fired = false;
        st->flags &= ~SH_KIT_ST_FLAG_OVERDRIVE;
        emit_skill_hook(rt, SH_HOOK_SKILL_END, slot);
    }
}

static void rt_on_death(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShKitRuntime *rt = (ShKitRuntime *)user_ctx;
    if (!rt || !b || !ctx) return;
    int32_t slot = ctx->unit_slot;
    if (valid_slot(b, slot)) {
        ShOpKitState *st = &rt->states[slot];
        ShAllyKitData *ad = sh_kit_ally_data(rt, slot);
        if (ad) {
            ad->was_alive = false;
            if (ad->has_skill_rt && ad->skill_rt.active) {
                sh_skill_rt_end(&ad->skill_rt, b, &b->units[slot], SH_SK_END_DEATH);
                ad->overdrive_fired = false;
                st->flags &= ~SH_KIT_ST_FLAG_OVERDRIVE;
            }
        }
        /* Clear owner's summon deck standing pieces on owner death */
        for (int32_t i = 0; i < rt->deck_count; i++) {
            if (rt->decks[i].active && rt->decks[i].owner_slot == slot) {
                sh_kit_despawn_tokens(rt, slot, SH_TOK_NONE);
            }
        }
    }
    sh_kit_sync_auras(rt);
}

static void rt_on_skill_event(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShKitRuntime *rt = (ShKitRuntime *)user_ctx;
    if (!rt) return;
    if (b && ctx && valid_slot(b, ctx->unit_slot)) {
        rt_sync_prof_buffs(rt, b, ctx->unit_slot);
    }
    sh_kit_sync_auras(rt);
}

static void rt_on_dmg_calc(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShKitRuntime *rt = (ShKitRuntime *)user_ctx;
    if (!rt || !b || !ctx) return;
    if (!valid_slot(b, ctx->source_slot) || !valid_slot(b, ctx->target_slot)) return;
    ShUnit *src = &b->units[ctx->source_slot];
    ShUnit *dst = &b->units[ctx->target_slot];
    if (!dst->alive || dst->side != SH_SIDE_ENEMY) return;

    for (int32_t i = 0; i < rt->trait_mod_count; i++) {
        ShTraitModInst *tm = &rt->trait_mods[i];
        if (!tm->active || tm->unit_slot != ctx->source_slot) continue;
        if (tm->spec.kind == SH_TRAIT_MOD_LORD_ARTS_RIDER && tm->spec.value > 0.0 && !tm->in_rider) {
            tm->in_rider = true;
            const ShUnitStats *ss = sh_unit_stats_fast(b, src);
            double amt = ss->atk * tm->spec.value;
            if (amt > 0.0 && dst->alive) {
                sh_deal_damage(b, ctx->source_slot, ctx->target_slot, amt,
                               SH_DMG_ARTS, 1.0, 0.0, 0.0, 0.0, 0.0, true);
            }
            tm->in_rider = false;
        }
    }
}

static void rt_on_hit(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShKitRuntime *rt = (ShKitRuntime *)user_ctx;
    if (!rt || !b || !ctx) return;
    if (!valid_slot(b, ctx->source_slot) || !valid_slot(b, ctx->target_slot)) return;
    ShUnit *dst = &b->units[ctx->target_slot];
    if (!dst->alive || dst->side != SH_SIDE_ENEMY) return;
    const ShUnitStats *ds = sh_unit_stats_fast(b, dst);

    for (int32_t i = 0; i < rt->trait_mod_count; i++) {
        ShTraitModInst *tm = &rt->trait_mods[i];
        if (!tm->active || tm->unit_slot != ctx->source_slot) continue;
        if (tm->spec.kind == SH_TRAIT_MOD_BURST_DMG_UP && tm->spec.value > 1.0) {
            if (ds->flags & SH_FLAG_BURST_LOCK) {
                ctx->mul *= tm->spec.value;
            }
        }
    }
}

static void rt_on_damaged(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShKitRuntime *rt = (ShKitRuntime *)user_ctx;
    if (!rt || !b || !ctx) return;
    if (!valid_slot(b, ctx->source_slot) || !valid_slot(b, ctx->target_slot)) return;
    ShUnit *src = &b->units[ctx->source_slot];
    ShUnit *dst = &b->units[ctx->target_slot];

    /* Trigger on-hit skill SP for attacked ally if managed by ShSkillRuntime */
    if (dst->side == SH_SIDE_ALLY) {
        ShAllyKitData *dad = sh_kit_ally_data(rt, ctx->target_slot);
        if (dad && dad->has_skill_rt && ctx->amount > 0.0) {
            sh_skill_rt_on_hit_taken(&dad->skill_rt, b, dst);
        }
    }

    /* Forward hit dealt to source skill runtime */
    ShAllyKitData *sad = sh_kit_ally_data(rt, ctx->source_slot);
    if (sad && sad->has_skill_rt && ctx->amount > 0.0) {
        sh_skill_rt_on_hit_dealt(&sad->skill_rt, b, src, ctx->target_slot, ctx->amount);
    }

    if (dst->side != SH_SIDE_ENEMY) return;

    /* Subprofession on-hit traits (slower 0.8s sluggish, incantationmedic 50% dmg heal) */
    if (src->side == SH_SIDE_ALLY && src->alive && ctx->amount > 0.0) {
        ShProfTraitState *spt = rt_prof_state(rt, ctx->source_slot);
        if (spt) {
            if (spt->prof_tag == 4 && dst->alive) { /* slower */
                sh_unit_apply_status(b, dst, SH_STATUS_SLUGGISH, 0.8, 0.0, ctx->source_slot);
            } else if (spt->prof_tag == 5) { /* incantationmedic */
                int32_t allies[SH_MAX_ALLIES];
                int32_t an = sh_kit_allies_in_range(b, ctx->source_slot, NULL, 0, true, false, allies, SH_MAX_ALLIES);
                int32_t best = -1;
                double best_ratio = 2.0;
                for (int32_t k = 0; k < an; k++) {
                    ShUnit *au = &b->units[allies[k]];
                    const ShUnitStats *aus = sh_unit_stats_fast(b, au);
                    if ((aus->flags & SH_FLAG_HEAL_FREE) || ((aus->flags & SH_FLAG_NO_HEAL) && allies[k] != ctx->source_slot)) continue;
                    if (au->hp >= aus->max_hp - 1e-9) continue;
                    double r = aus->max_hp > 0.0 ? (au->hp / aus->max_hp) : 1.0;
                    if (r < best_ratio) { best_ratio = r; best = allies[k]; }
                }
                if (best >= 0) {
                    sh_kit_heal(b, ctx->source_slot, best, ctx->amount * 0.5, false, 0.0, false);
                }
            }
        }
    }

    for (int32_t i = 0; i < rt->trait_mod_count; i++) {
        ShTraitModInst *tm = &rt->trait_mods[i];
        if (!tm->active || tm->unit_slot != ctx->source_slot || tm->in_rider) continue;
        const ShUnitStats *ss = sh_unit_stats_fast(b, src);

        switch (tm->spec.kind) {
            case SH_TRAIT_MOD_MULTI_SHOT: {
                int32_t extra = tm->spec.count;
                double sc = tm->spec.value > 0.0 ? tm->spec.value : 1.0;
                if (extra > 0 && dst->alive) {
                    tm->in_rider = true;
                    for (int32_t k = 0; k < extra && dst->alive; k++) {
                        sh_deal_damage(b, ctx->source_slot, ctx->target_slot,
                                       ss->atk * sc, ctx->dmg_type, 1.0,
                                       0.0, 0.0, 0.0, 0.0, true);
                    }
                    tm->in_rider = false;
                }
                break;
            }
            case SH_TRAIT_MOD_SPLASH: {
                double rad = tm->spec.secondary > 0.0 ? tm->spec.secondary : 1.0;
                double sc = tm->spec.value > 0.0 ? tm->spec.value : 0.5;
                tm->in_rider = true;
                int32_t foes[SH_MAX_ENEMIES];
                int32_t fn = sh_kit_enemies_in_radius(b, ctx->source_slot, dst->x, dst->y, rad,
                                                      tm->spec.flag_a, !tm->spec.flag_a, false,
                                                      foes, SH_MAX_ENEMIES);
                for (int32_t k = 0; k < fn; k++) {
                    if (foes[k] == ctx->target_slot) continue;
                    sh_deal_damage(b, ctx->source_slot, foes[k], ss->atk * sc,
                                   tm->spec.dmg_type, 1.0, 0.0, 0.0, 0.0, 0.0, true);
                }
                tm->in_rider = false;
                break;
            }
            case SH_TRAIT_MOD_REBOUND: {
                int32_t max_t = tm->spec.count > 1 ? tm->spec.count : 3;
                double bmul = tm->spec.secondary > 0.0 ? tm->spec.secondary : 0.85;
                double rad = tm->spec.value > 0.0 ? tm->spec.value : SH_CHAIN_RADIUS;
                double s_dur = tm->spec.tertiary;
                tm->in_rider = true;
                ShChainConfig ccfg;
                memset(&ccfg, 0, sizeof(ccfg));
                ccfg.max_targets = max_t;
                ccfg.bounce_mul = bmul;
                ccfg.radius = rad;
                ccfg.sluggish_dur = s_dur;
                ccfg.can_hit_fly = true;
                /* Bounce from primary target to remaining targets */
                int32_t hit_slots[16];
                int32_t hit_n = 0;
                sh_prof_chain_attack(b, ctx->source_slot, ctx->target_slot,
                                     ss->atk * bmul, tm->spec.dmg_type, &ccfg,
                                     hit_slots, &hit_n);
                tm->in_rider = false;
                break;
            }
            case SH_TRAIT_MOD_HEAL_ON_HIT: {
                double amt = tm->spec.tertiary > 0.0 ? tm->spec.tertiary
                           : (ctx->amount * (tm->spec.value > 0.0 ? tm->spec.value : 0.5));
                if (amt > 0.0) {
                    if (tm->spec.flag_a) {
                        sh_heal_unit(b, ctx->source_slot, ctx->source_slot, amt, true);
                    } else {
                        sh_kit_heal_lowest(b, ctx->source_slot, 0.0, true, 1, amt,
                                           false, 0.0, false, 1.0, NULL, NULL);
                    }
                }
                break;
            }
            case SH_TRAIT_MOD_TRUE_DMG_ON_BLOCK: {
                if (dst->alive && dst->blocked_by == ctx->source_slot && tm->spec.value > 0.0) {
                    tm->in_rider = true;
                    sh_deal_damage(b, ctx->source_slot, ctx->target_slot,
                                   ss->atk * tm->spec.value, SH_DMG_TRUE, 1.0,
                                   0.0, 0.0, 0.0, 0.0, true);
                    tm->in_rider = false;
                }
                break;
            }
            default:
                break;
        }
    }
}

static void rt_on_heal(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShKitRuntime *rt = (ShKitRuntime *)user_ctx;
    if (!rt || !b || !ctx) return;
    if (!valid_slot(b, ctx->source_slot) || !valid_slot(b, ctx->target_slot)) return;
    ShUnit *dst = &b->units[ctx->target_slot];
    if (!dst->alive || dst->side != SH_SIDE_ALLY) return;
    const ShUnitStats *ds = sh_unit_stats_fast(b, dst);
    double ratio = ds->max_hp > 0.0 ? (dst->hp / ds->max_hp) : 1.0;

    for (int32_t i = 0; i < rt->trait_mod_count; i++) {
        ShTraitModInst *tm = &rt->trait_mods[i];
        if (!tm->active || tm->unit_slot != ctx->source_slot) continue;
        if (tm->spec.kind == SH_TRAIT_MOD_LOW_HP_HEAL_UP && tm->spec.value > 1.0 && tm->spec.secondary > 0.0) {
            bool low = tm->spec.flag_a ? (ratio <= tm->spec.secondary + 1e-9) : (ratio < tm->spec.secondary);
            if (low) ctx->amount *= tm->spec.value;
        }
    }
}

static void rt_on_kill(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShKitRuntime *rt = (ShKitRuntime *)user_ctx;
    if (!rt || !b || !ctx) return;
    int32_t killer = ctx->source_slot >= 0 ? ctx->source_slot : ctx->credit_slot;
    if (!valid_slot(b, killer)) return;

    if (valid_slot(b, ctx->target_slot) && b->units[ctx->target_slot].side == SH_SIDE_ENEMY) {
        ShProfTraitState *kpt = rt_prof_state(rt, killer);
        if (kpt && kpt->prof_tag == 7) { /* charger: +1 DP on kill */
            sh_kit_add_dp(b, killer, 1.0);
        }
    }

    for (int32_t i = 0; i < rt->trait_mod_count; i++) {
        ShTraitModInst *tm = &rt->trait_mods[i];
        if (!tm->active || tm->unit_slot != killer) continue;
        if (tm->spec.kind == SH_TRAIT_MOD_DP_ON_KILL && tm->spec.value > 0.0) {
            sh_kit_add_dp(b, killer, tm->spec.value);
        }
    }
}

bool sh_kit_runtime_install(ShKitRuntime *rt, ShBattle *b, ShHookBus *bus,
                            const ShOpKitRegistry *opt_registry) {
    if (!rt || !b || !bus) return false;
    if (rt->installed) sh_kit_runtime_uninstall(rt);

    rt->battle = b;
    rt->bus = bus;
    rt->registry = opt_registry ? opt_registry : sh_opkit_registry_default();
    rt->installed = true;

    rt_fire_reset_cbs(b, rt);
    rt_bind_battle(b, rt);
    sh_tokens_install(&rt->tokens, b, bus);

    rt->h_battle_start = sh_hooks_on(bus, SH_HOOK_BATTLE_START, rt_on_battle_start, rt, 0, -1, false);
    rt->h_tick         = sh_hooks_on(bus, SH_HOOK_TICK,         rt_on_tick,         rt, 0, -1, false);
    rt->h_deploy       = sh_hooks_on(bus, SH_HOOK_DEPLOY,       rt_on_deploy,       rt, 0, -1, false);
    rt->h_death        = sh_hooks_on(bus, SH_HOOK_DEATH,        rt_on_death,        rt, 0, -1, false);
    rt->h_dmg_calc     = sh_hooks_on(bus, SH_HOOK_DAMAGE_CALCULATE, rt_on_dmg_calc, rt, 0, -1, false);
    rt->h_hit          = sh_hooks_on(bus, SH_HOOK_HIT,          rt_on_hit,          rt, 0, -1, false);
    rt->h_damaged      = sh_hooks_on(bus, SH_HOOK_DAMAGED,      rt_on_damaged,      rt, 0, -1, false);
    rt->h_heal         = sh_hooks_on(bus, SH_HOOK_HEAL,         rt_on_heal,         rt, 0, -1, false);
    rt->h_kill         = sh_hooks_on(bus, SH_HOOK_KILL,         rt_on_kill,         rt, 0, -1, false);
    rt->h_skill_start  = sh_hooks_on(bus, SH_HOOK_SKILL_START,  rt_on_skill_event,  rt, 0, -1, false);
    rt->h_skill_end    = sh_hooks_on(bus, SH_HOOK_SKILL_END,    rt_on_skill_event,  rt, 0, -1, false);
    ShRtBinding *bnd = rt_find_binding(rt);
    if (bnd) {
        bnd->h_before_attack = sh_hooks_on(bus, SH_HOOK_BEFORE_ATTACK, rt_on_before_attack, rt, -100, -1, false);
        bnd->h_attack        = sh_hooks_on(bus, SH_HOOK_ATTACK,        rt_on_attack,        rt, -100, -1, false);
        bnd->h_fatal         = sh_hooks_on(bus, SH_HOOK_FATAL,         rt_on_fatal,         rt, -100, -1, false);
    }
    return true;
}

void sh_kit_runtime_uninstall(ShKitRuntime *rt) {
    if (!rt) return;
    if (rt->installed && rt->bus) {
        ShRtBinding *bnd = rt_find_binding(rt);
        if (bnd) {
            if (bnd->h_before_attack) sh_hooks_off(rt->bus, bnd->h_before_attack);
            if (bnd->h_attack)        sh_hooks_off(rt->bus, bnd->h_attack);
            if (bnd->h_fatal)         sh_hooks_off(rt->bus, bnd->h_fatal);
            bnd->h_before_attack = 0u;
            bnd->h_attack = 0u;
            bnd->h_fatal = 0u;
        }
        if (rt->h_battle_start) sh_hooks_off(rt->bus, rt->h_battle_start);
        if (rt->h_tick)         sh_hooks_off(rt->bus, rt->h_tick);
        if (rt->h_deploy)       sh_hooks_off(rt->bus, rt->h_deploy);
        if (rt->h_death)        sh_hooks_off(rt->bus, rt->h_death);
        if (rt->h_dmg_calc)     sh_hooks_off(rt->bus, rt->h_dmg_calc);
        if (rt->h_hit)          sh_hooks_off(rt->bus, rt->h_hit);
        if (rt->h_damaged)      sh_hooks_off(rt->bus, rt->h_damaged);
        if (rt->h_heal)         sh_hooks_off(rt->bus, rt->h_heal);
        if (rt->h_kill)         sh_hooks_off(rt->bus, rt->h_kill);
        if (rt->h_skill_start)  sh_hooks_off(rt->bus, rt->h_skill_start);
        if (rt->h_skill_end)    sh_hooks_off(rt->bus, rt->h_skill_end);

        for (int32_t i = 0; i < SH_MAX_ALLIES; i++) {
            ShAllyKitData *ad = &rt->ally_data[i];
            if (!ad->in_use) continue;
            if (ad->has_generic_kit) sh_generic_kit_uninstall(&ad->generic_kit);
            for (int32_t h = 0; h < ad->hook_count; h++) {
                if (ad->hook_handles[h]) sh_hooks_off(rt->bus, ad->hook_handles[h]);
            }
            ad->hook_count = 0;
        }
    }
    const ShBattle *prev_b = rt->battle;
    sh_tokens_uninstall(&rt->tokens);
    rt_unbind(rt);
    rt_fire_reset_cbs(prev_b, rt);
    rt->installed = false;
    rt->battle = NULL;
    rt->bus = NULL;
    rt->h_battle_start = rt->h_tick = rt->h_deploy = rt->h_death = 0u;
    rt->h_dmg_calc = rt->h_hit = rt->h_damaged = rt->h_heal = rt->h_kill = 0u;
    rt->h_skill_start = rt->h_skill_end = 0u;
}

ShOpKitState *sh_kit_state(ShKitRuntime *rt, int32_t unit_slot) {
    if (!rt || unit_slot < 0 || unit_slot >= SH_MAX_UNITS) return NULL;
    ShOpKitState *st = &rt->states[unit_slot];
    if (!st->active) {
        st->active = true;
        st->unit_slot = unit_slot;
        if (rt->battle && unit_slot < rt->battle->unit_count) {
            st->unit_id = rt->battle->units[unit_slot].id;
            st->deploy_seq = rt->battle->units[unit_slot].deploy_seq;
        }
    }
    return st;
}

ShOpKitState *sh_kit_state_unit(const ShUnit *u) {
    if (!u) return NULL;
    ShKitRuntime *rt = sh_kit_runtime_for_unit(u);
    if (!rt) return NULL;
    return sh_kit_state(rt, u->slot);
}

ShAllyKitData *sh_kit_ally_data(ShKitRuntime *rt, int32_t unit_slot) {
    if (!rt || unit_slot < 0 || unit_slot >= SH_MAX_UNITS) return NULL;
    int16_t idx = rt->states[unit_slot].ally_data_idx;
    if (idx < 0 || idx >= SH_MAX_ALLIES) return NULL;
    ShAllyKitData *ad = &rt->ally_data[idx];
    return (ad->in_use && ad->unit_slot == unit_slot) ? ad : NULL;
}

/* Blackboard lookup: exact -> attack@key -> skill@key -> suffix .key / ]key */
double sh_kit_bb_lookup(const ShBlackboard *bb, const char *key, double fallback) {
    if (!bb || !key || !key[0]) return fallback;
    double val = 0.0;
    if (sh_bb_get(bb, key, &val) && isfinite(val)) return val;

    char buf[96];
    size_t klen = strlen(key);
    if (klen + 8 < sizeof(buf)) {
        memcpy(buf, "attack@", 7);
        memcpy(buf + 7, key, klen + 1);
        if (sh_bb_get(bb, buf, &val) && isfinite(val)) return val;

        memcpy(buf, "skill@", 6);
        memcpy(buf + 6, key, klen + 1);
        if (sh_bb_get(bb, buf, &val) && isfinite(val)) return val;
    }

    for (int32_t i = 0; i < bb->count; i++) {
        const char *ek = bb->entries[i].key;
        if (!ek) continue;
        size_t elen = strlen(ek);
        if (elen > klen) {
            char sep = ek[elen - klen - 1];
            if ((sep == '.' || sep == ']') && strcmp(ek + (elen - klen), key) == 0) {
                double v = bb->entries[i].value;
                if (isfinite(v)) return v;
            }
        }
    }
    return fallback;
}

double sh_kit_bb(const ShUnit *u, const char *key, double fallback) {
    if (!u || !key || !key[0]) return fallback;
    ShKitRuntime *rt = sh_kit_runtime_for_unit(u);
    if (!rt) return fallback;
    ShAllyKitData *ad = sh_kit_ally_data(rt, u->slot);
    if (!ad) return fallback;

    double sentinel = NAN;
    double v = sh_kit_bb_lookup(&ad->skill_bb, key, sentinel);
    if (!isnan(v)) return v;
    v = sh_kit_bb_lookup(&ad->trait_bb, key, sentinel);
    if (!isnan(v)) return v;
    v = sh_kit_bb_lookup(&ad->module_bb, key, sentinel);
    if (!isnan(v)) return v;
    return fallback;
}

double sh_kit_talent_bb(const ShUnit *u, int32_t talent_idx, const char *key, double fallback) {
    if (!u || !key || talent_idx < 0 || talent_idx >= SH_OPKIT_MAX_TALENTS) return fallback;
    ShKitRuntime *rt = sh_kit_runtime_for_unit(u);
    if (!rt) return fallback;
    ShAllyKitData *ad = sh_kit_ally_data(rt, u->slot);
    if (!ad || talent_idx >= ad->talent_bb_count) return fallback;
    return sh_kit_bb_lookup(&ad->talent_bb[talent_idx], key, fallback);
}

double sh_kit_trait_bb(const ShUnit *u, const char *key, double fallback) {
    if (!u || !key) return fallback;
    ShKitRuntime *rt = sh_kit_runtime_for_unit(u);
    if (!rt) return fallback;
    ShAllyKitData *ad = sh_kit_ally_data(rt, u->slot);
    if (!ad) return fallback;
    return sh_kit_bb_lookup(&ad->trait_bb, key, fallback);
}

double sh_kit_module_bb(const ShUnit *u, const char *key, double fallback) {
    if (!u || !key) return fallback;
    ShKitRuntime *rt = sh_kit_runtime_for_unit(u);
    if (!rt) return fallback;
    ShAllyKitData *ad = sh_kit_ally_data(rt, u->slot);
    if (!ad) return fallback;
    return sh_kit_bb_lookup(&ad->module_bb, key, fallback);
}

bool sh_kit_set_loadout(ShKitRuntime *rt, int32_t unit_slot,
                        const char *char_id, const char *chess_id,
                        int32_t skill_idx, const char *skill_id,
                        const char *default_skill_id,
                        const char *module_id, int32_t module_stage,
                        int32_t potential, bool golden) {
    ShOpKitState *st = sh_kit_state(rt, unit_slot);
    if (!st) return false;
    copy_str(st->char_id, sizeof(st->char_id), char_id);
    copy_str(st->chess_id, sizeof(st->chess_id), chess_id);
    copy_str(st->skill_id, sizeof(st->skill_id), skill_id);
    copy_str(st->default_skill_id, sizeof(st->default_skill_id), default_skill_id);
    copy_str(st->module_id_buf, sizeof(st->module_id_buf), module_id);
    st->module_id = st->module_id_buf[0] ? st->module_id_buf : NULL;
    st->skill_idx = skill_idx;
    st->module_stage = module_stage;
    st->potential = potential;
    st->golden = golden;
    return true;
}

bool sh_kit_set_blackboards(ShKitRuntime *rt, int32_t unit_slot,
                            const ShBlackboard *skill_bb,
                            const ShBlackboard *trait_bb,
                            const ShBlackboard *module_bb,
                            const ShBlackboard *talent_bbs,
                            int32_t talent_count) {
    ShAllyKitData *ad = ensure_ally_data(rt, unit_slot);
    if (!ad) return false;
    if (skill_bb) ad->skill_bb = *skill_bb;
    else sh_bb_init(&ad->skill_bb);
    if (trait_bb) ad->trait_bb = *trait_bb;
    else sh_bb_init(&ad->trait_bb);
    if (module_bb) ad->module_bb = *module_bb;
    else sh_bb_init(&ad->module_bb);

    int32_t tc = (talent_bbs && talent_count > 0) ? talent_count : 0;
    if (tc > SH_OPKIT_MAX_TALENTS) tc = SH_OPKIT_MAX_TALENTS;
    ad->talent_bb_count = tc;
    for (int32_t i = 0; i < tc; i++) {
        ad->talent_bb[i] = talent_bbs[i];
    }
    return true;
}

bool sh_kit_on_default_skill(const ShUnit *u) {
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st) return true;
    if (!st->default_skill_id[0] || !st->skill_id[0]) return true;
    return strcmp(st->default_skill_id, st->skill_id) == 0;
}

bool sh_kit_is_selected_skill(const ShUnit *u, const char *skill_id) {
    if (!skill_id || !skill_id[0]) return false;
    ShOpKitState *st = sh_kit_state_unit(u);
    if (!st || !st->skill_id[0]) return false;
    return strcmp(st->skill_id, skill_id) == 0;
}

bool sh_kit_unit_up(const ShUnit *u) {
    return u != NULL && u->alive && u->deployed && !u->removed && !u->hidden;
}

bool sh_kit_is_elite_or_boss(const ShBattle *b, const ShUnit *e) {
    if (!e || e->side != SH_SIDE_ENEMY) return false;
    if (e->is_boss) return true;
    const ShUnitBase *ub = sh_unit_base_ro(b, e);
    return ub != NULL && (ub->rank == SH_RANK_ELITE || ub->rank == SH_RANK_BOSS);
}

int32_t sh_kit_cheb_dist(const ShUnit *a, const ShUnit *b) {
    if (!a || !b) return 9999;
    int32_t ar = a->side == SH_SIDE_ALLY ? a->tile_r : sh_js_round_i32(a->y);
    int32_t ac = a->side == SH_SIDE_ALLY ? a->tile_c : sh_js_round_i32(a->x);
    int32_t br = b->side == SH_SIDE_ALLY ? b->tile_r : sh_js_round_i32(b->y);
    int32_t bc = b->side == SH_SIDE_ALLY ? b->tile_c : sh_js_round_i32(b->x);
    if (b->hit_area.active) {
        int32_t keys[32];
        int32_t n = sh_body_keys(b, keys, 32);
        int32_t best = 9999;
        for (int32_t i = 0; i < n; i++) {
            int32_t r = keys[i] / SH_COLS;
            int32_t c = keys[i] % SH_COLS;
            int32_t dr = ar > r ? ar - r : r - ar;
            int32_t dc = ac > c ? ac - c : c - ac;
            int32_t d = dr > dc ? dr : dc;
            if (d < best) best = d;
        }
        if (n > 0) return best;
    }
    int32_t dr = ar > br ? ar - br : br - ar;
    int32_t dc = ac > bc ? ac - bc : bc - ac;
    return dr > dc ? dr : dc;
}

double sh_kit_euclid_dist(const ShUnit *a, const ShUnit *b) {
    if (!a || !b) return INFINITY;
    return sh_hypot_fast(a->x - b->x, a->y - b->y);
}

double sh_kit_bat_mod(double delta_sec, double base_bat, bool is_mul_short) {
    if (!isfinite(delta_sec) || delta_sec == 0.0) return 0.0;
    if (is_mul_short) {
        if (delta_sec > 0.0 && delta_sec < 1.0) return delta_sec - 1.0;
        return delta_sec < -0.9 ? -0.9 : delta_sec;
    }
    double b = (isfinite(base_bat) && base_bat > 1e-6) ? base_bat : 1.0;
    double v = delta_sec / b;
    return v < -0.9 ? -0.9 : v;
}

double sh_kit_resist_value(double one_minus_status_res) {
    if (!isfinite(one_minus_status_res) || one_minus_status_res >= 0.0) return 0.0;
    double r = -one_minus_status_res;
    return r > 0.95 ? 0.95 : r;
}

double sh_kit_elem_load(const ShUnit *u) {
    if (!u) return 0.0;
    double m = 0.0;
    for (int32_t i = 0; i < SH_ELEM_COUNT; i++) {
        if (u->elem[i] > m) m = u->elem[i];
    }
    return m;
}

int32_t sh_kit_highland_near(const ShBattle *b, const ShUnit *u) {
    if (!b || !u) return 0;
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g) return 0;
    static const int32_t d[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    int32_t n = 0;
    for (int32_t i = 0; i < 4; i++) {
        int32_t r = u->tile_r + d[i][0];
        int32_t c = u->tile_c + d[i][1];
        if (sh_grid_in_bounds(r, c) && g->tiles[r * SH_COLS + c].height == SH_HEIGHT_HIGH) {
            n++;
        }
    }
    return n;
}

int32_t sh_kit_front_ally(const ShBattle *b, const ShUnit *u) {
    if (!b || !u) return -1;
    int32_t rr = 0, rc = 0;
    sh_rotate_offset(0, 1, (ShDir)u->dir, &rr, &rc);
    int32_t r = u->tile_r + rr;
    int32_t c = u->tile_c + rc;
    if (!sh_grid_in_bounds(r, c)) return -1;
    int16_t slot = b->occ[r * SH_COLS + c];
    if (!valid_slot(b, slot) || slot == u->slot) return -1;
    const ShUnit *a = &b->units[slot];
    if (a->side == SH_SIDE_ALLY && sh_kit_unit_up(a)) return slot;
    return -1;
}

bool sh_kit_field_has_deep_water(const ShBattle *b) {
    if (!b) return false;
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g) return false;
    for (int32_t i = 0; i < SH_TILES; i++) {
        if (g->deep_water[i] || g->tiles[i].terrain == SH_TERRAIN_DEEPSEA) return true;
    }
    return false;
}

bool sh_kit_unit_lonely(const ShBattle *b, const ShUnit *u, bool include_diag) {
    if (!b || !u) return false;
    for (int32_t dr = -1; dr <= 1; dr++) {
        for (int32_t dc = -1; dc <= 1; dc++) {
            if ((dr == 0 && dc == 0) || (!include_diag && dr != 0 && dc != 0)) continue;
            int32_t r = u->tile_r + dr;
            int32_t c = u->tile_c + dc;
            if (!sh_grid_in_bounds(r, c)) continue;
            int16_t slot = b->occ[r * SH_COLS + c];
            if (!valid_slot(b, slot) || slot == u->slot) continue;
            const ShUnit *o = &b->units[slot];
            if (o->side == SH_SIDE_ALLY && o->kind != SH_KIND_DEVICE && sh_kit_unit_up(o)) {
                return false;
            }
        }
    }
    return true;
}

bool sh_kit_is_leader(const ShBattle *b, const ShKitRuntime *rt, const ShUnit *u, uint32_t tag_flag) {
    if (!b || !rt || !u || !sh_kit_unit_up(u)) return false;
    int32_t best_id = INT32_MAX;
    int32_t best_slot = -1;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t slot = b->ally_slots[i];
        const ShUnit *a = &b->units[slot];
        if (!sh_kit_unit_up(a) || a->player_idx != u->player_idx) continue;
        if ((rt->states[slot].flags & tag_flag) == 0u) continue;
        if (a->id < best_id) {
            best_id = a->id;
            best_slot = slot;
        }
    }
    return best_slot == u->slot;
}

bool sh_kit_once(ShKitRuntime *rt, const char *key) {
    if (!rt || !key || !key[0]) return false;
    uint32_t h = sh_key_hash(key);
    for (int32_t i = 0; i < rt->once_count; i++) {
        if (rt->once_keys[i] == h) return false;
    }
    if (rt->once_count < SH_OPKIT_MAX_ONCE_KEYS) {
        rt->once_keys[rt->once_count++] = h;
    }
    return true;
}

double sh_kit_bstate_get(const ShKitRuntime *rt, const char *key, double fallback) {
    if (!rt || !key || !key[0]) return fallback;
    uint32_t h = sh_key_hash(key);
    for (int32_t i = 0; i < rt->bstate_count; i++) {
        if (rt->bstate[i].key_hash == h) return rt->bstate[i].value;
    }
    return fallback;
}

void sh_kit_bstate_set(ShKitRuntime *rt, const char *key, double value) {
    if (!rt || !key || !key[0]) return;
    uint32_t h = sh_key_hash(key);
    for (int32_t i = 0; i < rt->bstate_count; i++) {
        if (rt->bstate[i].key_hash == h) {
            rt->bstate[i].value = value;
            return;
        }
    }
    if (rt->bstate_count < SH_OPKIT_MAX_BSTATE_KV) {
        rt->bstate[rt->bstate_count].key_hash = h;
        rt->bstate[rt->bstate_count].value = value;
        rt->bstate[rt->bstate_count].i_value = 0;
        rt->bstate_count++;
    }
}

bool sh_kit_has_abnormal(const ShBattle *b, const ShUnit *u) {
    if (!b || !u || !b->buff_pool) return false;
    for (int32_t i = 0; i < u->buff_count; i++) {
        const ShBuff *bf = &b->buff_pool[u->buff_ids[i]];
        if (bf->status != SH_STATUS_NONE && has_status_abnormal((ShStatusId)bf->status)) {
            return true;
        }
    }
    return false;
}

double sh_kit_funnel_step(ShKitRuntime *rt, ShBattle *b, int32_t unit_slot,
                          int32_t target_id, double init_scale, double delta_scale, double max_scale) {
    ShAllyKitData *ad = ensure_ally_data(rt, unit_slot);
    if (!ad || !b) return init_scale;
    double init = init_scale > 0.0 ? init_scale : SH_FUNNEL_INIT_DEFAULT;
    double delta = delta_scale > 0.0 ? delta_scale : SH_FUNNEL_DELTA_DEFAULT;
    double mx = max_scale > 0.0 ? max_scale : SH_FUNNEL_MAX_DEFAULT;

    for (int32_t i = 0; i < ad->funnel_count; i++) {
        if (ad->funnel_map[i].target_id == target_id) {
            if (fabs(ad->funnel_map[i].last_time - b->time) <= 1e-9) {
                return ad->funnel_map[i].scale;
            }
            double ns = ad->funnel_map[i].scale + delta;
            if (ns > mx) ns = mx;
            ad->funnel_map[i].scale = ns;
            ad->funnel_map[i].last_time = b->time;
            return ns;
        }
    }
    int32_t idx = ad->funnel_count < SH_OPKIT_MAX_FUNNEL_SLOTS ? ad->funnel_count++ : (SH_OPKIT_MAX_FUNNEL_SLOTS - 1);
    ad->funnel_map[idx].target_id = target_id;
    ad->funnel_map[idx].scale = init;
    ad->funnel_map[idx].last_time = b->time;
    return init;
}

void sh_kit_funnel_prune(ShKitRuntime *rt, int32_t unit_slot,
                         const int32_t *keep_target_ids, int32_t keep_count) {
    ShAllyKitData *ad = sh_kit_ally_data(rt, unit_slot);
    if (!ad) return;
    int32_t w = 0;
    for (int32_t i = 0; i < ad->funnel_count; i++) {
        bool keep = false;
        for (int32_t k = 0; k < keep_count; k++) {
            if (keep_target_ids && ad->funnel_map[i].target_id == keep_target_ids[k]) {
                keep = true;
                break;
            }
        }
        if (keep) ad->funnel_map[w++] = ad->funnel_map[i];
    }
    ad->funnel_count = w;
}

bool sh_kit_link_unit(ShOpKitState *st, int32_t linked_slot) {
    if (!st || linked_slot < 0) return false;
    for (int32_t i = 0; i < st->linked_count; i++) {
        if (st->linked_units[i] == linked_slot) return true;
    }
    if (st->linked_count >= SH_OPKIT_MAX_LINKED) return false;
    st->linked_units[st->linked_count++] = linked_slot;
    return true;
}

bool sh_kit_unlink_unit(ShOpKitState *st, int32_t linked_slot) {
    if (!st) return false;
    for (int32_t i = 0; i < st->linked_count; i++) {
        if (st->linked_units[i] == linked_slot) {
            for (int32_t j = i; j < st->linked_count - 1; j++) {
                st->linked_units[j] = st->linked_units[j + 1];
            }
            st->linked_count--;
            return true;
        }
    }
    return false;
}

int32_t sh_kit_prune_linked(const ShBattle *b, ShOpKitState *st) {
    if (!b || !st) return 0;
    int32_t w = 0;
    for (int32_t i = 0; i < st->linked_count; i++) {
        int32_t s = st->linked_units[i];
        if (valid_slot(b, s) && sh_kit_unit_up(&b->units[s])) {
            st->linked_units[w++] = s;
        }
    }
    st->linked_count = w;
    return w;
}

/* =========================================================================
 * Section B: Damage & Healing Primitives
 * ========================================================================= */

void sh_kit_dmg_opts_default(ShKitDmgOpts *opts, ShDmgType dmg_type, double atk_scale) {
    if (!opts) return;
    memset(opts, 0, sizeof(*opts));
    opts->dmg_type = dmg_type;
    opts->atk_scale = atk_scale > 0.0 ? atk_scale : 1.0;
    opts->mul = 1.0;
    opts->crit_mul = 1.0;
    opts->ignore_select = true;
    opts->emit_hooks = true;
    opts->elem_id = -1;
}

double sh_kit_deal_damage(ShBattle *b, int32_t src_slot, int32_t dst_slot,
                          const ShKitDmgOpts *opts) {
    if (!b || !opts || !valid_slot(b, dst_slot)) return 0.0;
    ShUnit *dst = &b->units[dst_slot];
    if (!dst->alive || !dst->deployed || dst->hidden) return 0.0;
    ShUnit *src = valid_slot(b, src_slot) ? &b->units[src_slot] : NULL;

    double amount = opts->flat_amount;
    if (!(amount > 0.0)) {
        if (!src) return 0.0;
        const ShUnitStats *ss = sh_unit_stats_fast(b, src);
        double scale = opts->atk_scale > 0.0 ? opts->atk_scale : 1.0;
        amount = ss->atk * scale * ss->atk_scale_mul;
    }
    if (!(amount > 0.0) || !isfinite(amount)) return 0.0;

    double mul = (opts->mul > 0.0 && isfinite(opts->mul)) ? opts->mul : 1.0;
    if (opts->crit_chance > 0.0 && opts->crit_mul > 1.0) {
        if (opts->crit_chance >= 1.0 || sh_rng_chance(&b->rng, opts->crit_chance)) {
            mul *= opts->crit_mul;
        }
    }

    double def_if = opts->def_ignore_flat;
    double def_ip = opts->def_ignore_pct;
    double res_if = opts->res_ignore_flat;
    double res_ip = opts->res_ignore_pct;
    ShDmgType dtype = opts->dmg_type;

    if (opts->emit_hooks && b->hooks) {
        ShHookCtx hc;
        sh_hook_ctx_init(&hc);
        hc.source_slot = src_slot;
        hc.target_slot = dst_slot;
        hc.credit_slot = src_slot;
        hc.amount = amount;
        hc.mul = mul;
        hc.dmg_type = dtype;
        hc.def_ign_flat = def_if;
        hc.def_ign_pct = def_ip;
        hc.res_ign_flat = res_if;
        hc.res_ign_pct = res_ip;

        if (sh_hooks_has(b->hooks, SH_HOOK_DAMAGE_CALCULATE)) {
            sh_hooks_emit(b->hooks, b, SH_HOOK_DAMAGE_CALCULATE, &hc);
            if (!dst->alive || hc.cancel || hc.prevented) return 0.0;
        }
        if (sh_hooks_has(b->hooks, SH_HOOK_HIT)) {
            sh_hooks_emit(b->hooks, b, SH_HOOK_HIT, &hc);
            if (!dst->alive || hc.cancel || hc.prevented) return 0.0;
        }
        amount = hc.amount;
        mul = hc.mul;
        dtype = hc.dmg_type;
        def_if = hc.def_ign_flat;
        def_ip = hc.def_ign_pct;
        res_if = hc.res_ign_flat;
        res_ip = hc.res_ign_pct;
    }

    bool was_alive = dst->alive;
    double dealt = 0.0;
    if (opts->lose_hp) {
        dealt = sh_deal_hp_lose(b, src_slot, dst_slot, amount * mul);
    } else if (opts->bypass_dodge) {
        (void)sh_unit_stats(b, dst);
        double saved_dp = dst->s.dodge_phys;
        double saved_da = dst->s.dodge_arts;
        dst->s.dodge_phys = 0.0;
        dst->s.dodge_arts = 0.0;
        dealt = sh_deal_damage(b, src_slot, dst_slot, amount, dtype, mul,
                               def_if, def_ip, res_if, res_ip, opts->ignore_select);
        if (!dst->dirty) {
            dst->s.dodge_phys = saved_dp;
            dst->s.dodge_arts = saved_da;
        }
    } else {
        dealt = sh_deal_damage(b, src_slot, dst_slot, amount, dtype, mul,
                               def_if, def_ip, res_if, res_ip, opts->ignore_select);
    }

    if (opts->emit_hooks && b->hooks && dealt > 0.0) {
        if (sh_hooks_has(b->hooks, SH_HOOK_DAMAGED)) {
            ShHookCtx dc;
            sh_hook_ctx_init(&dc);
            dc.source_slot = src_slot;
            dc.target_slot = dst_slot;
            dc.credit_slot = src_slot;
            dc.amount = dealt;
            dc.dmg_type = dtype;
            sh_hooks_emit(b->hooks, b, SH_HOOK_DAMAGED, &dc);
        }
    }
    (void)was_alive;

    if (opts->elem_id >= 0 && opts->elem_id < SH_ELEM_COUNT && dst->alive) {
        double e_amt = opts->elem_amount;
        if (dealt > 0.0 && opts->elem_ratio_of_dealt > 0.0) {
            e_amt += dealt * opts->elem_ratio_of_dealt;
        }
        if (e_amt > 0.0) {
            sh_kit_deal_elem(b, src_slot, dst_slot, (ShElemId)opts->elem_id, e_amt,
                             0.0, SH_DMG_ELEMENTAL, NULL);
        }
    }
    return dealt;
}

double sh_kit_deal_splash(ShBattle *b, int32_t src_slot,
                          double cx, double cy, double radius,
                          const ShKitDmgOpts *opts,
                          bool can_hit_fly, bool ground_only,
                          int32_t max_targets, int32_t *out_hits) {
    if (out_hits) *out_hits = 0;
    if (!b || !opts || !(radius >= 0.0)) return 0.0;
    int32_t targets[SH_MAX_ENEMIES];
    int32_t n = sh_kit_enemies_in_radius(b, src_slot, cx, cy, radius,
                                         can_hit_fly, ground_only, false,
                                         targets, SH_MAX_ENEMIES);
    if (n <= 0) return 0.0;
    sh_kit_sort_targets(b, src_slot, targets, n, SH_SORT_NEAREST_GOAL);
    int32_t limit = (max_targets > 0 && max_targets < n) ? max_targets : n;

    ShKitDmgOpts sp = *opts;
    sp.is_splash = true;
    double total = 0.0;
    int32_t hits = 0;
    for (int32_t i = 0; i < limit; i++) {
        if (!b->units[targets[i]].alive) continue;
        total += sh_kit_deal_damage(b, src_slot, targets[i], &sp);
        hits++;
    }
    if (out_hits) *out_hits = hits;
    return total;
}

double sh_kit_deal_in_range(ShBattle *b, int32_t src_slot,
                            const int32_t *rel_offsets_rc, int32_t rel_count,
                            const ShKitDmgOpts *opts,
                            bool can_hit_fly, bool ground_only,
                            int32_t max_targets, int32_t *out_hits) {
    if (out_hits) *out_hits = 0;
    if (!b || !opts || !valid_slot(b, src_slot)) return 0.0;
    int32_t targets[SH_MAX_ENEMIES];
    int32_t n = sh_kit_enemies_in_range(b, src_slot, rel_offsets_rc, rel_count,
                                        can_hit_fly, ground_only, false,
                                        targets, SH_MAX_ENEMIES);
    if (n <= 0) return 0.0;
    sh_kit_sort_targets(b, src_slot, targets, n, SH_SORT_NEAREST_GOAL);
    int32_t limit = (max_targets > 0 && max_targets < n) ? max_targets : n;

    double total = 0.0;
    int32_t hits = 0;
    for (int32_t i = 0; i < limit; i++) {
        if (!b->units[targets[i]].alive) continue;
        total += sh_kit_deal_damage(b, src_slot, targets[i], opts);
        hits++;
    }
    if (out_hits) *out_hits = hits;
    return total;
}

double sh_kit_deal_chain(ShBattle *b, int32_t src_slot, int32_t primary_dst_slot,
                         const ShKitDmgOpts *opts,
                         int32_t max_targets, double bounce_mul, double bounce_radius,
                         double sluggish_dur, bool can_hit_fly,
                         int32_t *out_hit_slots, int32_t *out_hit_count) {
    if (out_hit_count) *out_hit_count = 0;
    if (!b || !opts || !valid_slot(b, primary_dst_slot)) return 0.0;
    if (!b->units[primary_dst_slot].alive) return 0.0;

    int32_t limit = max_targets > 0 ? max_targets : 3;
    if (limit > 32) limit = 32;
    double decay = (bounce_mul > 0.0 && isfinite(bounce_mul)) ? bounce_mul : 0.85;
    double rad = (bounce_radius > 0.0 && isfinite(bounce_radius)) ? bounce_radius : SH_CHAIN_RADIUS;

    int32_t visited[32];
    int32_t vcount = 0;
    int32_t cur_slot = primary_dst_slot;
    double cur_mul = (opts->mul > 0.0 && isfinite(opts->mul)) ? opts->mul : 1.0;
    double total = 0.0;

    for (int32_t step = 0; step < limit && cur_slot >= 0; step++) {
        visited[vcount++] = cur_slot;
        if (out_hit_slots) out_hit_slots[step] = cur_slot;

        ShUnit *cur = &b->units[cur_slot];
        double cx = cur->x, cy = cur->y;

        ShKitDmgOpts hop = *opts;
        hop.mul = cur_mul;
        hop.is_chain = (step > 0);
        total += sh_kit_deal_damage(b, src_slot, cur_slot, &hop);

        if (sluggish_dur > 0.0 && cur->alive) {
            sh_unit_apply_status(b, cur, SH_STATUS_SLUGGISH, sluggish_dur, 0.0, src_slot);
        }

        cur_mul *= decay;
        if (step + 1 >= limit) break;

        /* Find nearest unvisited living targetable enemy within bounce radius */
        int32_t next_slot = -1;
        double best_d = INFINITY;
        int32_t best_id = INT32_MAX;
        const ShUnit *src = valid_slot(b, src_slot) ? &b->units[src_slot] : NULL;
        for (int32_t i = 0; i < b->enemy_count; i++) {
            int32_t eslot = b->enemy_slots[i];
            const ShUnit *e = &b->units[eslot];
            if (!sh_kit_can_target_enemy(b, src, e, can_hit_fly, false, false)) continue;
            bool seen = false;
            for (int32_t j = 0; j < vcount; j++) {
                if (visited[j] == eslot) { seen = true; break; }
            }
            if (seen) continue;
            double d = sh_body_dist(e, cx, cy);
            if (d > rad + 1e-9) continue;
            if (d < best_d - 1e-9 || (fabs(d - best_d) <= 1e-9 && e->id < best_id)) {
                best_d = d;
                best_id = e->id;
                next_slot = eslot;
            }
        }
        cur_slot = next_slot;
    }

    if (out_hit_count) *out_hit_count = vcount;
    return total;
}

double sh_kit_deal_elem(ShBattle *b, int32_t src_slot, int32_t dst_slot,
                        ShElemId elem, double amount,
                        double burst_bonus_atk_scale, ShDmgType burst_bonus_type,
                        bool *out_bursted) {
    if (out_bursted) *out_bursted = false;
    if (!b || !valid_slot(b, dst_slot) || !(amount > 0.0) || !isfinite(amount)) return 0.0;
    if ((int)elem < 0 || elem >= SH_ELEM_COUNT) return 0.0;

    ShUnit *dst = &b->units[dst_slot];
    if (!dst->alive || !dst->deployed || dst->hidden) return 0.0;

    double mul = 1.0;
    if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_ELEMENT_HIT)) {
        ShHookCtx eh;
        sh_hook_ctx_init(&eh);
        eh.source_slot = src_slot;
        eh.target_slot = dst_slot;
        eh.elem_id = elem;
        eh.amount = amount;
        eh.mul = 1.0;
        sh_hooks_emit(b->hooks, b, SH_HOOK_ELEMENT_HIT, &eh);
        if (eh.cancel || eh.prevented) return 0.0;
        amount = eh.amount;
        mul = eh.mul;
    }

    double eff = amount * mul;
    if (!(eff > 0.0) || !isfinite(eff)) return 0.0;

    bool had_burst = (sh_unit_stats_fast(b, dst)->flags & SH_FLAG_BURST_LOCK) != 0u;
    sh_apply_element(b, src_slot, dst_slot, elem, eff);

    bool now_burst = (!dst->alive) || ((sh_unit_stats(b, dst)->flags & SH_FLAG_BURST_LOCK) != 0u);
    bool bursted = !had_burst && now_burst;
    if (out_bursted) *out_bursted = bursted;

    if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_ELEMENT_APPLIED)) {
        ShHookCtx ea;
        sh_hook_ctx_init(&ea);
        ea.source_slot = src_slot;
        ea.target_slot = dst_slot;
        ea.elem_id = elem;
        ea.amount = eff;
        sh_hooks_emit(b->hooks, b, SH_HOOK_ELEMENT_APPLIED, &ea);
    }

    double bonus_dealt = 0.0;
    if (bursted) {
        if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_ELEMENT_BURST)) {
            ShHookCtx eb;
            sh_hook_ctx_init(&eb);
            eb.source_slot = src_slot;
            eb.target_slot = dst_slot;
            eb.elem_id = elem;
            sh_hooks_emit(b->hooks, b, SH_HOOK_ELEMENT_BURST, &eb);
        }
        if (burst_bonus_atk_scale > 0.0 && dst->alive && valid_slot(b, src_slot)) {
            const ShUnitStats *ss = sh_unit_stats_fast(b, &b->units[src_slot]);
            double bamt = ss->atk * burst_bonus_atk_scale;
            if (bamt > 0.0) {
                bonus_dealt = sh_deal_damage(b, src_slot, dst_slot, bamt,
                                             burst_bonus_type, 1.0,
                                             0.0, 0.0, 0.0, 0.0, true);
            }
        }
    }
    return bonus_dealt;
}

double sh_kit_heal(ShBattle *b, int32_t src_slot, int32_t dst_slot,
                   double amount, bool overheal, double overheal_dur,
                   bool ignore_no_heal) {
    if (!b || !valid_slot(b, dst_slot) || !(amount > 0.0) || !isfinite(amount)) return 0.0;

    if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_HEAL)) {
        ShHookCtx hc;
        sh_hook_ctx_init(&hc);
        hc.source_slot = src_slot;
        hc.target_slot = dst_slot;
        hc.amount = amount;
        sh_hooks_emit(b->hooks, b, SH_HOOK_HEAL, &hc);
        if (hc.cancel || hc.prevented) return 0.0;
        amount = hc.amount;
    }

    if (overheal) {
        double dur = overheal_dur > 0.0 ? overheal_dur : INFINITY;
        return sh_prof_heal_single_with_opts(b, src_slot, dst_slot, amount,
                                             true, dur, ignore_no_heal, ignore_no_heal);
    }
    return sh_heal_unit(b, src_slot, dst_slot, amount, ignore_no_heal);
}

double sh_kit_heal_in_range(ShBattle *b, int32_t src_slot,
                            const int32_t *rel_offsets_rc, int32_t rel_count,
                            double amount, bool overheal, double overheal_dur,
                            bool exclude_self, int32_t max_targets, int32_t *out_healed) {
    if (out_healed) *out_healed = 0;
    if (!b || !valid_slot(b, src_slot) || !(amount > 0.0)) return 0.0;
    int32_t allies[SH_MAX_ALLIES];
    int32_t n = sh_kit_allies_in_range(b, src_slot, rel_offsets_rc, rel_count,
                                       exclude_self, false, allies, SH_MAX_ALLIES);
    if (n <= 0) return 0.0;
    sh_kit_sort_targets(b, src_slot, allies, n, SH_SORT_LOWEST_HP_RATIO);
    int32_t limit = (max_targets > 0 && max_targets < n) ? max_targets : n;

    double total = 0.0;
    int32_t healed = 0;
    for (int32_t i = 0; i < limit; i++) {
        double h = sh_kit_heal(b, src_slot, allies[i], amount, overheal, overheal_dur, false);
        if (h > 0.0 || overheal) {
            total += h;
            healed++;
        }
    }
    if (out_healed) *out_healed = healed;
    return total;
}

double sh_kit_heal_lowest(ShBattle *b, int32_t src_slot,
                          double radius, bool use_unit_range,
                          int32_t count, double amount,
                          bool overheal, double overheal_dur,
                          bool exclude_self, double hp_ratio_max,
                          int32_t *out_healed_slots, int32_t *out_healed_count) {
    if (out_healed_count) *out_healed_count = 0;
    if (!b || !valid_slot(b, src_slot) || !(amount > 0.0)) return 0.0;
    const ShUnit *src = &b->units[src_slot];

    int32_t pool[SH_MAX_ALLIES];
    int32_t n = 0;
    if (use_unit_range) {
        n = sh_kit_allies_in_range(b, src_slot, NULL, 0, exclude_self, false, pool, SH_MAX_ALLIES);
    } else if (radius > 0.0) {
        n = sh_kit_allies_in_radius(b, src_slot, src->x, src->y, radius, exclude_self, false, pool, SH_MAX_ALLIES);
    } else {
        for (int32_t i = 0; i < b->ally_count && n < SH_MAX_ALLIES; i++) {
            int32_t s = b->ally_slots[i];
            if (exclude_self && s == src_slot) continue;
            const ShUnit *a = &b->units[s];
            if (!sh_kit_unit_up(a) || a->kind == SH_KIND_DEVICE || a->player_idx != src->player_idx) continue;
            pool[n++] = s;
        }
    }
    if (n <= 0) return 0.0;

    /* Filter by hp_ratio_max if specified (<= 0 means any injured or overheal) */
    int32_t filtered[SH_MAX_ALLIES];
    int32_t fn = 0;
    for (int32_t i = 0; i < n; i++) {
        ShUnit *a = &b->units[pool[i]];
        const ShUnitStats *as = sh_unit_stats_fast(b, a);
        double ratio = as->max_hp > 0.0 ? (a->hp / as->max_hp) : 1.0;
        if (hp_ratio_max > 0.0 && hp_ratio_max < 1.0) {
            if (ratio > hp_ratio_max + 1e-9) continue;
        } else if (!overheal) {
            if (a->hp >= as->max_hp - 1e-9) continue;
        }
        filtered[fn++] = pool[i];
    }
    if (fn <= 0) return 0.0;

    sh_kit_sort_targets(b, src_slot, filtered, fn, SH_SORT_LOWEST_HP_RATIO);
    int32_t limit = (count > 0 && count < fn) ? count : fn;
    double total = 0.0;
    int32_t healed = 0;
    for (int32_t i = 0; i < limit; i++) {
        double h = sh_kit_heal(b, src_slot, filtered[i], amount, overheal, overheal_dur, false);
        if (h > 0.0 || overheal) {
            total += h;
            if (out_healed_slots) out_healed_slots[healed] = filtered[i];
            healed++;
        }
    }
    if (out_healed_count) *out_healed_count = healed;
    return total;
}

double sh_kit_heal_elem(ShBattle *b, int32_t dst_slot, ShElemId elem, double amount) {
    return sh_heal_element(b, dst_slot, elem, amount);
}

bool sh_kit_install_lord_arts_addition(ShKitRuntime *rt, int32_t unit_slot, double atk_scale) {
    if (!rt || !(atk_scale > 0.0)) return false;
    ShTraitModSpec spec;
    memset(&spec, 0, sizeof(spec));
    spec.kind = SH_TRAIT_MOD_LORD_ARTS_RIDER;
    spec.value = atk_scale;
    return sh_kit_install_trait_mod(rt, unit_slot, &spec) >= 0;
}

/* =========================================================================
 * Section C: Targeting Helpers
 * ========================================================================= */

bool sh_kit_can_target_enemy(const ShBattle *b, const ShUnit *src, const ShUnit *enemy,
                             bool can_hit_fly, bool ground_only, bool ignore_stealth) {
    if (!b || !enemy || !enemy->alive || !enemy->deployed || enemy->hidden || enemy->removed) return false;
    if (enemy->side != SH_SIDE_ENEMY) return false;
    ShUnit *emut = (ShUnit *)enemy;
    const ShUnitStats *es = sh_unit_stats_fast(b, emut);
    if (es->flags & SH_FLAG_UNTARGETABLE) return false;
    if (!ignore_stealth && (es->flags & SH_FLAG_STEALTH) && !(es->flags & (SH_FLAG_REVEAL | SH_FLAG_STEALTH_OFF))) {
        if (enemy->blocked_by < 0) return false;
    }
    bool fly = sh_unit_is_flying_fast(b, emut);
    if (fly && (!can_hit_fly || ground_only)) return false;
    return true;
}

int32_t sh_kit_enemies_in_range(const ShBattle *b, int32_t src_slot,
                                const int32_t *rel_offsets_rc, int32_t rel_count,
                                bool can_hit_fly, bool ground_only, bool ignore_stealth,
                                int32_t *out_slots, int32_t max_out) {
    if (!b || !out_slots || max_out <= 0 || !valid_slot(b, src_slot)) return 0;
    const ShUnit *src = &b->units[src_slot];
    uint64_t bits[(SH_TILES + 63) / 64];
    if (!build_range_bits(b, src, rel_offsets_rc, rel_count, bits)) return 0;

    int32_t n = 0;
    for (int32_t i = 0; i < b->enemy_count && n < max_out; i++) {
        int32_t eslot = b->enemy_slots[i];
        const ShUnit *e = &b->units[eslot];
        if (!sh_kit_can_target_enemy(b, src, e, can_hit_fly, ground_only, ignore_stealth)) continue;
        if (!unit_on_key_bits(e, bits)) continue;
        out_slots[n++] = eslot;
    }
    return n;
}

int32_t sh_kit_enemies_in_radius(const ShBattle *b, int32_t src_slot,
                                 double cx, double cy, double radius,
                                 bool can_hit_fly, bool ground_only, bool ignore_stealth,
                                 int32_t *out_slots, int32_t max_out) {
    if (!b || !out_slots || max_out <= 0 || radius < 0.0) return 0;
    const ShUnit *src = valid_slot(b, src_slot) ? &b->units[src_slot] : NULL;
    int32_t n = 0;
    for (int32_t i = 0; i < b->enemy_count && n < max_out; i++) {
        int32_t eslot = b->enemy_slots[i];
        const ShUnit *e = &b->units[eslot];
        if (!sh_kit_can_target_enemy(b, src, e, can_hit_fly, ground_only, ignore_stealth)) continue;
        if (sh_body_dist(e, cx, cy) > radius + 1e-9) continue;
        out_slots[n++] = eslot;
    }
    return n;
}

int32_t sh_kit_allies_in_range(const ShBattle *b, int32_t src_slot,
                               const int32_t *rel_offsets_rc, int32_t rel_count,
                               bool exclude_self, bool ops_only,
                               int32_t *out_slots, int32_t max_out) {
    if (!b || !out_slots || max_out <= 0 || !valid_slot(b, src_slot)) return 0;
    const ShUnit *src = &b->units[src_slot];
    uint64_t bits[(SH_TILES + 63) / 64];
    if (!build_range_bits(b, src, rel_offsets_rc, rel_count, bits)) return 0;

    int32_t n = 0;
    for (int32_t i = 0; i < b->ally_count && n < max_out; i++) {
        int32_t aslot = b->ally_slots[i];
        if (exclude_self && aslot == src_slot) continue;
        ShUnit *a = &b->units[aslot];
        if (!sh_kit_unit_up(a) || a->kind == SH_KIND_DEVICE) continue;
        if (ops_only && a->kind != SH_KIND_OP) continue;
        if (a->player_idx != src->player_idx) continue;
        if ((sh_unit_stats_fast(b, a)->flags & SH_FLAG_ISOLATED) && aslot != src_slot) continue;
        if (!unit_on_key_bits(a, bits)) continue;
        out_slots[n++] = aslot;
    }
    return n;
}

int32_t sh_kit_allies_in_radius(const ShBattle *b, int32_t src_slot,
                                double cx, double cy, double radius,
                                bool exclude_self, bool ops_only,
                                int32_t *out_slots, int32_t max_out) {
    if (!b || !out_slots || max_out <= 0 || radius < 0.0) return 0;
    const ShUnit *src = valid_slot(b, src_slot) ? &b->units[src_slot] : NULL;
    int32_t pidx = src ? src->player_idx : -1;
    int32_t n = 0;
    for (int32_t i = 0; i < b->ally_count && n < max_out; i++) {
        int32_t aslot = b->ally_slots[i];
        if (exclude_self && aslot == src_slot) continue;
        ShUnit *a = &b->units[aslot];
        if (!sh_kit_unit_up(a) || a->kind == SH_KIND_DEVICE) continue;
        if (ops_only && a->kind != SH_KIND_OP) continue;
        if (pidx >= 0 && a->player_idx != pidx) continue;
        if ((sh_unit_stats_fast(b, a)->flags & SH_FLAG_ISOLATED) && aslot != src_slot) continue;
        if (sh_hypot_fast(a->x - cx, a->y - cy) > radius + 1e-9) continue;
        out_slots[n++] = aslot;
    }
    return n;
}

static bool target_before(const ShBattle *b, int32_t src_slot,
                          int32_t slot_a, int32_t slot_b, ShKitSortMode mode) {
    ShUnit *a = &b->units[slot_a];
    ShUnit *c = &b->units[slot_b];
    const ShUnitStats *sa = sh_unit_stats_fast(b, a);
    const ShUnitStats *sc = sh_unit_stats_fast(b, c);
    const ShUnit *src = valid_slot(b, src_slot) ? &b->units[src_slot] : NULL;

    switch (mode) {
        case SH_SORT_HIGHEST_ATK:
            if (fabs(sa->atk - sc->atk) > 1e-9) return sa->atk > sc->atk;
            break;
        case SH_SORT_HIGHEST_HP:
            if (fabs(a->hp - c->hp) > 1e-9) return a->hp > c->hp;
            break;
        case SH_SORT_LOWEST_HP:
            if (fabs(a->hp - c->hp) > 1e-9) return a->hp < c->hp;
            break;
        case SH_SORT_LOWEST_HP_RATIO: {
            double ra = sa->max_hp > 0.0 ? (a->hp / sa->max_hp) : 1.0;
            double rc = sc->max_hp > 0.0 ? (c->hp / sc->max_hp) : 1.0;
            if (fabs(ra - rc) > 1e-9) return ra < rc;
            if (fabs(a->hp - c->hp) > 1e-9) return a->hp < c->hp;
            break;
        }
        case SH_SORT_HIGHEST_DEF:
            if (fabs(sa->def - sc->def) > 1e-9) return sa->def > sc->def;
            break;
        case SH_SORT_LOWEST_DEF:
            if (fabs(sa->def - sc->def) > 1e-9) return sa->def < sc->def;
            break;
        case SH_SORT_HIGHEST_WEIGHT:
            if (fabs(sa->mass_level - sc->mass_level) > 1e-9) return sa->mass_level > sc->mass_level;
            break;
        case SH_SORT_FLYING_FIRST: {
            bool fa = sh_unit_is_flying_fast(b, a);
            bool fc = sh_unit_is_flying_fast(b, c);
            if (fa != fc) return fa;
            break;
        }
        case SH_SORT_UNBLOCKED_FIRST: {
            bool ua = (a->blocked_by < 0);
            bool uc = (c->blocked_by < 0);
            if (ua != uc) return ua;
            break;
        }
        case SH_SORT_BLOCKED_FIRST: {
            bool ba = (a->blocked_by >= 0);
            bool bc = (c->blocked_by >= 0);
            if (ba != bc) return ba;
            break;
        }
        case SH_SORT_ELITE_FIRST: {
            bool ea = sh_kit_is_elite_or_boss(b, a);
            bool ec = sh_kit_is_elite_or_boss(b, c);
            if (ea != ec) return ea;
            break;
        }
        case SH_SORT_NEAREST_SRC:
            if (src) {
                double da = sh_hypot_fast(a->x - src->x, a->y - src->y);
                double dc = sh_hypot_fast(c->x - src->x, c->y - src->y);
                if (fabs(da - dc) > 1e-9) return da < dc;
            }
            break;
        case SH_SORT_FARTHEST_SRC:
            if (src) {
                double da = sh_hypot_fast(a->x - src->x, a->y - src->y);
                double dc = sh_hypot_fast(c->x - src->x, c->y - src->y);
                if (fabs(da - dc) > 1e-9) return da > dc;
            }
            break;
        case SH_SORT_NEAREST_GOAL:
        default: {
            bool b_by_a = (src_slot >= 0 && a->blocked_by == src_slot);
            bool b_by_c = (src_slot >= 0 && c->blocked_by == src_slot);
            if (b_by_a != b_by_c) return b_by_a;
            if (fabs(sa->taunt - sc->taunt) > 1e-9) return sa->taunt > sc->taunt;
            break;
        }
    }

    /* Secondary tie-breaker for enemies: nearest to goal, then unit id */
    if (a->side == SH_SIDE_ENEMY && c->side == SH_SIDE_ENEMY) {
        double da = enemy_rem_dist_approx(b, a);
        double dc = enemy_rem_dist_approx(b, c);
        if (fabs(da - dc) > 1e-9) return da < dc;
    }
    return a->id < c->id;
}

void sh_kit_sort_targets(const ShBattle *b, int32_t src_slot,
                         int32_t *slots, int32_t count, ShKitSortMode mode) {
    if (!b || !slots || count <= 1) return;
    for (int32_t i = 1; i < count; i++) {
        int32_t key = slots[i];
        int32_t j = i - 1;
        while (j >= 0 && target_before(b, src_slot, key, slots[j], mode)) {
            slots[j + 1] = slots[j];
            j--;
        }
        slots[j + 1] = key;
    }
}

int32_t sh_kit_pick_n_targets(const ShBattle *b, int32_t src_slot,
                              const int32_t *rel_offsets_rc, int32_t rel_count,
                              ShKitSortMode mode, int32_t n,
                              bool can_hit_fly, bool ground_only,
                              int32_t *out_slots) {
    if (!b || !out_slots || n <= 0) return 0;
    int32_t pool[SH_MAX_ENEMIES];
    int32_t total = sh_kit_enemies_in_range(b, src_slot, rel_offsets_rc, rel_count,
                                            can_hit_fly, ground_only, false,
                                            pool, SH_MAX_ENEMIES);
    if (total <= 0) return 0;
    sh_kit_sort_targets(b, src_slot, pool, total, mode);
    int32_t take = total < n ? total : n;
    for (int32_t i = 0; i < take; i++) out_slots[i] = pool[i];
    return take;
}

int32_t sh_kit_pick_random_target(ShBattle *b, const int32_t *slots, int32_t count) {
    if (!b || !slots || count <= 0) return -1;
    int32_t idx = sh_rng_int(&b->rng, count);
    if (idx < 0) idx = 0;
    if (idx >= count) idx = count - 1;
    return slots[idx];
}

/* =========================================================================
 * Section D: Buff, Debuff, Aura, Zone & Status Helpers
 * ========================================================================= */

#define SET_ADD(bf, mod_enum, val) do { \
    if ((val) != 0.0 && isfinite(val)) { \
        (bf)->add_mask |= (1u << (mod_enum)); \
        (bf)->add_vals[(mod_enum)] = (val); \
    } \
} while (0)

#define SET_MUL(bf, mod_enum, val) do { \
    if ((val) > 0.0 && isfinite(val) && fabs((val) - 1.0) > 1e-12) { \
        (bf)->mul_mask |= (1u << (mod_enum)); \
        (bf)->mul_vals[(mod_enum)] = (val); \
    } \
} while (0)

void sh_kit_buff_spec_to_buff(const ShKitBuffSpec *spec, const char *key,
                              double duration, int32_t src_slot, ShBuff *out_buff) {
    if (!out_buff) return;
    memset(out_buff, 0, sizeof(*out_buff));
    out_buff->key_hash = sh_key_hash(key ? key : "");
    out_buff->source_uid = src_slot;
    out_buff->duration = (isfinite(duration) && duration > 0.0) ? duration : INFINITY;
    out_buff->stacks = 1;
    out_buff->max_stacks = 1;
    out_buff->visible = true;
    if (!spec) return;

    if (spec->stacks > 0) out_buff->stacks = spec->stacks;
    if (spec->max_stacks > 0) out_buff->max_stacks = spec->max_stacks;
    out_buff->refresh = (uint8_t)spec->refresh;
    out_buff->persist = spec->persist;
    out_buff->keep_empty_shield = spec->keep_empty_shield;
    out_buff->visible = true;
    out_buff->flags = spec->flags;
    out_buff->shield = spec->shield > 0.0 ? spec->shield : 0.0;
    out_buff->shield_hits = spec->shield_hits > 0 ? spec->shield_hits : 0;
    out_buff->shield_type_mask = spec->shield_type_mask;
    out_buff->damage_reduction = spec->damage_reduction > 0.0 ? spec->damage_reduction : 0.0;
    out_buff->reduction_group = spec->reduction_group;
    out_buff->value = spec->value;

    SET_ADD(out_buff, SH_ADD_ATK_FLAT, spec->atk_flat);
    SET_ADD(out_buff, SH_ADD_ATK_PCT, spec->atk_pct);
    SET_ADD(out_buff, SH_ADD_ATK_FINAL, spec->atk_final);
    SET_ADD(out_buff, SH_ADD_DEF_FLAT, spec->def_flat);
    SET_ADD(out_buff, SH_ADD_DEF_PCT, spec->def_pct);
    SET_ADD(out_buff, SH_ADD_HP_FLAT, spec->hp_flat);
    SET_ADD(out_buff, SH_ADD_HP_PCT, spec->hp_pct);
    SET_ADD(out_buff, SH_ADD_RES_FLAT, spec->res_flat);
    SET_ADD(out_buff, SH_ADD_ASPD, spec->aspd);
    SET_ADD(out_buff, SH_ADD_BAT_PCT, spec->bat_pct);
    SET_ADD(out_buff, SH_ADD_BLOCK_CNT, spec->block_cnt);
    SET_ADD(out_buff, SH_ADD_RANGE_EXTEND, spec->range_extend);
    SET_ADD(out_buff, SH_ADD_ARTS_ATTACK_ADDITION, spec->arts_attack_addition);
    SET_ADD(out_buff, SH_ADD_DEF_IGNORE_FLAT, spec->def_ignore_flat);
    SET_ADD(out_buff, SH_ADD_DEF_IGNORE_PCT, spec->def_ignore_pct);
    SET_ADD(out_buff, SH_ADD_RES_IGNORE_FLAT, spec->res_ignore_flat);
    SET_ADD(out_buff, SH_ADD_RES_IGNORE_PCT, spec->res_ignore_pct);
    SET_ADD(out_buff, SH_ADD_DODGE_PHYS, spec->dodge_phys);
    SET_ADD(out_buff, SH_ADD_DODGE_ARTS, spec->dodge_arts);
    SET_ADD(out_buff, SH_ADD_SP_RECOVERY_FLAT, spec->sp_recovery_flat);
    SET_ADD(out_buff, SH_ADD_MAX_TARGETS, spec->max_targets);
    SET_ADD(out_buff, SH_ADD_TAUNT, spec->taunt);
    SET_ADD(out_buff, SH_ADD_HP_REGEN, spec->hp_regen);
    SET_ADD(out_buff, SH_ADD_HP_REGEN_RATIO, spec->hp_regen_ratio);
    SET_ADD(out_buff, SH_ADD_SP_COST_FLAT, spec->sp_cost_flat);
    SET_ADD(out_buff, SH_ADD_MOVE_FLAT, spec->move_flat);
    SET_ADD(out_buff, SH_ADD_MASS_FLAT, spec->mass_flat);
    SET_ADD(out_buff, SH_ADD_BLOCK_RADIUS_SCALE, spec->block_radius_scale);

    SET_MUL(out_buff, SH_MUL_ATK, spec->atk_mul);
    SET_MUL(out_buff, SH_MUL_DEF, spec->def_mul);
    SET_MUL(out_buff, SH_MUL_HP, spec->hp_mul);
    SET_MUL(out_buff, SH_MUL_RES, spec->res_mul);
    if (spec->zero_move_mul) {
        out_buff->mul_mask |= (1u << SH_MUL_MOVE);
        out_buff->mul_vals[SH_MUL_MOVE] = 0.0;
    } else {
        SET_MUL(out_buff, SH_MUL_MOVE, spec->move_mul);
    }
    SET_MUL(out_buff, SH_MUL_DMG_DEALT, spec->dmg_dealt_mul);
    SET_MUL(out_buff, SH_MUL_DMG_TAKEN, spec->dmg_taken_mul);
    SET_MUL(out_buff, SH_MUL_PHYS_TAKEN, spec->phys_taken_mul);
    SET_MUL(out_buff, SH_MUL_ARTS_TAKEN, spec->arts_taken_mul);
    SET_MUL(out_buff, SH_MUL_TRUE_TAKEN, spec->true_taken_mul);
    SET_MUL(out_buff, SH_MUL_ELEM_TAKEN, spec->elem_taken_mul);
    SET_MUL(out_buff, SH_MUL_ELEMENTAL_TAKEN, spec->elemental_taken_mul);
    SET_MUL(out_buff, SH_MUL_HEALING_DEALT, spec->healing_dealt_mul);
    SET_MUL(out_buff, SH_MUL_HEALING_TAKEN, spec->healing_taken_mul);
    SET_MUL(out_buff, SH_MUL_SP_RECOVERY, spec->sp_recovery_mul);
    SET_MUL(out_buff, SH_MUL_REDEPLOY, spec->redeploy_mul);
    SET_MUL(out_buff, SH_MUL_ATK_SCALE, spec->atk_scale_mul);
    SET_MUL(out_buff, SH_MUL_PHYS_DEALT, spec->phys_dealt_mul);
    SET_MUL(out_buff, SH_MUL_ARTS_DEALT, spec->arts_dealt_mul);
    SET_MUL(out_buff, SH_MUL_COST, spec->cost_mul);
}

#undef SET_ADD
#undef SET_MUL

bool sh_kit_add_buff(ShBattle *b, int32_t dst_slot, int32_t src_slot,
                     const char *key, const ShKitBuffSpec *spec) {
    if (!valid_slot(b, dst_slot) || !key) return false;
    double dur = (spec && isfinite(spec->duration) && spec->duration > 0.0) ? spec->duration : INFINITY;
    ShBuff bf;
    sh_kit_buff_spec_to_buff(spec, key, dur, src_slot, &bf);
    bool ok = sh_unit_add_buff(b, &b->units[dst_slot], &bf);
    if (ok && (bf.add_mask & (1u << SH_ADD_RANGE_EXTEND))) {
        sh_unit_refresh_range(b, &b->units[dst_slot]);
    }
    return ok;
}

bool sh_kit_add_timed_buff(ShBattle *b, int32_t dst_slot, int32_t src_slot,
                           const char *key, double duration, const ShKitBuffSpec *spec) {
    if (!valid_slot(b, dst_slot) || !key || !(duration > 0.0)) return false;
    ShBuff bf;
    sh_kit_buff_spec_to_buff(spec, key, duration, src_slot, &bf);
    bool ok = sh_unit_add_buff(b, &b->units[dst_slot], &bf);
    if (ok && (bf.add_mask & (1u << SH_ADD_RANGE_EXTEND))) {
        sh_unit_refresh_range(b, &b->units[dst_slot]);
    }
    return ok;
}

bool sh_kit_remove_buff_hash(ShBattle *b, int32_t dst_slot, uint32_t key_hash) {
    if (!valid_slot(b, dst_slot)) return false;
    ShUnit *u = &b->units[dst_slot];
    int32_t idx = sh_unit_find_buff(b, u, key_hash);
    if (idx < 0) return false;
    bool had_rext = b->buff_pool && ((b->buff_pool[u->buff_ids[idx]].add_mask & (1u << SH_ADD_RANGE_EXTEND)) != 0u);
    bool ok = sh_unit_remove_buff_idx(b, u, idx);
    if (ok && had_rext) sh_unit_refresh_range(b, u);
    return ok;
}

bool sh_kit_remove_buff_tag(ShBattle *b, int32_t dst_slot, const char *key) {
    if (!key) return false;
    return sh_kit_remove_buff_hash(b, dst_slot, sh_key_hash(key));
}

bool sh_kit_has_buff(const ShBattle *b, int32_t dst_slot, const char *key) {
    if (!valid_slot(b, dst_slot) || !key) return false;
    return sh_unit_find_buff(b, &b->units[dst_slot], sh_key_hash(key)) >= 0;
}

int32_t sh_kit_buff_stacks(const ShBattle *b, int32_t dst_slot, const char *key) {
    if (!valid_slot(b, dst_slot) || !key || !b->buff_pool) return 0;
    const ShUnit *u = &b->units[dst_slot];
    int32_t idx = sh_unit_find_buff(b, u, sh_key_hash(key));
    if (idx < 0 && strcmp(key, "palsy") == 0) {
        idx = sh_unit_find_buff(b, u, 0x57A70000u + (uint32_t)SH_STATUS_PALSY);
    }
    if (idx < 0) return 0;
    return b->buff_pool[u->buff_ids[idx]].stacks;
}

bool sh_kit_hold_buff(ShBattle *b, int32_t dst_slot, int32_t src_slot,
                      const char *key, bool want, const ShKitBuffSpec *spec) {
    if (!valid_slot(b, dst_slot) || !key) return false;
    if (!want) return sh_kit_remove_buff_tag(b, dst_slot, key);
    return sh_kit_add_buff(b, dst_slot, src_slot, key, spec);
}

bool sh_kit_apply_status(ShBattle *b, int32_t dst_slot, int32_t src_slot,
                         ShStatusId status, double duration, double value) {
    if (!valid_slot(b, dst_slot) || !(duration > 0.0)) return false;
    ShUnit *dst = &b->units[dst_slot];
    if (!dst->alive) return false;

    bool ok = false;
    if (status == SH_STATUS_KIT_UNTARGETABLE) {
        bool entered = (sh_unit_find_buff(b, dst, sh_key_hash("status:untargetable")) < 0);
        ShBuff bf;
        memset(&bf, 0, sizeof(bf));
        bf.key_hash = sh_key_hash("status:untargetable");
        bf.source_uid = src_slot;
        bf.duration = duration;
        bf.stacks = 1;
        bf.max_stacks = 1;
        bf.refresh = SH_REFRESH_EXTEND;
        bf.flags = SH_FLAG_UNTARGETABLE;
        bf.visible = true;
        ok = sh_unit_add_buff(b, dst, &bf);
        if (ok && b->hooks && sh_hooks_has(b->hooks, SH_HOOK_STATUS_APPLIED)) {
            ShHookCtx sc;
            sh_hook_ctx_init(&sc);
            sc.source_slot = src_slot;
            sc.target_slot = dst_slot;
            sc.unit_slot = dst_slot;
            sc.status = status;
            sc.duration = duration;
            sc.value = value;
            sc.entered = entered;
            sh_hooks_emit(b->hooks, b, SH_HOOK_STATUS_APPLIED, &sc);
        }
    } else {
        ok = sh_unit_apply_status(b, dst, status, duration, value, src_slot);
    }
    return ok;
}

bool sh_kit_hold_arcane(ShBattle *b, int32_t dst_slot, double value,
                        double duration, int32_t src_slot) {
    if (!valid_slot(b, dst_slot) || !(value > 0.0) || !(duration > 0.0)) return false;
    ShBuff bf;
    memset(&bf, 0, sizeof(bf));
    bf.key_hash = sh_key_hash("magicArcane");
    bf.source_uid = src_slot;
    bf.duration = duration;
    bf.stacks = 1;
    bf.max_stacks = 1;
    bf.value = value;
    bf.mul_mask = (1u << SH_MUL_ARTS_DEALT);
    bf.mul_vals[SH_MUL_ARTS_DEALT] = 1.0 + value;
    return sh_unit_apply_strongest(b, &b->units[dst_slot], &bf);
}

bool sh_kit_inspire_stat(ShBattle *b, int32_t dst_slot, int32_t src_slot,
                         ShKitInspireStat stat, double flat_value, double duration) {
    if (!valid_slot(b, dst_slot) || !(flat_value > 0.0)) return false;
    ShUnit *dst = &b->units[dst_slot];
    if (!sh_kit_unit_up(dst)) return false;
    ShOpKitState *st = sh_kit_state_unit(dst);
    if (st && (st->flags & SH_KIT_ST_FLAG_NO_INSPIRE)) return false;

    const char *key = stat == SH_INSPIRE_DEF ? "inspire:def"
                    : stat == SH_INSPIRE_HP  ? "inspire:hp"
                                             : "inspire";
    uint32_t kh = sh_key_hash(key);
    double dur = duration > 0.0 ? duration : 0.75;

    /* Aggregate target's own pct/mul modifiers excluding the existing inspire buff */
    double pct = 0.0;
    double mul = 1.0;
    ShAddMod pct_mod = stat == SH_INSPIRE_DEF ? SH_ADD_DEF_PCT
                     : stat == SH_INSPIRE_HP  ? SH_ADD_HP_PCT
                                              : SH_ADD_ATK_PCT;
    ShMulMod mul_mod = stat == SH_INSPIRE_DEF ? SH_MUL_DEF
                     : stat == SH_INSPIRE_HP  ? SH_MUL_HP
                                              : SH_MUL_ATK;
    if (b->buff_pool) {
        for (int32_t i = 0; i < dst->buff_count; i++) {
            const ShBuff *eb = &b->buff_pool[dst->buff_ids[i]];
            if (eb->key_hash == kh) continue;
            if (eb->add_mask & (1u << pct_mod)) pct += eb->add_vals[pct_mod] * (double)eb->stacks;
            if (eb->mul_mask & (1u << mul_mod)) mul *= eb->mul_vals[mul_mod];
        }
    }
    double factor = (1.0 + pct > 0.0 ? 1.0 + pct : 0.0) * mul;
    double comp_flat = factor > 1e-6 ? (flat_value / factor) : flat_value;

    ShBuff bf;
    memset(&bf, 0, sizeof(bf));
    bf.key_hash = kh;
    bf.source_uid = src_slot;
    bf.duration = dur;
    bf.stacks = 1;
    bf.max_stacks = 1;
    bf.value = flat_value;
    bf.visible = true;
    ShAddMod flat_mod = stat == SH_INSPIRE_DEF ? SH_ADD_DEF_FLAT
                      : stat == SH_INSPIRE_HP  ? SH_ADD_HP_FLAT
                                               : SH_ADD_ATK_FLAT;
    bf.add_mask = (1u << flat_mod);
    bf.add_vals[flat_mod] = comp_flat;
    return sh_unit_apply_strongest(b, dst, &bf);
}

bool sh_kit_add_shield(ShBattle *b, int32_t dst_slot, int32_t src_slot,
                       const char *key, double shield_hp, double duration,
                       uint8_t dmg_type_mask) {
    if (!valid_slot(b, dst_slot) || !(shield_hp > 0.0)) return false;
    ShBuff bf;
    memset(&bf, 0, sizeof(bf));
    bf.key_hash = sh_key_hash(key ? key : "kit:shield");
    bf.source_uid = src_slot;
    bf.duration = (isfinite(duration) && duration > 0.0) ? duration : INFINITY;
    bf.stacks = 1;
    bf.max_stacks = 1;
    bf.refresh = SH_REFRESH_REPLACE;
    bf.shield = shield_hp;
    bf.shield_type_mask = dmg_type_mask;
    bf.visible = true;
    return sh_unit_add_buff(b, &b->units[dst_slot], &bf);
}

bool sh_kit_add_barrier(ShBattle *b, int32_t dst_slot, int32_t src_slot,
                        const char *key, int32_t hit_count, double duration,
                        uint8_t dmg_type_mask) {
    if (!valid_slot(b, dst_slot) || hit_count <= 0) return false;
    ShBuff bf;
    memset(&bf, 0, sizeof(bf));
    bf.key_hash = sh_key_hash(key ? key : "kit:barrier");
    bf.source_uid = src_slot;
    bf.duration = (isfinite(duration) && duration > 0.0) ? duration : INFINITY;
    bf.stacks = 1;
    bf.max_stacks = 1;
    bf.refresh = SH_REFRESH_REPLACE;
    bf.shield_hits = hit_count;
    bf.shield_type_mask = dmg_type_mask;
    bf.visible = true;
    return sh_unit_add_buff(b, &b->units[dst_slot], &bf);
}

bool sh_kit_add_dodge(ShBattle *b, int32_t dst_slot, int32_t src_slot,
                      const char *key, double phys_dodge, double arts_dodge,
                      double duration) {
    if (!valid_slot(b, dst_slot)) return false;
    if (!(phys_dodge > 0.0) && !(arts_dodge > 0.0)) return false;
    ShKitBuffSpec spec;
    memset(&spec, 0, sizeof(spec));
    spec.dodge_phys = phys_dodge;
    spec.dodge_arts = arts_dodge;
    spec.duration = duration;
    return sh_kit_add_buff(b, dst_slot, src_slot, key ? key : "kit:dodge", &spec);
}

/* Aura system */
static void aura_drop_target(ShBattle *b, ShKitAura *aura, int32_t slot) {
    if (!valid_slot(b, slot)) return;
    ShUnit *t = &b->units[slot];
    if (!b->buff_pool) return;
    int32_t idx = sh_unit_find_buff(b, t, aura->key_hash);
    if (idx >= 0 && b->buff_pool[t->buff_ids[idx]].source_uid == aura->src_slot) {
        sh_unit_remove_buff_idx(b, t, idx);
    }
}

static void rt_sync_single_aura(ShKitRuntime *rt, ShKitAura *aura) {
    if (!rt || !rt->battle || !aura || !aura->active) return;
    ShBattle *b = rt->battle;

    uint64_t next_bits[(SH_MAX_UNITS + 63) / 64];
    memset(next_bits, 0, sizeof(next_bits));

    bool src_ok = valid_slot(b, aura->src_slot) &&
                  b->units[aura->src_slot].id == aura->src_id &&
                  sh_kit_unit_up(&b->units[aura->src_slot]);
    if (src_ok && aura->only_while_skill) {
        src_ok = sh_kit_skill_active(rt, aura->src_slot);
    }

    if (src_ok) {
        const ShUnit *src = &b->units[aura->src_slot];
        uint64_t range_bits[(SH_TILES + 63) / 64];
        bool has_range = false;
        if (aura->area == SH_AURA_AREA_RANGE) {
            has_range = build_range_bits(b, src, NULL, 0, range_bits);
        } else if (aura->area == SH_AURA_AREA_CUSTOM) {
            has_range = build_range_bits(b, src, aura->rel_offsets, aura->rel_count, range_bits);
        }

        const int16_t *slots = (aura->target_side == SH_SIDE_ALLY) ? b->ally_slots : b->enemy_slots;
        int32_t cnt = (aura->target_side == SH_SIDE_ALLY) ? b->ally_count : b->enemy_count;

        for (int32_t i = 0; i < cnt; i++) {
            int32_t tslot = slots[i];
            ShUnit *t = &b->units[tslot];
            if (!sh_kit_unit_up(t)) continue;
            if (aura->target_side == SH_SIDE_ALLY) {
                if (t->kind == SH_KIND_DEVICE) continue;
                if (aura->ops_only && t->kind != SH_KIND_OP) continue;
                if (!aura->include_self && tslot == aura->src_slot) continue;
                if (t->player_idx != src->player_idx) continue;
                if ((sh_unit_stats_fast(b, t)->flags & SH_FLAG_ISOLATED) && tslot != aura->src_slot) continue;
            }

            bool in_area = false;
            switch (aura->area) {
                case SH_AURA_AREA_GLOBAL:
                    in_area = true;
                    break;
                case SH_AURA_AREA_RADIUS:
                    in_area = (aura->target_side == SH_SIDE_ENEMY)
                        ? (sh_body_dist(t, src->x, src->y) <= aura->radius + 1e-9)
                        : (sh_hypot_fast(t->x - src->x, t->y - src->y) <= aura->radius + 1e-9);
                    break;
                case SH_AURA_AREA_RANGE:
                case SH_AURA_AREA_CUSTOM:
                    in_area = has_range && unit_on_key_bits(t, range_bits);
                    break;
            }
            if (!in_area) continue;
            if (aura->filter_fn && !aura->filter_fn(b, src, t, aura->user_ctx)) continue;

            if (aura->reveal_stealth && aura->target_side == SH_SIDE_ENEMY) {
                if (sh_unit_stats_fast(b, t)->flags & SH_FLAG_STEALTH) {
                    sh_unit_apply_status(b, t, SH_STATUS_REVEAL, aura->buff_duration, 0.0, aura->src_slot);
                }
            }

            ShKitBuffSpec spec = aura->spec;
            if (aura->mods_fn) {
                memset(&spec, 0, sizeof(spec));
                if (!aura->mods_fn(b, src, t, &spec, aura->user_ctx)) continue;
            }
            if (aura->key_hash != 0u) {
                ShBuff bf;
                sh_kit_buff_spec_to_buff(&spec, "", aura->buff_duration, aura->src_slot, &bf);
                bool has_payload = (bf.add_mask != 0u) || (bf.mul_mask != 0u) || (bf.flags != 0u) ||
                                   (bf.shield > 0.0) || (bf.shield_hits > 0) || (bf.damage_reduction > 0.0);
                if (has_payload || !aura->reveal_stealth) {
                    bf.key_hash = aura->key_hash;
                    bf.refresh = SH_REFRESH_REPLACE;
                    if (aura->strongest_only) sh_unit_apply_strongest(b, t, &bf);
                    else sh_unit_add_buff(b, t, &bf);
                    next_bits[tslot >> 6] |= (UINT64_C(1) << (tslot & 63));
                }
            }
        }
    }

    /* Cleanly remove aura buff from targets that exited coverage */
    for (int32_t w = 0; w < (SH_MAX_UNITS + 63) / 64; w++) {
        uint64_t left = aura->covered_bits[w] & ~next_bits[w];
        while (left) {
            int bit = __builtin_ctzll(left);
            left &= left - 1;
            int32_t tslot = (w << 6) + bit;
            aura_drop_target(b, aura, tslot);
        }
        aura->covered_bits[w] = next_bits[w];
    }
}

static void rt_tick_auras(ShKitRuntime *rt, double dt) {
    if (!rt) return;
    for (int32_t i = 0; i < rt->aura_count; i++) {
        ShKitAura *a = &rt->auras[i];
        if (!a->active) continue;
        a->acc += dt;
        if (a->acc + 1e-9 >= a->interval) {
            a->acc = 0.0;
            rt_sync_single_aura(rt, a);
        }
    }
}

void sh_kit_sync_auras(ShKitRuntime *rt) {
    if (!rt) return;
    for (int32_t i = 0; i < rt->aura_count; i++) {
        if (rt->auras[i].active) rt_sync_single_aura(rt, &rt->auras[i]);
    }
}

int32_t sh_kit_register_aura(ShKitRuntime *rt, int32_t src_slot, const ShKitAuraCfg *cfg) {
    if (!rt || !rt->battle || !cfg || !valid_slot(rt->battle, src_slot)) return -1;
    int32_t idx = -1;
    for (int32_t i = 0; i < rt->aura_count; i++) {
        if (!rt->auras[i].active) { idx = i; break; }
    }
    if (idx < 0) {
        if (rt->aura_count >= SH_OPKIT_MAX_AURAS) return -1;
        idx = rt->aura_count++;
    }
    ShKitAura *a = &rt->auras[idx];
    memset(a, 0, sizeof(*a));
    a->active = true;
    a->src_slot = src_slot;
    a->src_id = rt->battle->units[src_slot].id;
    a->key_hash = cfg->key ? sh_key_hash(cfg->key) : 0u;
    a->target_side = cfg->target_side;
    a->area = cfg->area;
    a->radius = cfg->radius;
    if (cfg->rel_offsets && cfg->rel_count > 0) {
        int32_t c = cfg->rel_count > SH_MAX_RANGE_CELLS ? SH_MAX_RANGE_CELLS : cfg->rel_count;
        a->rel_count = c;
        memcpy(a->rel_offsets, cfg->rel_offsets, (size_t)(c * 2) * sizeof(int32_t));
    }
    a->interval = cfg->interval > 0.0 ? cfg->interval : SH_KIT_AURA_INTERVAL;
    a->buff_duration = cfg->buff_duration > 0.0 ? cfg->buff_duration
                     : ((a->interval * 2.0 > 0.1 ? a->interval * 2.0 : 0.1) + 0.05);
    a->include_self = cfg->include_self;
    a->ops_only = cfg->ops_only;
    a->only_while_skill = cfg->only_while_skill;
    a->strongest_only = cfg->strongest_only;
    a->reveal_stealth = cfg->reveal_stealth;
    a->spec = cfg->spec;
    a->filter_fn = cfg->filter_fn;
    a->mods_fn = cfg->mods_fn;
    a->user_ctx = cfg->user_ctx;

    rt_sync_single_aura(rt, a);
    return idx;
}

void sh_kit_unregister_aura(ShKitRuntime *rt, int32_t aura_idx) {
    if (!rt || aura_idx < 0 || aura_idx >= rt->aura_count) return;
    ShKitAura *a = &rt->auras[aura_idx];
    if (!a->active) return;
    if (rt->battle) {
        for (int32_t w = 0; w < (SH_MAX_UNITS + 63) / 64; w++) {
            uint64_t bits = a->covered_bits[w];
            while (bits) {
                int bit = __builtin_ctzll(bits);
                bits &= bits - 1;
                aura_drop_target(rt->battle, a, (w << 6) + bit);
            }
            a->covered_bits[w] = 0u;
        }
    }
    a->active = false;
}

void sh_kit_unregister_auras_of(ShKitRuntime *rt, int32_t src_slot) {
    if (!rt) return;
    for (int32_t i = 0; i < rt->aura_count; i++) {
        if (rt->auras[i].active && rt->auras[i].src_slot == src_slot) {
            sh_kit_unregister_aura(rt, i);
        }
    }
}

int32_t sh_kit_register_sp_aura(ShKitRuntime *rt, int32_t src_slot, double sp_per_sec,
                                ShKitUnitFilterFn filter_fn, void *user_ctx) {
    if (!(sp_per_sec > 0.0)) return -1;
    ShKitAuraCfg cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.key = "aura:spRecovery";
    cfg.target_side = SH_SIDE_ALLY;
    cfg.area = SH_AURA_AREA_GLOBAL;
    cfg.interval = SH_KIT_AURA_INTERVAL;
    cfg.buff_duration = SH_KIT_AURA_DURATION;
    cfg.include_self = true;
    cfg.strongest_only = true;
    cfg.spec.sp_recovery_flat = sp_per_sec;
    cfg.spec.value = sp_per_sec;
    cfg.filter_fn = filter_fn;
    cfg.user_ctx = user_ctx;
    return sh_kit_register_aura(rt, src_slot, &cfg);
}

int32_t sh_kit_register_reveal_aura(ShKitRuntime *rt, int32_t src_slot, double interval) {
    ShKitAuraCfg cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.key = "aura:reveal";
    cfg.target_side = SH_SIDE_ENEMY;
    cfg.area = SH_AURA_AREA_RANGE;
    cfg.interval = interval > 0.0 ? interval : 0.2;
    cfg.buff_duration = cfg.interval + 0.1;
    cfg.reveal_stealth = true;
    return sh_kit_register_aura(rt, src_slot, &cfg);
}

int32_t sh_kit_register_zone(ShKitRuntime *rt, int32_t caster_slot, const ShKitZoneCfg *cfg) {
    if (!rt || !rt->battle || !cfg || !(cfg->duration > 0.0)) return -1;
    int32_t idx = -1;
    for (int32_t i = 0; i < rt->zone_count; i++) {
        if (!rt->zones[i].active) { idx = i; break; }
    }
    if (idx < 0) {
        if (rt->zone_count >= SH_OPKIT_MAX_ZONES) return -1;
        idx = rt->zone_count++;
    }
    ShKitZone *z = &rt->zones[idx];
    memset(z, 0, sizeof(*z));
    z->active = true;
    z->caster_slot = caster_slot;
    z->caster_id = valid_slot(rt->battle, caster_slot) ? rt->battle->units[caster_slot].id : -1;
    z->x = cfg->x;
    z->y = cfg->y;
    z->radius = cfg->radius;
    z->interval = cfg->interval > 0.0 ? cfg->interval : 1.0;
    z->pulses_total = (int32_t)sh_js_round(cfg->duration / z->interval);
    if (z->pulses_total < 1) z->pulses_total = 1;
    z->stop_on_caster_death = cfg->stop_on_caster_death;
    z->on_pulse = cfg->on_pulse;
    z->on_end = cfg->on_end;
    z->user_ctx = cfg->user_ctx;

    /* Immediate first pulse (matches tier1.js makeZone immediate: true) */
    if (z->on_pulse) {
        z->on_pulse(rt->battle, z->caster_slot, z->x, z->y, z->radius, 0, z->user_ctx);
    }
    z->pulses_done = 1;
    if (z->pulses_done >= z->pulses_total) {
        z->active = false;
        if (z->on_end) z->on_end(rt->battle, z->caster_slot, z->x, z->y, z->radius, z->user_ctx);
    }
    return idx;
}

static void rt_tick_zones(ShKitRuntime *rt, double dt) {
    if (!rt || !rt->battle) return;
    ShBattle *b = rt->battle;
    for (int32_t i = 0; i < rt->zone_count; i++) {
        ShKitZone *z = &rt->zones[i];
        if (!z->active) continue;
        if (z->stop_on_caster_death) {
            if (!valid_slot(b, z->caster_slot) ||
                b->units[z->caster_slot].id != z->caster_id ||
                !sh_kit_unit_up(&b->units[z->caster_slot])) {
                z->active = false;
                if (z->on_end) z->on_end(b, z->caster_slot, z->x, z->y, z->radius, z->user_ctx);
                continue;
            }
        }
        z->acc += dt;
        int32_t guard = 0;
        while (z->active && z->acc + 1e-9 >= z->interval && guard++ < 8) {
            z->acc -= z->interval;
            if (z->on_pulse) {
                z->on_pulse(b, z->caster_slot, z->x, z->y, z->radius, z->pulses_done, z->user_ctx);
            }
            z->pulses_done++;
            if (z->pulses_done >= z->pulses_total) {
                z->active = false;
                if (z->on_end) z->on_end(b, z->caster_slot, z->x, z->y, z->radius, z->user_ctx);
            }
        }
    }
}

/* =========================================================================
 * Section E: Skill Lifecycle Helpers (All 7 Lifecycles)
 * ========================================================================= */

static ShSkillRuntime *setup_skill_common(ShKitRuntime *rt, int32_t unit_slot,
                                          ShSkillKind kind, ShSkillTrigger trigger,
                                          ShSkillSpType sp_type, double sp_cost, double init_sp,
                                          double duration, int32_t ammo_max, int32_t max_charges,
                                          const ShKitBuffSpec *skill_buff) {
    ShAllyKitData *ad = ensure_ally_data(rt, unit_slot);
    if (!ad) return NULL;

    ad->has_skill_rt = true;
    if (rt->battle && valid_slot(rt->battle, unit_slot)) {
        const ShUnit *u0 = &rt->battle->units[unit_slot];
        if (sh_kit_unit_up(u0)) {
            ad->was_alive = true;
            ad->last_stat_attacks = u0->stat_attacks;
            ad->last_stat_kills = u0->stat_kills;
        }
    }
    ad->overdrive_enabled = false;
    ad->overdrive_fired = false;
    ad->on_overdrive = NULL;
    ad->overdrive_user_data = NULL;

    ShSkillRuntime *sk = &ad->skill_rt;
    sh_skill_rt_init(sk, kind, trigger, sp_type, sp_cost, init_sp, duration, ammo_max, max_charges);

    if (skill_buff) {
        sh_kit_buff_spec_to_buff(skill_buff, "kit:skillBuff", INFINITY, unit_slot, &sk->skill_buff);
        sk->has_skill_buff = true;
        sk->buff_key_hash = 0x5C110000u ^ (uint32_t)(unit_slot + 1);
    }

    /* Disable native ShSkill on ally_ranges so our ShSkillRuntime owns skill lifecycle exclusively */
    if (rt->battle && valid_slot(rt->battle, unit_slot)) {
        ShUnit *u = &rt->battle->units[unit_slot];
        if (u->ally_idx >= 0 && rt->battle->ally_ranges) {
            rt->battle->ally_ranges[u->ally_idx].skill.enabled = false;
            u->has_skill = false;
        }
        if (kind == SH_SK_PASSIVE && sh_kit_unit_up(u)) {
            sh_skill_rt_reset(sk, rt->battle, u, -1.0);
        }
    }
    return sk;
}

ShSkillRuntime *sh_kit_setup_skill_duration(ShKitRuntime *rt, int32_t unit_slot,
                                            ShSkillTrigger trigger, ShSkillSpType sp_type,
                                            double sp_cost, double init_sp, double duration,
                                            const ShKitBuffSpec *skill_buff,
                                            ShSkillStartFn on_start, ShSkillEndFn on_end,
                                            ShSkillTickFn on_tick, void *user_data) {
    ShSkillRuntime *sk = setup_skill_common(rt, unit_slot, SH_SK_DURATION, trigger, sp_type,
                                            sp_cost, init_sp, duration > 0.0 ? duration : 10.0,
                                            0, 1, skill_buff);
    if (!sk) return NULL;
    sk->on_start = on_start;
    sk->on_end = on_end;
    sk->on_tick = on_tick;
    sk->user_data = user_data;
    return sk;
}

ShSkillRuntime *sh_kit_setup_skill_ammo(ShKitRuntime *rt, int32_t unit_slot,
                                        ShSkillTrigger trigger, ShSkillSpType sp_type,
                                        double sp_cost, double init_sp, int32_t ammo_max,
                                        const ShKitBuffSpec *skill_buff,
                                        ShSkillStartFn on_start, ShSkillEndFn on_end,
                                        ShSkillAttackFn on_attack, void *user_data) {
    ShSkillRuntime *sk = setup_skill_common(rt, unit_slot, SH_SK_AMMO, trigger, sp_type,
                                            sp_cost, init_sp, 0.0, ammo_max > 0 ? ammo_max : 1,
                                            1, skill_buff);
    if (!sk) return NULL;
    sk->on_start = on_start;
    sk->on_end = on_end;
    sk->on_attack = on_attack;
    sk->user_data = user_data;
    return sk;
}

ShSkillRuntime *sh_kit_setup_skill_charges(ShKitRuntime *rt, int32_t unit_slot,
                                           ShSkillTrigger trigger, ShSkillSpType sp_type,
                                           double sp_cost, double init_sp, int32_t max_charges,
                                           bool has_atk_override,
                                           ShSkillStartFn on_start, ShSkillEndFn on_end,
                                           ShSkillAttackFn on_attack, void *user_data) {
    ShSkillRuntime *sk = setup_skill_common(rt, unit_slot, SH_SK_INSTANT, trigger, sp_type,
                                            sp_cost, init_sp, 0.0, 0,
                                            max_charges > 1 ? max_charges : 2, NULL);
    if (!sk) return NULL;
    sk->has_attack_override = has_atk_override;
    sk->on_start = on_start;
    sk->on_end = on_end;
    sk->on_attack = on_attack;
    sk->user_data = user_data;
    return sk;
}

ShSkillRuntime *sh_kit_setup_skill_instant(ShKitRuntime *rt, int32_t unit_slot,
                                           ShSkillTrigger trigger, ShSkillSpType sp_type,
                                           double sp_cost, double init_sp,
                                           bool has_atk_override,
                                           ShSkillStartFn on_start,
                                           ShSkillAttackFn on_attack, void *user_data) {
    ShSkillRuntime *sk = setup_skill_common(rt, unit_slot, SH_SK_INSTANT, trigger, sp_type,
                                            sp_cost, init_sp, 0.0, 0, 1, NULL);
    if (!sk) return NULL;
    sk->has_attack_override = has_atk_override;
    sk->on_start = on_start;
    sk->on_attack = on_attack;
    sk->user_data = user_data;
    return sk;
}

ShSkillRuntime *sh_kit_setup_skill_toggle(ShKitRuntime *rt, int32_t unit_slot,
                                          ShSkillTrigger trigger, ShSkillSpType sp_type,
                                          double sp_cost, double init_sp,
                                          double sp_drain_per_sec,
                                          const ShKitBuffSpec *skill_buff,
                                          ShSkillStartFn on_start, ShSkillEndFn on_end,
                                          ShSkillTickFn on_tick, void *user_data) {
    ShSkillRuntime *sk = setup_skill_common(rt, unit_slot, SH_SK_TOGGLE, trigger, sp_type,
                                            sp_cost, init_sp, 0.0, 0, 1, skill_buff);
    if (!sk) return NULL;
    sk->toggle_sp_drain_per_sec = sp_drain_per_sec > 0.0 ? sp_drain_per_sec : 0.0;
    sk->on_start = on_start;
    sk->on_end = on_end;
    sk->on_tick = on_tick;
    sk->user_data = user_data;
    return sk;
}

ShSkillRuntime *sh_kit_setup_skill_passive(ShKitRuntime *rt, int32_t unit_slot,
                                           const ShKitBuffSpec *skill_buff,
                                           ShSkillStartFn on_start, ShSkillTickFn on_tick,
                                           void *user_data) {
    ShSkillRuntime *sk = setup_skill_common(rt, unit_slot, SH_SK_PASSIVE, SH_TRIG_NEVER,
                                            SH_SP_NONE, 0.0, 0.0, 0.0, 0, 1, skill_buff);
    if (!sk) return NULL;
    sk->on_start = on_start;
    sk->on_tick = on_tick;
    sk->user_data = user_data;
    if (rt->battle && valid_slot(rt->battle, unit_slot) && sh_kit_unit_up(&rt->battle->units[unit_slot])) {
        if (sk->on_start) sk->on_start(sk, rt->battle, &rt->battle->units[unit_slot], sk->user_data);
    }
    return sk;
}

ShSkillRuntime *sh_kit_setup_skill_overdrive(ShKitRuntime *rt, int32_t unit_slot,
                                             ShSkillTrigger trigger, ShSkillSpType sp_type,
                                             double sp_cost, double init_sp, double duration,
                                             const ShKitBuffSpec *skill_buff,
                                             ShSkillStartFn on_start,
                                             ShKitOverdriveFn on_overdrive,
                                             ShSkillEndFn on_end,
                                             ShSkillTickFn on_tick, void *user_data) {
    ShSkillRuntime *sk = sh_kit_setup_skill_duration(rt, unit_slot, trigger, sp_type,
                                                     sp_cost, init_sp, duration,
                                                     skill_buff, on_start, on_end, on_tick, user_data);
    if (!sk) return NULL;
    ShAllyKitData *ad = sh_kit_ally_data(rt, unit_slot);
    if (ad) {
        ad->overdrive_enabled = true;
        ad->overdrive_fired = false;
        ad->on_overdrive = on_overdrive;
        ad->overdrive_user_data = user_data;
    }
    return sk;
}

static void emit_skill_hook(ShKitRuntime *rt, ShHookEvent ev, int32_t unit_slot) {
    if (!rt || !rt->bus || !rt->battle || !sh_hooks_has(rt->bus, ev)) return;
    ShHookCtx sc;
    sh_hook_ctx_init(&sc);
    sc.unit_slot = unit_slot;
    sc.source_slot = unit_slot;
    sh_hooks_emit(rt->bus, rt->battle, ev, &sc);
}

static bool has_trigger_enemy_or_ally(const ShBattle *b, ShUnit *u, const ShSkillRuntime *sk,
                                      bool *out_has_target, bool *out_ally_low) {
    *out_has_target = false;
    *out_ally_low = false;
    if (!b || !u || !sk) return false;

    if (sk->trigger == SH_TRIG_ALLY_LOW_HP) {
        int32_t tkeys[SH_MAX_RANGE_CELLS];
        int32_t kn = sh_skill_rt_trigger_keys(sk, b, u, tkeys, SH_MAX_RANGE_CELLS);
        uint64_t bits[(SH_TILES + 63) / 64];
        memset(bits, 0, sizeof(bits));
        for (int32_t i = 0; i < kn; i++) {
            int32_t k = tkeys[i];
            if (k >= 0 && k < SH_TILES) bits[k >> 6] |= (UINT64_C(1) << (k & 63));
        }
        double thr = sk->ally_hp_threshold > 0.0 ? sk->ally_hp_threshold : 1.0;
        for (int32_t i = 0; i < b->ally_count; i++) {
            ShUnit *a = &b->units[b->ally_slots[i]];
            if (!sh_kit_unit_up(a) || a->kind == SH_KIND_DEVICE || a->player_idx != u->player_idx) continue;
            if (kn > 0 && !unit_on_key_bits(a, bits)) continue;
            const ShUnitStats *as = sh_unit_stats_fast(b, a);
            if ((as->flags & SH_FLAG_HEAL_FREE) || ((as->flags & SH_FLAG_NO_HEAL) && a->slot != u->slot)) continue;
            if (as->max_hp > 0.0 && a->hp / as->max_hp <= thr + 1e-9 && a->hp < as->max_hp - 1e-9) {
                *out_ally_low = true;
                *out_has_target = true;
                return true;
            }
        }
        return false;
    }

    if (sk->trigger == SH_TRIG_SP_FULL) {
        *out_has_target = true;
        return true;
    }

    if (sk->trigger == SH_TRIG_GDGLOW_SKILL_2) {
        for (int32_t i = 0; i < b->enemy_count; i++) {
            if (sh_kit_can_target_enemy(b, u, &b->units[b->enemy_slots[i]], true, false, false)) {
                *out_has_target = true;
                return true;
            }
        }
        return false;
    }

    int32_t tkeys[SH_MAX_RANGE_CELLS];
    int32_t kn = sh_skill_rt_trigger_keys(sk, b, u, tkeys, SH_MAX_RANGE_CELLS);
    const ShAttackProfile *prof = sh_unit_profile_ro(b, u);
    if (kn > 0) {
        uint64_t bits[(SH_TILES + 63) / 64];
        memset(bits, 0, sizeof(bits));
        for (int32_t i = 0; i < kn; i++) {
            int32_t k = tkeys[i];
            if (k >= 0 && k < SH_TILES) bits[k >> 6] |= (UINT64_C(1) << (k & 63));
        }
        bool fly_ok = prof ? prof->can_hit_fly : true;
        bool g_only = prof ? prof->ground_only : false;
        bool any_living_enemy = (sk->trigger == SH_TRIG_SKILL_RANGE);
        if (sk->trigger == SH_TRIG_CUSTOM_RANGE || sk->trigger == SH_TRIG_SKILL_RANGE) {
            fly_ok = true;
            g_only = false;
        }
        for (int32_t i = 0; i < b->enemy_count; i++) {
            const ShUnit *e = &b->units[b->enemy_slots[i]];
            if (any_living_enemy) {
                if (!e->alive || !e->deployed || e->hidden || e->kind == SH_KIND_DEVICE) continue;
            } else {
                if (!sh_kit_can_target_enemy(b, u, e, fly_ok, g_only, false)) continue;
            }
            if (unit_on_key_bits(e, bits)) {
                *out_has_target = true;
                return true;
            }
        }
        if (prof && (prof->is_heal || prof->dmg_type == SH_DMG_HEAL)) {
            for (int32_t i = 0; i < b->ally_count; i++) {
                ShUnit *a = &b->units[b->ally_slots[i]];
                if (!sh_kit_unit_up(a) || a->kind == SH_KIND_DEVICE || a->player_idx != u->player_idx) continue;
                if (!unit_on_key_bits(a, bits)) continue;
                const ShUnitStats *as = sh_unit_stats_fast(b, a);
                if ((as->flags & SH_FLAG_HEAL_FREE) || ((as->flags & SH_FLAG_NO_HEAL) && a->slot != u->slot)) continue;
                if (as->max_hp > 0.0 && a->hp < as->max_hp - 1e-9) {
                    *out_ally_low = true;
                    *out_has_target = true;
                    return true;
                }
            }
        }
    } else if (sk->trigger == SH_TRIG_SEARCH) {
        for (int32_t i = 0; i < b->enemy_count; i++) {
            if (sh_kit_can_target_enemy(b, u, &b->units[b->enemy_slots[i]], true, false, false)) {
                *out_has_target = true;
                return true;
            }
        }
    }
    return *out_has_target;
}

static void rt_tick_skills(ShKitRuntime *rt, double dt) {
    if (!rt || !rt->battle) return;
    ShBattle *b = rt->battle;

    for (int32_t i = 0; i < SH_MAX_ALLIES; i++) {
        ShAllyKitData *ad = &rt->ally_data[i];
        if (!ad->in_use || !ad->has_skill_rt) continue;
        int32_t slot = ad->unit_slot;
        if (!valid_slot(b, slot)) continue;

        ShUnit *u = &b->units[slot];
        ShOpKitState *st = &rt->states[slot];
        ShSkillRuntime *sk = &ad->skill_rt;
        bool live = sh_kit_unit_up(u);

        if (!live) {
            if (ad->was_alive) {
                ad->was_alive = false;
                if (sk->active) {
                    sh_skill_rt_end(sk, b, u, SH_SK_END_DEATH);
                    emit_skill_hook(rt, SH_HOOK_SKILL_END, slot);
                }
                ad->overdrive_fired = false;
                st->flags &= ~SH_KIT_ST_FLAG_OVERDRIVE;
            }
            continue;
        }
        if (!ad->was_alive) {
            ad->was_alive = true;
            ad->last_stat_attacks = u->stat_attacks;
            ad->last_stat_kills = u->stat_kills;
            sh_skill_rt_reset(sk, b, u, -1.0);
        }

        /* Forward native attacks to skill runtime (for SP-on-attack, ammo, pending attack) */
        if (u->stat_attacks > ad->last_stat_attacks) {
            int32_t delta = u->stat_attacks - ad->last_stat_attacks;
            ad->last_stat_attacks = u->stat_attacks;
            bool was_active = sk->active;
            for (int32_t a = 0; a < delta; a++) {
                int32_t ammo_before = (sk->active && sk->kind == SH_SK_AMMO) ? sk->ammo_left : -1;
                sh_skill_rt_on_attack(sk, b, u);
                if (ammo_before > 0 && sk->ammo_left < ammo_before) {
                    emit_skill_hook(rt, SH_HOOK_AMMO_USED, slot);
                }
            }
            if (was_active && !sk->active) {
                ad->overdrive_fired = false;
                st->flags &= ~SH_KIT_ST_FLAG_OVERDRIVE;
                emit_skill_hook(rt, SH_HOOK_SKILL_END, slot);
            }
        }

        /* Tick active skill & SP regen */
        bool was_active = sk->active;
        sh_skill_rt_tick(sk, b, u, dt);
        if (was_active && !sk->active) {
            ad->overdrive_fired = false;
            st->flags &= ~SH_KIT_ST_FLAG_OVERDRIVE;
            emit_skill_hook(rt, SH_HOOK_SKILL_END, slot);
        }

        /* Overdrive midpoint transition */
        if (ad->overdrive_enabled && sk->active && sk->overdrive && !ad->overdrive_fired) {
            ad->overdrive_fired = true;
            st->flags |= SH_KIT_ST_FLAG_OVERDRIVE;
            if (ad->on_overdrive) {
                ad->on_overdrive(sk, b, u, ad->overdrive_user_data);
            }
        }

        /* Auto-cast evaluation when ready (DEFAULT on attacking units fires on attack cadence in rt_on_before_attack) */
        if (!sk->active && sk->kind != SH_SK_PASSIVE && sk->trigger != SH_TRIG_NEVER &&
            sk->trigger != SH_TRIG_MANUAL && sk->trigger != SH_TRIG_TAKE_DAMAGE) {
            bool allow_tick_cast = true;
            if (sk->trigger == SH_TRIG_DEFAULT) {
                const ShAttackProfile *up = sh_unit_profile_ro(b, u);
                if (up && !up->no_attack && !up->no_attack_unless_skill) {
                    allow_tick_cast = false;
                }
            }
            if (allow_tick_cast) {
                bool has_tgt = false, ally_low = false;
                has_trigger_enemy_or_ally(b, u, sk, &has_tgt, &ally_low);
                if (sh_skill_rt_can_cast(sk, b, u, has_tgt, ally_low)) {
                    ad->overdrive_fired = false;
                    st->flags &= ~SH_KIT_ST_FLAG_OVERDRIVE;
                    if (sh_skill_rt_cast(sk, b, u)) {
                        emit_skill_hook(rt, SH_HOOK_SKILL_START, slot);
                        if (!sk->active && sk->kind == SH_SK_INSTANT && !sk->pending_attack) {
                            emit_skill_hook(rt, SH_HOOK_SKILL_END, slot);
                        }
                    }
                }
            }
        }
    }
}

double sh_kit_grant_sp(ShKitRuntime *rt, int32_t unit_slot, double amount, ShSpGainReason reason) {
    if (!rt || !rt->battle || !valid_slot(rt->battle, unit_slot) || !(amount > 0.0)) return 0.0;
    ShBattle *b = rt->battle;
    ShUnit *u = &b->units[unit_slot];

    ShAllyKitData *ad = sh_kit_ally_data(rt, unit_slot);
    if (ad && ad->has_skill_rt) {
        return sh_skill_rt_gain_sp(&ad->skill_rt, b, u, amount, reason);
    }
    if (u->has_skill && u->ally_idx >= 0 && b->ally_ranges) {
        ShSkill *sk = &b->ally_ranges[u->ally_idx].skill;
        bool ignore_lock = (reason == SH_SP_REASON_INIT || reason == SH_SP_REASON_IGNORE_LOCK);
        if (!sk->enabled) return 0.0;
        if (!ignore_lock && sk->active && sk->duration > 0.0) return 0.0;
        if (!ignore_lock && (sh_unit_stats_fast(b, u)->flags & SH_FLAG_NO_SP)) return 0.0;
        double before = sk->sp;
        sk->sp += amount;
        if (sk->sp > sk->sp_cost) sk->sp = sk->sp_cost;
        return sk->sp - before;
    }
    return 0.0;
}

bool sh_kit_force_end_skill(ShKitRuntime *rt, int32_t unit_slot, ShSkillEndReason reason) {
    if (!rt || !rt->battle || !valid_slot(rt->battle, unit_slot)) return false;
    ShAllyKitData *ad = sh_kit_ally_data(rt, unit_slot);
    if (!ad || !ad->has_skill_rt || !ad->skill_rt.active) return false;
    bool ok = sh_skill_rt_end(&ad->skill_rt, rt->battle, &rt->battle->units[unit_slot], reason);
    if (ok) {
        ad->overdrive_fired = false;
        rt->states[unit_slot].flags &= ~SH_KIT_ST_FLAG_OVERDRIVE;
        emit_skill_hook(rt, SH_HOOK_SKILL_END, unit_slot);
    }
    return ok;
}

bool sh_kit_consume_ammo(ShKitRuntime *rt, int32_t unit_slot) {
    if (!rt || !rt->battle || !valid_slot(rt->battle, unit_slot)) return false;
    ShAllyKitData *ad = sh_kit_ally_data(rt, unit_slot);
    if (!ad || !ad->has_skill_rt) return false;
    bool was_active = ad->skill_rt.active;
    bool ok = sh_skill_rt_consume_ammo(&ad->skill_rt, rt->battle, &rt->battle->units[unit_slot]);
    if (ok) {
        emit_skill_hook(rt, SH_HOOK_AMMO_USED, unit_slot);
    }
    if (ok && was_active && !ad->skill_rt.active) {
        ad->overdrive_fired = false;
        rt->states[unit_slot].flags &= ~SH_KIT_ST_FLAG_OVERDRIVE;
        emit_skill_hook(rt, SH_HOOK_SKILL_END, unit_slot);
    }
    return ok;
}

bool sh_kit_skill_active(const ShKitRuntime *rt, int32_t unit_slot) {
    if (!rt || unit_slot < 0 || unit_slot >= SH_MAX_UNITS) return false;
    int16_t idx = rt->states[unit_slot].ally_data_idx;
    if (idx >= 0 && idx < SH_MAX_ALLIES && rt->ally_data[idx].in_use && rt->ally_data[idx].has_skill_rt) {
        return rt->ally_data[idx].skill_rt.active && rt->ally_data[idx].skill_rt.kind != SH_SK_PASSIVE;
    }
    if (rt->battle && valid_slot(rt->battle, unit_slot)) {
        const ShUnit *u = &rt->battle->units[unit_slot];
        if (u->has_skill && u->ally_idx >= 0 && rt->battle->ally_ranges) {
            return rt->battle->ally_ranges[u->ally_idx].skill.active;
        }
    }
    return false;
}

bool sh_kit_skill_overdrive(const ShKitRuntime *rt, int32_t unit_slot) {
    if (!rt || unit_slot < 0 || unit_slot >= SH_MAX_UNITS) return false;
    int16_t idx = rt->states[unit_slot].ally_data_idx;
    if (idx >= 0 && idx < SH_MAX_ALLIES && rt->ally_data[idx].in_use && rt->ally_data[idx].has_skill_rt) {
        return rt->ally_data[idx].skill_rt.active && rt->ally_data[idx].skill_rt.overdrive;
    }
    return false;
}

ShSkillRuntime *sh_kit_skill_rt(ShKitRuntime *rt, int32_t unit_slot) {
    ShAllyKitData *ad = sh_kit_ally_data(rt, unit_slot);
    return (ad && ad->has_skill_rt) ? &ad->skill_rt : NULL;
}

void sh_kit_add_dp(ShBattle *b, int32_t unit_slot, double amount) {
    if (!b || !valid_slot(b, unit_slot) || !(amount > 0.0) || !isfinite(amount)) return;
    int32_t pidx = b->units[unit_slot].player_idx;
    if (pidx < 0 || pidx >= b->player_count) return;
    b->players[pidx].dp += amount;
    if (b->cfg.dp_max > 0.0 && b->players[pidx].dp > b->cfg.dp_max) {
        b->players[pidx].dp = b->cfg.dp_max;
    }
}

void sh_kit_begin_dp_gen(ShKitRuntime *rt, int32_t unit_slot,
                         double interval, int32_t packets, double per_packet) {
    ShAllyKitData *ad = ensure_ally_data(rt, unit_slot);
    if (!ad) return;
    ad->dp_gen.active = (packets > 0 && per_packet > 0.0);
    ad->dp_gen.acc = 0.0;
    ad->dp_gen.interval = interval > 0.05 ? interval : 0.05;
    ad->dp_gen.got = 0;
    ad->dp_gen.packets = packets;
    ad->dp_gen.per_packet = per_packet;
}

void sh_kit_tick_dp_gen(ShKitRuntime *rt, ShBattle *b, int32_t unit_slot, double dt) {
    ShAllyKitData *ad = sh_kit_ally_data(rt, unit_slot);
    if (!ad || !ad->dp_gen.active) return;
    ad->dp_gen.acc += dt;
    int32_t guard = 0;
    while (ad->dp_gen.acc + 1e-9 >= ad->dp_gen.interval &&
           ad->dp_gen.got < ad->dp_gen.packets && guard++ < 64) {
        ad->dp_gen.acc -= ad->dp_gen.interval;
        ad->dp_gen.got++;
        sh_kit_add_dp(b, unit_slot, ad->dp_gen.per_packet);
    }
}

void sh_kit_end_dp_gen(ShKitRuntime *rt, ShBattle *b, int32_t unit_slot, ShSkillEndReason reason) {
    ShAllyKitData *ad = sh_kit_ally_data(rt, unit_slot);
    if (!ad || !ad->dp_gen.active) return;
    if (reason == SH_SK_END_DURATION && ad->dp_gen.got < ad->dp_gen.packets) {
        int32_t rem = ad->dp_gen.packets - ad->dp_gen.got;
        sh_kit_add_dp(b, unit_slot, (double)rem * ad->dp_gen.per_packet);
    }
    ad->dp_gen.active = false;
}

/* =========================================================================
 * Section F: Summon, Token, Clone & Trap Helpers
 * ========================================================================= */

bool sh_kit_free_tile_around(const ShBattle *b, const ShUnit *u,
                             bool ranged, bool ground_passable,
                             int32_t *out_r, int32_t *out_c) {
    if (!b || !u || !out_r || !out_c) return false;
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g) return false;
    static const int32_t k_order[8][2] = {
        {0, 1}, {1, 1}, {-1, 1}, {1, 0}, {-1, 0}, {0, -1}, {1, -1}, {-1, -1}
    };
    for (int32_t i = 0; i < 8; i++) {
        int32_t rr = 0, rc = 0;
        sh_rotate_offset(k_order[i][0], k_order[i][1], (ShDir)u->dir, &rr, &rc);
        int32_t r = u->tile_r + rr;
        int32_t c = u->tile_c + rc;
        if (!sh_grid_in_rect(g, r, c) || tile_reserved_check(b, r, c)) continue;
        if (!sh_grid_can_stand(g, r, c, ranged)) continue;
        if (ground_passable && !sh_grid_ground_passable(g, r, c, true)) continue;
        *out_r = r;
        *out_c = c;
        return true;
    }
    return false;
}

int32_t sh_kit_spawn_token(ShKitRuntime *rt, int32_t owner_slot,
                           const char *token_id, int32_t r, int32_t c,
                           ShDir dir, const ShTokenSpec *opt_spec) {
    if (!rt || !rt->battle || !valid_slot(rt->battle, owner_slot)) return -1;
    ShBattle *b = rt->battle;
    const ShUnit *owner = &b->units[owner_slot];

    ShTokenSpec spec;
    if (opt_spec) {
        spec = *opt_spec;
    } else if (token_id && sh_token_spec_from_official_id(&spec, token_id)) {
        /* populated from official 22-archetype table */
    } else {
        sh_token_spec_init(&spec, SH_TOK_SUMMON_MELEE);
        if (token_id) copy_str(spec.token_id, sizeof(spec.token_id), token_id);
    }

    int32_t sr = r, sc = c;
    if (sr < 0 || sc < 0) {
        bool ranged = !spec.ground;
        bool gpass = spec.ground && !spec.flying;
        if (!sh_kit_free_tile_around(b, owner, ranged, gpass, &sr, &sc)) {
            if (!sh_kit_best_free_tile(b, owner->tile_r, owner->tile_c, ranged, gpass, false, 4, &sr, &sc)) {
                return -1;
            }
        }
    }

    int32_t tslot = sh_token_spawn(&rt->tokens, b, owner_slot, owner->player_idx, sr, sc, dir, &spec);
    if (tslot >= 0) {
        ShOpKitState *ost = sh_kit_state(rt, owner_slot);
        if (ost) {
            sh_kit_prune_linked(b, ost);
            sh_kit_link_unit(ost, tslot);
        }
    }
    return tslot;
}

int32_t sh_kit_spawn_mine(ShKitRuntime *rt, int32_t owner_slot,
                          int32_t r, int32_t c,
                          double atk_scale, ShDmgType dmg_type, double blast_radius,
                          ShStatusId status, double status_dur,
                          double fragile_val, double fragile_dur) {
    if (!rt || !rt->battle || !valid_slot(rt->battle, owner_slot)) return -1;
    ShTokenSpec spec;
    sh_token_spec_init(&spec, SH_TOK_MINE_TRAP);
    spec.trap_atk_scale = atk_scale > 0.0 ? atk_scale : 2.0;
    spec.trap_dmg_type = dmg_type;
    spec.trap_blast_radius = blast_radius > 0.0 ? blast_radius : 1.25;
    spec.trap_status = status;
    spec.trap_status_dur = status_dur;
    spec.trap_fragile_val = fragile_val;
    spec.trap_fragile_dur = fragile_dur;
    return sh_kit_spawn_token(rt, owner_slot, "kit:mine", r, c,
                              (ShDir)rt->battle->units[owner_slot].dir, &spec);
}

int32_t sh_kit_spawn_drone(ShKitRuntime *rt, int32_t owner_slot,
                           int32_t r, int32_t c,
                           bool is_heal_drone, double life_sec,
                           double atk_or_heal, double radius, double period) {
    if (!rt || !rt->battle || !valid_slot(rt->battle, owner_slot)) return -1;
    ShTokenSpec spec;
    if (is_heal_drone) {
        sh_token_spec_init(&spec, SH_TOK_HEAL_DRONE);
        spec.life_sec = life_sec > 0.0 ? life_sec : 10.0;
        spec.heal_amount = atk_or_heal > 0.0 ? atk_or_heal : 200.0;
        spec.aura_radius = radius > 0.0 ? radius : 1.5;
        spec.aura_period = period > 0.0 ? period : 0.5;
    } else {
        sh_token_spec_init(&spec, SH_TOK_TURRET_SUMMON);
        spec.life_sec = life_sec > 0.0 ? life_sec : 0.0;
        if (atk_or_heal > 0.0) {
            spec.copy_owner_stats = false;
            spec.base.atk = atk_or_heal;
        }
        spec.aura_radius = radius;
        spec.aura_period = period > 0.0 ? period : 0.5;
    }
    return sh_kit_spawn_token(rt, owner_slot, is_heal_drone ? "kit:heal_drone" : "kit:drone",
                              r, c, (ShDir)rt->battle->units[owner_slot].dir, &spec);
}

int32_t sh_kit_despawn_tokens(ShKitRuntime *rt, int32_t owner_slot,
                              ShTokenArchetype archetype_filter) {
    if (!rt || !rt->battle) return 0;
    int32_t removed = 0;
    for (int32_t i = 0; i < SH_MAX_TOKENS; i++) {
        ShTokenRuntime *tr = &rt->tokens.slots[i];
        if (!tr->active || tr->owner_slot != owner_slot) continue;
        if (archetype_filter != SH_TOK_NONE && tr->spec.archetype != archetype_filter) continue;
        if (sh_token_retreat(&rt->tokens, rt->battle, tr->unit_slot, true)) {
            removed++;
            ShOpKitState *ost = sh_kit_state(rt, owner_slot);
            if (ost) sh_kit_unlink_unit(ost, tr->unit_slot);
        }
    }
    return removed;
}

int32_t sh_kit_count_tokens(const ShKitRuntime *rt, int32_t owner_slot,
                            ShTokenArchetype archetype_filter) {
    if (!rt) return 0;
    return sh_token_count_active(&rt->tokens, owner_slot, archetype_filter);
}

bool sh_kit_retreat_self(ShKitRuntime *rt, ShBattle *b, int32_t unit_slot,
                         double respawn_mul_override) {
    if (!b || !valid_slot(b, unit_slot)) return false;
    ShUnit *u = &b->units[unit_slot];
    if (!u->alive || !u->deployed) return false;

    if (rt) {
        sh_kit_force_end_skill(rt, unit_slot, SH_SK_END_WITHDRAWN);
    }

    sh_battle_kill_unit(b, unit_slot, -1);

    if (u->kind == SH_KIND_OP && isfinite(respawn_mul_override) && respawn_mul_override >= 0.0) {
        const ShUnitBase *ub = sh_unit_base_ro(b, u);
        double base_rt = ub ? ub->respawn_time : 0.0;
        u->respawn_at = b->time + base_rt * respawn_mul_override;
    }

    if (rt) {
        sh_tokens_on_owner_death(&rt->tokens, b, unit_slot);
    }

    if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_DEATH)) {
        ShHookCtx dc;
        sh_hook_ctx_init(&dc);
        dc.unit_slot = unit_slot;
        dc.source_slot = -1;
        sh_hooks_emit(b->hooks, b, SH_HOOK_DEATH, &dc);
    }
    return true;
}

/* Summoner Deck */
int32_t sh_kit_summon_deck_init(ShKitRuntime *rt, int32_t owner_slot,
                                const char *token_id, int32_t start_held,
                                int32_t charge_on_deploy, int32_t cap,
                                int32_t max_deployed) {
    if (!rt || !rt->battle || !valid_slot(rt->battle, owner_slot)) return -1;
    if (rt->deck_count >= SH_OPKIT_MAX_DECKS) return -1;
    int32_t idx = rt->deck_count++;
    ShSummonDeck *dk = &rt->decks[idx];
    memset(dk, 0, sizeof(*dk));
    dk->active = true;
    dk->owner_slot = owner_slot;
    dk->owner_id = rt->battle->units[owner_slot].id;
    copy_str(dk->token_id, sizeof(dk->token_id), token_id ? token_id : "");
    dk->cap = cap > 0 ? cap : 5;
    dk->held = start_held > 0 ? (start_held < dk->cap ? start_held : dk->cap) : 0;
    dk->charge = charge_on_deploy > 0 ? charge_on_deploy : 0;
    dk->max_deployed = max_deployed > 0 ? max_deployed : 3;
    return idx;
}

int32_t sh_kit_summon_deck_gain(ShKitRuntime *rt, int32_t deck_idx, int32_t n) {
    if (!rt || deck_idx < 0 || deck_idx >= rt->deck_count || n <= 0) return 0;
    ShSummonDeck *dk = &rt->decks[deck_idx];
    if (!dk->active) return 0;
    dk->held += n;
    if (dk->held > dk->cap) dk->held = dk->cap;
    return dk->held;
}

bool sh_kit_summon_deck_recall(ShKitRuntime *rt, int32_t deck_idx, int32_t token_slot) {
    if (!rt || !rt->battle || deck_idx < 0 || deck_idx >= rt->deck_count) return false;
    ShSummonDeck *dk = &rt->decks[deck_idx];
    if (!dk->active || !valid_slot(rt->battle, token_slot)) return false;
    if (!sh_kit_unit_up(&rt->battle->units[token_slot])) return false;
    sh_kit_summon_deck_gain(rt, deck_idx, 1);
    return sh_token_retreat(&rt->tokens, rt->battle, token_slot, true);
}

int32_t sh_kit_summon_deck_standing(const ShKitRuntime *rt, int32_t deck_idx) {
    if (!rt || deck_idx < 0 || deck_idx >= rt->deck_count) return 0;
    const ShSummonDeck *dk = &rt->decks[deck_idx];
    if (!dk->active) return 0;
    return sh_token_count_active(&rt->tokens, dk->owner_slot, SH_TOK_NONE);
}

static void rt_tick_decks(ShKitRuntime *rt, double dt) {
    if (!rt || !rt->battle) return;
    for (int32_t i = 0; i < rt->deck_count; i++) {
        ShSummonDeck *dk = &rt->decks[i];
        if (!dk->active) continue;
        dk->retry_acc += dt;
        if (dk->retry_acc + 1e-9 < SH_KIT_DECK_RETRY) continue;
        dk->retry_acc = 0.0;
        if (!valid_slot(rt->battle, dk->owner_slot)) continue;
        if (!sh_kit_unit_up(&rt->battle->units[dk->owner_slot])) continue;
        if (dk->held <= 0) continue;
        if (sh_kit_summon_deck_standing(rt, i) >= dk->max_deployed) continue;
        /* Deck is ready; auto-deploy is driven when kits request or on spawn */
    }
}

/* =========================================================================
 * Section G: Displacement & Movement Helpers
 * ========================================================================= */

double sh_kit_push_from(ShBattle *b, int32_t src_slot, int32_t dst_slot,
                        double from_x, double from_y,
                        int32_t strength, bool directional, bool effect) {
    if (!valid_slot(b, dst_slot)) return 0.0;
    ShDisplaceOpts opts;
    memset(&opts, 0, sizeof(opts));
    opts.mode = SH_DISPLACE_PUSH;
    opts.strength = strength;
    opts.has_from = true;
    opts.from_x = from_x;
    opts.from_y = from_y;
    opts.effect = effect;
    if (directional && valid_slot(b, src_slot)) {
        int32_t dr = 0, dc = 0;
        sh_dir_vec((ShDir)b->units[src_slot].dir, &dr, &dc);
        opts.has_dir = true;
        opts.dir_x = (double)dc;
        opts.dir_y = (double)dr;
    }
    return sh_displace_unit(b, src_slot, dst_slot, &opts);
}

double sh_kit_pull_to_front(ShBattle *b, int32_t src_slot, int32_t dst_slot, int32_t strength) {
    return sh_pull_to_front(b, src_slot, dst_slot, strength);
}

double sh_kit_pull_toward_point(ShBattle *b, int32_t src_slot, int32_t dst_slot,
                                double to_x, double to_y,
                                int32_t strength, double stop_radius) {
    if (!valid_slot(b, dst_slot)) return 0.0;
    ShDisplaceOpts opts;
    memset(&opts, 0, sizeof(opts));
    opts.mode = SH_DISPLACE_PULL;
    opts.strength = strength;
    opts.has_to = true;
    opts.to_x = to_x;
    opts.to_y = to_y;
    opts.has_center = true;
    opts.center_x = to_x;
    opts.center_y = to_y;
    opts.has_stop_radius = true;
    opts.stop_radius = stop_radius > 0.0 ? stop_radius : SH_PULL_STOP_RADIUS;
    return sh_displace_unit(b, src_slot, dst_slot, &opts);
}

static ShKitFearEntry *find_or_alloc_fear(ShKitRuntime *rt, int32_t unit_slot, int32_t unit_id) {
    if (!rt) return NULL;
    int32_t free_idx = -1;
    for (int32_t i = 0; i < rt->fear_count; i++) {
        if (rt->fears[i].active && rt->fears[i].unit_slot == unit_slot && rt->fears[i].unit_id == unit_id) {
            return &rt->fears[i];
        }
        if (free_idx < 0 && !rt->fears[i].active) free_idx = i;
    }
    if (free_idx < 0) {
        if (rt->fear_count >= SH_OPKIT_MAX_FEAR_TRACK) return NULL;
        free_idx = rt->fear_count++;
    }
    ShKitFearEntry *fe = &rt->fears[free_idx];
    memset(fe, 0, sizeof(*fe));
    fe->active = true;
    fe->unit_slot = unit_slot;
    fe->unit_id = unit_id;
    sh_fear_state_init(&fe->fs);
    return fe;
}

bool sh_kit_apply_fear(ShKitRuntime *rt, ShBattle *b, int32_t src_slot, int32_t dst_slot,
                       double duration, bool self_fear) {
    if (!b || !valid_slot(b, dst_slot) || !(duration > 0.0)) return false;
    ShUnit *e = &b->units[dst_slot];
    if (!e->alive) return false;
    if (!sh_kit_apply_status(b, dst_slot, src_slot, SH_STATUS_FEAR, duration, 0.0)) return false;

    if (rt) {
        ShKitBuffSpec hold;
        memset(&hold, 0, sizeof(hold));
        hold.flags = SH_FLAG_NO_MOVE;
        hold.refresh = SH_REFRESH_EXTEND;
        sh_kit_add_timed_buff(b, dst_slot, src_slot, "kit:fearRouteHold", duration, &hold);

        ShKitFearEntry *fe = find_or_alloc_fear(rt, dst_slot, e->id);
        if (fe) {
            if (!self_fear && valid_slot(b, src_slot)) {
                sh_fear_stamp_unit(b, e, &fe->fs, &b->units[src_slot]);
            } else {
                sh_fear_stamp(b, e, &fe->fs, e->x, e->y, true);
            }
        }
    }
    return true;
}

bool sh_kit_apply_attract(ShKitRuntime *rt, ShBattle *b, int32_t src_slot, int32_t dst_slot,
                          int32_t target_r, int32_t target_c, double duration) {
    if (!b || !valid_slot(b, dst_slot) || !(duration > 0.0)) return false;
    ShUnit *e = &b->units[dst_slot];
    if (!e->alive) return false;
    if (!sh_kit_apply_status(b, dst_slot, src_slot, SH_STATUS_ATTRACT, duration, 0.0)) return false;

    if (rt) {
        ShKitBuffSpec hold;
        memset(&hold, 0, sizeof(hold));
        hold.flags = SH_FLAG_NO_MOVE;
        hold.refresh = SH_REFRESH_EXTEND;
        sh_kit_add_timed_buff(b, dst_slot, src_slot, "kit:fearRouteHold", duration, &hold);

        ShKitFearEntry *fe = find_or_alloc_fear(rt, dst_slot, e->id);
        if (fe) {
            sh_attract_set(&fe->fs, target_r, target_c);
        }
    }
    return true;
}

static void rt_tick_fears(ShKitRuntime *rt, double dt) {
    if (!rt || !rt->battle) return;
    ShBattle *b = rt->battle;
    for (int32_t i = 0; i < rt->fear_count; i++) {
        ShKitFearEntry *fe = &rt->fears[i];
        if (!fe->active) continue;
        if (!valid_slot(b, fe->unit_slot) ||
            b->units[fe->unit_slot].id != fe->unit_id ||
            !b->units[fe->unit_slot].alive) {
            fe->active = false;
            continue;
        }
        ShUnit *e = &b->units[fe->unit_slot];
        uint64_t fl = sh_unit_stats_fast(b, e)->flags;
        uint64_t immob = SH_FLAG_STUN | SH_FLAG_FREEZE | SH_FLAG_SLEEP | SH_FLAG_BIND | SH_FLAG_GROUNDBIND;
        if (fl & SH_FLAG_FEAR) {
            if (!(fl & immob)) sh_fear_step(b, e, &fe->fs, dt);
        } else if (fl & SH_FLAG_ATTRACT) {
            if (!(fl & immob)) sh_attract_step(b, e, &fe->fs, dt);
        } else {
            sh_kit_remove_buff_tag(b, fe->unit_slot, "kit:fearRouteHold");
            if (fe->fs.active) sh_fear_end(b, e, &fe->fs);
            if (fe->fs.has_attract) sh_attract_end(b, e, &fe->fs);
            fe->active = false;
        }
    }
}

/* =========================================================================
 * Section H: Trait Modifiers (traitMods.js + Full Trait Modifier Catalog)
 * ========================================================================= */

static void strip_markup_text(const char *src, char *dst, size_t cap) {
    if (!dst || cap == 0) return;
    dst[0] = '\0';
    if (!src) return;
    size_t w = 0;
    bool in_tag = false;
    for (const char *p = src; *p && w + 1 < cap; p++) {
        if (*p == '<') { in_tag = true; continue; }
        if (*p == '>') { in_tag = false; continue; }
        if (!in_tag) dst[w++] = *p;
    }
    dst[w] = '\0';
}

static const char *find_last_substr(const char *hay, const char *needle) {
    if (!hay || !needle || !needle[0]) return NULL;
    const char *last = NULL;
    const char *p = hay;
    while ((p = strstr(p, needle)) != NULL) {
        last = p;
        p++;
    }
    return last;
}

bool sh_trait_parse_aspd_rule(const char *trait_desc,
                              const ShBlackboard *trait_bb,
                              const ShBlackboard *module_bb,
                              ShTraitAspdRule *out_rule) {
    if (!out_rule) return false;
    memset(out_rule, 0, sizeof(*out_rule));

    double val = NAN;
    if (trait_bb) val = sh_kit_bb_lookup(trait_bb, "attack_speed", NAN);
    if (isnan(val) && module_bb) val = sh_kit_bb_lookup(module_bb, "attack_speed", NAN);
    if (isnan(val) || val == 0.0) {
        out_rule->reason = SH_TRAIT_REASON_NONE;
        return false;
    }
    out_rule->value = val;

    if (!trait_desc || !trait_desc[0]) {
        out_rule->reason = SH_TRAIT_REASON_NO_TEXT;
        return false;
    }

    char plain[512];
    strip_markup_text(trait_desc, plain, sizeof(plain));

    /* Find clause before last "攻击速度" (UTF-8) */
    static const char k_aspd_utf8[] = "\xe6\x94\xbb\xe5\x87\xbb\xe9\x80\x9f\xe5\xba\xa6";
    const char *pos = find_last_substr(plain, k_aspd_utf8);
    if (!pos || pos == plain) {
        out_rule->reason = SH_TRAIT_REASON_NO_TEXT;
        return false;
    }

    char clause[512];
    size_t clen = (size_t)(pos - plain);
    if (clen >= sizeof(clause)) clen = sizeof(clause) - 1;
    memcpy(clause, plain, clen);
    clause[clen] = '\0';

    /* Match REA-Y crowdInRange: "攻击范围内存在" or "攻击范围内有" + "敌人" */
    static const char k_in_range_exist[] = "\xe6\x94\xbb\xe5\x87\xbb\xe8\x8c\x83\xe5\x9b\xb4\xe5\x86\x85\xe5\xad\x98\xe5\x9c\xa8";
    static const char k_in_range_has[]   = "\xe6\x94\xbb\xe5\x87\xbb\xe8\x8c\x83\xe5\x9b\xb4\xe5\x86\x85\xe6\x9c\x89";
    static const char k_enemy_utf8[]     = "\xe6\x95\x8c\xe4\xba\xba";
    static const char k_exist_utf8[]     = "\xe5\xad\x98\xe5\x9c\xa8";

    if ((strstr(clause, k_in_range_exist) || strstr(clause, k_in_range_has)) &&
        strstr(clause, k_enemy_utf8)) {
        int32_t need = 2;
        const char *ep = strstr(clause, k_exist_utf8);
        if (ep) {
            ep += strlen(k_exist_utf8);
            while (*ep == ' ') ep++;
            if (*ep >= '0' && *ep <= '9') {
                int32_t parsed = (int32_t)strtol(ep, NULL, 10);
                if (parsed >= 1) need = parsed;
            }
        }
        out_rule->cond = SH_TRAIT_COND_CROWD_IN_RANGE;
        out_rule->min_count = need;
        out_rule->reason = SH_TRAIT_REASON_OK;
        return true;
    }

    /* MODE_SPECIFIC: "在集成战略中" */
    static const char k_is_mode[] = "\xe5\x9c\xa8\xe9\x9b\x86\xe6\x88\x90\xe6\x88\x98\xe7\x95\xa5\xe4\xb8\xad";
    if (strstr(clause, k_is_mode)) {
        out_rule->reason = SH_TRAIT_REASON_MODE_SPECIFIC;
        return false;
    }

    /* KIT_OWNED closed list from traitMods.js */
    static const char *const k_kit_owned[7] = {
        "\xe8\xa2\xab\xe5\x87\xbb\xe5\x80\x92\xe6\x97\xb6\xe4\xb8\x8d\xe6\x92\xa4\xe9\x80\x80", /* 被击倒时不撤退 */
        "\xe6\x9c\xaa\xe9\x98\xbb\xe6\x8c\xa1\xe6\x95\x8c\xe4\xba\xba\xe6\x97\xb6",             /* 未阻挡敌人时 */
        "\xe4\xb8\x8d\xe9\x98\xbb\xe6\x8c\xa1\xe6\x95\x8c\xe4\xba\xba\xe6\x97\xb6",             /* 不阻挡敌人时 */
        "\xe7\x94\x9f\xe5\x91\xbd\xe5\x80\xbc\xe9\xab\x98\xe4\xba\x8e",                         /* 生命值高于 */
        "\xe5\xad\x98\xe5\x9c\xa8\xe5\x9c\xb0\xe9\x9d\xa2\xe6\x95\x8c\xe4\xba\xba",             /* 存在地面敌人 */
        "\xe5\x8f\x97\xe5\x88\xb0\xe5\x85\x83\xe7\xb4\xa0\xe6\x8d\x9f\xe4\xbc\xa4\xe7\x9a\x84\xe5\x8f\x8b\xe6\x96\xb9\xe5\x8d\x95\xe4\xbd\x8d", /* 受到元素损伤的友方单位 */
        "\xe6\x8b\xa5\xe6\x9c\x89\xe5\xb7\xb2\xe5\x82\xa8\xe5\xad\x98\xe7\x9a\x84\xe6\x94\xbb\xe5\x87\xbb\xe8\x83\xbd\xe9\x87\x8f\xe6\x97\xb6"  /* 拥有已储存的攻击能量时 */
    };
    for (int32_t i = 0; i < 7; i++) {
        if (strstr(clause, k_kit_owned[i])) {
            out_rule->reason = SH_TRAIT_REASON_KIT_OWNED;
            return false;
        }
    }

    out_rule->reason = SH_TRAIT_REASON_UNKNOWN;
    return false;
}

int32_t sh_trait_install_aspd_rule(ShKitRuntime *rt, int32_t unit_slot,
                                   const ShTraitAspdRule *rule) {
    if (!rt || !rule || rule->reason != SH_TRAIT_REASON_OK || rule->cond != SH_TRAIT_COND_CROWD_IN_RANGE) {
        return -1;
    }
    ShTraitModSpec spec;
    memset(&spec, 0, sizeof(spec));
    spec.kind = SH_TRAIT_MOD_CROWD_ASPD;
    spec.value = rule->value;
    spec.count = rule->min_count > 0 ? rule->min_count : 2;
    return sh_kit_install_trait_mod(rt, unit_slot, &spec);
}

int32_t sh_kit_install_trait_mod(ShKitRuntime *rt, int32_t unit_slot,
                                 const ShTraitModSpec *spec) {
    if (!rt || !rt->battle || !spec || spec->kind == SH_TRAIT_MOD_NONE || !valid_slot(rt->battle, unit_slot)) {
        return -1;
    }
    ShBattle *b = rt->battle;
    ShUnit *u = &b->units[unit_slot];

    /* Immediate one-shot range expansion */
    if (spec->kind == SH_TRAIT_MOD_RANGE_EXPAND) {
        if (spec->custom_range_rc && spec->custom_range_count > 0 && u->ally_idx >= 0 && b->ally_ranges) {
            ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
            int32_t cnt = spec->custom_range_count > SH_MAX_RANGE_CELLS ? SH_MAX_RANGE_CELLS : spec->custom_range_count;
            ar->rel_range_count = (int16_t)cnt;
            for (int32_t i = 0; i < cnt * 2; i++) {
                ar->rel_range_rc[i] = (int8_t)spec->custom_range_rc[i];
            }
            sh_unit_refresh_range(b, u);
        } else if (spec->count > 0) {
            ShKitBuffSpec bs;
            memset(&bs, 0, sizeof(bs));
            bs.range_extend = (double)spec->count;
            bs.persist = true;
            sh_kit_add_buff(b, unit_slot, unit_slot, "trait:rangeExpand", &bs);
        }
    }

    int32_t idx = -1;
    for (int32_t i = 0; i < rt->trait_mod_count; i++) {
        if (!rt->trait_mods[i].active) { idx = i; break; }
    }
    if (idx < 0) {
        if (rt->trait_mod_count >= SH_OPKIT_MAX_TRAIT_MODS) return -1;
        idx = rt->trait_mod_count++;
    }
    ShTraitModInst *tm = &rt->trait_mods[idx];
    memset(tm, 0, sizeof(*tm));
    tm->active = true;
    tm->unit_slot = unit_slot;
    tm->unit_id = u->id;
    tm->spec = *spec;
    tm->buff_key_hash = (spec->kind == SH_TRAIT_MOD_CROWD_ASPD)
        ? sh_key_hash("trait:attack_speed")
        : (0x7A170000u ^ ((uint32_t)spec->kind << 8) ^ (uint32_t)(idx + 1));

    rt_tick_trait_mods(rt, 0.0);
    return idx;
}

void sh_kit_remove_trait_mods_of(ShKitRuntime *rt, int32_t unit_slot) {
    if (!rt) return;
    for (int32_t i = 0; i < rt->trait_mod_count; i++) {
        ShTraitModInst *tm = &rt->trait_mods[i];
        if (!tm->active || tm->unit_slot != unit_slot) continue;
        if (rt->battle && valid_slot(rt->battle, unit_slot)) {
            sh_kit_remove_buff_hash(rt->battle, unit_slot, tm->buff_key_hash);
        }
        tm->active = false;
    }
}

static void rt_tick_trait_mods(ShKitRuntime *rt, double dt) {
    if (!rt || !rt->battle) return;
    ShBattle *b = rt->battle;

    for (int32_t i = 0; i < rt->trait_mod_count; i++) {
        ShTraitModInst *tm = &rt->trait_mods[i];
        if (!tm->active) continue;
        if (!valid_slot(b, tm->unit_slot) || b->units[tm->unit_slot].id != tm->unit_id) {
            tm->active = false;
            continue;
        }
        ShUnit *u = &b->units[tm->unit_slot];
        bool live = sh_kit_unit_up(u);

        switch (tm->spec.kind) {
            case SH_TRAIT_MOD_CROWD_ASPD:
            case SH_TRAIT_MOD_GROUND_ASPD:
            case SH_TRAIT_MOD_UNBLOCKED_ASPD:
            case SH_TRAIT_MOD_HIGH_HP_ASPD: {
                bool want = false;
                if (live) {
                    if (tm->spec.kind == SH_TRAIT_MOD_CROWD_ASPD) {
                        const ShAttackProfile *p = sh_unit_profile_ro(b, u);
                        int32_t foes[SH_MAX_ENEMIES];
                        int32_t n = sh_kit_enemies_in_range(b, tm->unit_slot, NULL, 0,
                                                            p ? p->can_hit_fly : true,
                                                            p ? p->ground_only : false,
                                                            false, foes, SH_MAX_ENEMIES);
                        want = n >= (tm->spec.count > 0 ? tm->spec.count : 2);
                    } else if (tm->spec.kind == SH_TRAIT_MOD_GROUND_ASPD) {
                        int32_t foes[SH_MAX_ENEMIES];
                        int32_t n = sh_kit_enemies_in_range(b, tm->unit_slot, NULL, 0,
                                                            false, true, false, foes, SH_MAX_ENEMIES);
                        want = n >= (tm->spec.count > 0 ? tm->spec.count : 1);
                    } else if (tm->spec.kind == SH_TRAIT_MOD_UNBLOCKED_ASPD) {
                        want = (u->blocking_count == 0);
                    } else if (tm->spec.kind == SH_TRAIT_MOD_HIGH_HP_ASPD) {
                        const ShUnitStats *us = sh_unit_stats_fast(b, u);
                        double thr = tm->spec.secondary > 0.0 ? tm->spec.secondary : 0.5;
                        want = (us->max_hp > 0.0 && (u->hp / us->max_hp) > thr);
                    }
                }
                int32_t bidx = sh_unit_find_buff(b, u, tm->buff_key_hash);
                if (want && bidx < 0) {
                    ShBuff bf;
                    memset(&bf, 0, sizeof(bf));
                    bf.key_hash = tm->buff_key_hash;
                    bf.source_uid = tm->unit_slot;
                    bf.duration = INFINITY;
                    bf.stacks = 1;
                    bf.max_stacks = 1;
                    bf.refresh = SH_REFRESH_KEEP;
                    bf.add_mask = (1u << SH_ADD_ASPD);
                    bf.add_vals[SH_ADD_ASPD] = tm->spec.value;
                    sh_unit_add_buff(b, u, &bf);
                } else if (!want && bidx >= 0) {
                    sh_unit_remove_buff_idx(b, u, bidx);
                }
                break;
            }
            case SH_TRAIT_MOD_BURST_SP_UP: {
                tm->acc += dt;
                if (dt > 0.0 && tm->acc + 1e-9 < SH_KIT_AURA_INTERVAL) break;
                tm->acc = 0.0;
                if (!live) break;
                int32_t foes[SH_MAX_ENEMIES];
                int32_t n = sh_kit_enemies_in_range(b, tm->unit_slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
                bool has_burst = false;
                for (int32_t k = 0; k < n; k++) {
                    if (sh_unit_stats_fast(b, &b->units[foes[k]])->flags & SH_FLAG_BURST_LOCK) {
                        has_burst = true;
                        break;
                    }
                }
                if (has_burst && tm->spec.value > 0.0) {
                    ShBuff bf;
                    memset(&bf, 0, sizeof(bf));
                    bf.key_hash = tm->buff_key_hash;
                    bf.source_uid = tm->unit_slot;
                    bf.duration = SH_KIT_AURA_DURATION;
                    bf.stacks = 1;
                    bf.max_stacks = 1;
                    bf.add_mask = (1u << SH_ADD_SP_RECOVERY_FLAT);
                    bf.add_vals[SH_ADD_SP_RECOVERY_FLAT] = tm->spec.value;
                    sh_unit_add_buff(b, u, &bf);
                }
                break;
            }
            case SH_TRAIT_MOD_RANGE_SLOW: {
                tm->acc += dt;
                if (dt > 0.0 && tm->acc + 1e-9 < SH_KIT_AURA_INTERVAL) break;
                tm->acc = 0.0;
                if (!live || !(tm->spec.value > 0.0)) break;
                int32_t foes[SH_MAX_ENEMIES];
                int32_t n = sh_kit_enemies_in_range(b, tm->unit_slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
                for (int32_t k = 0; k < n; k++) {
                    sh_unit_apply_status(b, &b->units[foes[k]], SH_STATUS_SLOW, 0.45, tm->spec.value, tm->unit_slot);
                }
                break;
            }
            case SH_TRAIT_MOD_BLOCK_FRAGILE: {
                tm->acc += dt;
                if (dt > 0.0 && tm->acc + 1e-9 < 0.2) break;
                tm->acc = 0.0;
                if (!live || u->ally_idx < 0 || !b->ally_ranges || !(tm->spec.value > 0.0)) break;
                const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
                ShStatusId st = tm->spec.status_id != SH_STATUS_NONE ? tm->spec.status_id : SH_STATUS_ARTS_FRAGILE;
                for (int32_t k = 0; k < u->blocking_count; k++) {
                    int32_t eslot = ar->blocking[k];
                    if (valid_slot(b, eslot) && b->units[eslot].alive) {
                        sh_unit_apply_status(b, &b->units[eslot], st, 0.3, tm->spec.value, tm->unit_slot);
                    }
                }
                break;
            }
            default:
                break;
        }
    }
}

/* =========================================================================
 * Section I: Extensible Operator Kit Registry (kits/index.js)
 * ========================================================================= */

ShOpKitRegistry *sh_opkit_registry_default(void) {
    if (!g_default_opkit_reg_inited) {
        sh_opkit_registry_init(&g_default_opkit_registry);
        g_default_opkit_reg_inited = true;
    }
    return &g_default_opkit_registry;
}

void sh_opkit_registry_init(ShOpKitRegistry *reg) {
    if (!reg) return;
    memset(reg, 0, sizeof(*reg));
}

static bool reg_insert_table(ShOpKitRegSlot *table, const char *key, const ShOpKitEntry *entry, bool *was_new) {
    if (!table || !key || !key[0] || !entry) return false;
    uint32_t h = sh_key_hash(key);
    uint32_t mask = (uint32_t)(SH_OPKIT_REG_CAP - 1);
    for (uint32_t probe = 0; probe < SH_OPKIT_REG_CAP; probe++) {
        uint32_t idx = (h + probe) & mask;
        if (!table[idx].occupied) {
            table[idx].occupied = true;
            table[idx].hash = h;
            copy_str(table[idx].key, sizeof(table[idx].key), key);
            table[idx].entry = *entry;
            if (was_new) *was_new = true;
            return true;
        }
        if (table[idx].hash == h && strcmp(table[idx].key, key) == 0) {
            table[idx].entry = *entry;
            if (was_new) *was_new = false;
            return true;
        }
    }
    return false;
}

static const ShOpKitEntry *reg_lookup_table(const ShOpKitRegSlot *table, const char *key) {
    if (!table || !key || !key[0]) return NULL;
    uint32_t h = sh_key_hash(key);
    uint32_t mask = (uint32_t)(SH_OPKIT_REG_CAP - 1);
    for (uint32_t probe = 0; probe < SH_OPKIT_REG_CAP; probe++) {
        uint32_t idx = (h + probe) & mask;
        if (!table[idx].occupied) return NULL;
        if (table[idx].hash == h && strcmp(table[idx].key, key) == 0) {
            return &table[idx].entry;
        }
    }
    return NULL;
}

bool sh_opkit_register(ShOpKitRegistry *reg, const ShOpKitEntry *entry) {
    if (!entry || !entry->fn) return false;
    if (!reg) reg = sh_opkit_registry_default();
    if ((!entry->char_id || !entry->char_id[0]) && (!entry->chess_id || !entry->chess_id[0])) {
        return false;
    }

    bool inserted = false;
    bool new_char = false, new_chess = false;
    if (entry->char_id && entry->char_id[0]) {
        inserted |= reg_insert_table(reg->char_slots, entry->char_id, entry, &new_char);
    }
    if (entry->chess_id && entry->chess_id[0]) {
        char norm[SH_OPKIT_ID_MAX];
        normalize_chess_key(entry->chess_id, norm, sizeof(norm));
        inserted |= reg_insert_table(reg->chess_slots, norm, entry, &new_chess);
    }
    if (new_char || new_chess) reg->count++;
    return inserted;
}

int32_t sh_opkit_register_batch(ShOpKitRegistry *reg, const ShOpKitEntry *entries, int32_t count) {
    if (!entries || count <= 0) return 0;
    int32_t n = 0;
    for (int32_t i = 0; i < count; i++) {
        if (sh_opkit_register(reg, &entries[i])) n++;
    }
    return n;
}

const ShOpKitEntry *sh_opkit_find(const ShOpKitRegistry *reg,
                                  const char *char_id, const char *chess_id) {
    if (!reg) reg = sh_opkit_registry_default();
    if (char_id && char_id[0]) {
        const ShOpKitEntry *e = reg_lookup_table(reg->char_slots, char_id);
        if (e) return e;
    }
    if (chess_id && chess_id[0]) {
        char norm[SH_OPKIT_ID_MAX];
        normalize_chess_key(chess_id, norm, sizeof(norm));
        const ShOpKitEntry *e = reg_lookup_table(reg->chess_slots, norm);
        if (e) {
            /* Guard against cross-version chess_id reuse (kits/index.js KIT_CHAR_IDS rule) */
            if (char_id && char_id[0] && e->char_id && e->char_id[0] &&
                strcmp(char_id, e->char_id) != 0) {
                return NULL;
            }
            return e;
        }
    }
    return NULL;
}

int32_t sh_opkit_count(const ShOpKitRegistry *reg) {
    if (!reg) reg = sh_opkit_registry_default();
    return reg->count;
}

bool sh_opkit_attach_unit(ShKitRuntime *rt, int32_t unit_slot,
                          const char *char_id, const char *chess_id,
                          ShSubProf subprof,
                          const ShBlackboard *skill_bb,
                          const ShBlackboard *trait_bb,
                          const ShBlackboard *module_bb,
                          const ShBlackboard *talent_bbs,
                          int32_t talent_count,
                          const ShGenericSkillMeta *opt_generic_meta) {
    if (!rt || !rt->battle || !rt->bus || !valid_slot(rt->battle, unit_slot)) return false;
    sh_opkit_detach_unit(rt, unit_slot);

    ShOpKitState *st = sh_kit_state(rt, unit_slot);
    ShAllyKitData *ad = ensure_ally_data(rt, unit_slot);
    if (!st || !ad) return false;

    if (char_id && char_id[0]) copy_str(st->char_id, sizeof(st->char_id), char_id);
    if (chess_id && chess_id[0]) copy_str(st->chess_id, sizeof(st->chess_id), chess_id);
    st->subprof = subprof;

    sh_kit_set_blackboards(rt, unit_slot, skill_bb, trait_bb, module_bb, talent_bbs, talent_count);
    {
        ShProfTraitState *pt = rt_prof_state(rt, unit_slot);
        if (pt) {
            memset(pt, 0, sizeof(*pt));
            double ptag = 0.0;
            if (trait_bb && sh_bb_get(trait_bb, "__prof_tag", &ptag)) {
                pt->prof_tag = (int32_t)ptag;
            }
        }
    }

    const ShOpKitRegistry *reg = rt->registry ? rt->registry : sh_opkit_registry_default();
    const ShOpKitEntry *entry = sh_opkit_find(reg,
                                              st->char_id[0] ? st->char_id : NULL,
                                              st->chess_id[0] ? st->chess_id : NULL);
    if (entry && entry->fn) {
        if (!st->default_skill_id[0] && entry->default_skill_id) {
            copy_str(st->default_skill_id, sizeof(st->default_skill_id), entry->default_skill_id);
        }
        ShOpKitCtx ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.rt = rt;
        ctx.st = st;
        ctx.b = rt->battle;
        ctx.u = &rt->battle->units[unit_slot];
        ctx.bus = rt->bus;
        ctx.tokens = &rt->tokens;
        ctx.skill_bb = &ad->skill_bb;
        ctx.trait_bb = &ad->trait_bb;
        ctx.module_bb = &ad->module_bb;
        ctx.talent_bb_count = ad->talent_bb_count;
        for (int32_t i = 0; i < ad->talent_bb_count; i++) {
            ctx.talent_bb[i] = &ad->talent_bb[i];
        }
        ctx.subprof = subprof;
        ctx.skill_idx = st->skill_idx;
        ctx.skill_id = st->skill_id[0] ? st->skill_id : NULL;
        ctx.module_id = st->module_id;
        ctx.module_stage = st->module_stage;
        ctx.potential = st->potential;
        ctx.golden = st->golden;

        st->using_generic = false;
        bool ok = entry->fn(rt->battle, &rt->battle->units[unit_slot], &ctx);
        if (ok && ad->has_skill_rt && opt_generic_meta != NULL) {
            ShSkillRuntime *sk = &ad->skill_rt;
            if (sk->kind != SH_SK_PASSIVE && !opt_generic_meta->is_passive && opt_generic_meta->sp_cost > 0.0) {
                sk->sp_type = opt_generic_meta->sp_type;
                sk->sp_cost = opt_generic_meta->sp_cost;
                sk->init_sp = opt_generic_meta->init_sp;
                if (sk->kind == SH_SK_DURATION && opt_generic_meta->duration > 0.0) {
                    sk->duration = opt_generic_meta->duration;
                }
                if (opt_generic_meta->max_charges > sk->max_charges) {
                    sk->max_charges = opt_generic_meta->max_charges;
                }
                sk->sp = 0.0;
                sk->charges = 0;
                if (sk->init_sp > 0.0) {
                    sh_skill_rt_gain_sp(sk, rt->battle, &rt->battle->units[unit_slot],
                                        sk->init_sp, SH_SP_REASON_INIT);
                }
            }
        }
        return ok;
    }

    /* Automatic fallback to blackboard genericKit + genericTalents */
    st->using_generic = true;
    ad->has_generic_kit = sh_generic_kit_build(&ad->generic_kit, subprof, &ad->skill_bb, opt_generic_meta);
    if (ad->has_generic_kit) {
        sh_generic_kit_install(&ad->generic_kit, rt->battle, rt->bus, unit_slot);
    }
    if (ad->talent_bb_count > 0) {
        sh_generic_talents_install(rt->battle, unit_slot, ad->talent_bb, ad->talent_bb_count);
    }
    return ad->has_generic_kit || ad->talent_bb_count > 0;
}

void sh_opkit_detach_unit(ShKitRuntime *rt, int32_t unit_slot) {
    if (!rt || unit_slot < 0 || unit_slot >= SH_MAX_UNITS) return;
    sh_kit_unregister_auras_of(rt, unit_slot);
    sh_kit_remove_trait_mods_of(rt, unit_slot);

    ShAllyKitData *ad = sh_kit_ally_data(rt, unit_slot);
    if (ad) {
        if (ad->has_generic_kit) {
            sh_generic_kit_uninstall(&ad->generic_kit);
            ad->has_generic_kit = false;
        }
        if (ad->has_skill_rt && ad->skill_rt.active && rt->battle && valid_slot(rt->battle, unit_slot)) {
            sh_skill_rt_end(&ad->skill_rt, rt->battle, &rt->battle->units[unit_slot], SH_SK_END_WITHDRAWN);
        }
        if (rt->bus) {
            for (int32_t h = 0; h < ad->hook_count; h++) {
                if (ad->hook_handles[h]) sh_hooks_off(rt->bus, ad->hook_handles[h]);
            }
        }
        ad->in_use = false;
        ad->unit_slot = -1;
        ad->hook_count = 0;
    }

    ShOpKitState *st = &rt->states[unit_slot];
    st->ally_data_idx = -1;
    st->using_generic = false;
    st->flags = 0u;
    memset(st->f, 0, sizeof(st->f));
    memset(st->i, 0, sizeof(st->i));
    st->linked_count = 0;
}
