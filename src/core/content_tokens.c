/* src/core/content_tokens.c — Official Token & Summon Runtime
 * Pure C23 port of server/sim/content/tokens.js (22 official archetypes) */

#include "stronghold/sh_kits.h"
#include <math.h>
#include <string.h>

extern void sh_battle_kill_unit(ShBattle *b, int32_t unit_slot, int32_t killer_slot);

/* =========================================================================
 * Internal Helpers
 * ========================================================================= */

static inline bool valid_slot(const ShBattle *b, int32_t slot) {
    return b != NULL && slot >= 0 && slot < b->unit_count;
}

static inline bool unit_live(const ShBattle *b, int32_t slot) {
    if (!valid_slot(b, slot)) return false;
    const ShUnit *u = &b->units[slot];
    return u->alive && u->deployed && !u->removed && !u->hidden;
}

static inline double clamp_d(double v, double lo, double hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void copy_str(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static bool enemy_selectable(const ShBattle *b, ShUnit *e, bool can_hit_fly, bool ground_only) {
    if (!e || !e->alive || e->hidden || e->side != SH_SIDE_ENEMY) return false;
    bool fly = sh_unit_is_flying_fast(b, e);
    if (fly && (!can_hit_fly || ground_only)) return false;
    const ShUnitStats *es = sh_unit_stats_fast(b, e);
    if (es->flags & (SH_FLAG_UNTARGETABLE | SH_FLAG_HIDDEN)) return false;
    if ((es->flags & SH_FLAG_STEALTH) && !(es->flags & SH_FLAG_REVEAL) && e->blocked_by < 0) {
        return false;
    }
    return true;
}

static double owner_or_self_atk(const ShBattle *b, const ShTokenRuntime *rt) {
    if (rt->owner_slot >= 0 && valid_slot(b, rt->owner_slot)) {
        ShUnit *o = &b->units[rt->owner_slot];
        return sh_unit_stats_fast(b, o)->atk;
    }
    if (valid_slot(b, rt->unit_slot)) {
        ShUnit *u = &b->units[rt->unit_slot];
        return sh_unit_stats_fast(b, u)->atk;
    }
    return 0.0;
}

static ShTokenRuntime *find_rt_mut(ShTokenManager *mgr, int32_t unit_slot) {
    if (!mgr || unit_slot < 0) return NULL;
    for (int32_t i = 0; i < mgr->count; i++) {
        if (mgr->slots[i].active && mgr->slots[i].unit_slot == unit_slot) {
            return &mgr->slots[i];
        }
    }
    return NULL;
}

static ShTokenRuntime *alloc_rt(ShTokenManager *mgr) {
    if (!mgr) return NULL;
    for (int32_t i = 0; i < mgr->count; i++) {
        if (!mgr->slots[i].active) {
            memset(&mgr->slots[i], 0, sizeof(mgr->slots[i]));
            mgr->slots[i].unit_slot = -1;
            mgr->slots[i].owner_slot = -1;
            mgr->slots[i].yan_lock_slot = -1;
            return &mgr->slots[i];
        }
    }
    if (mgr->count >= SH_MAX_TOKENS) return NULL;
    ShTokenRuntime *rt = &mgr->slots[mgr->count++];
    memset(rt, 0, sizeof(*rt));
    rt->unit_slot = -1;
    rt->owner_slot = -1;
    rt->yan_lock_slot = -1;
    return rt;
}

static void add_flag_buff(ShBattle *b, ShUnit *u, const char *key, uint64_t flags) {
    ShBuff bf;
    memset(&bf, 0, sizeof(bf));
    bf.key_hash = sh_key_hash(key);
    bf.source_uid = u->slot;
    bf.duration = INFINITY;
    bf.time_left = INFINITY;
    bf.stacks = 1;
    bf.max_stacks = 1;
    bf.refresh = SH_REFRESH_REPLACE;
    bf.persist = true;
    bf.flags = flags;
    sh_unit_add_buff(b, u, &bf);
}

static void wolf_apply_shadows(ShBattle *b, ShTokenRuntime *rt, int32_t shadows) {
    if (!valid_slot(b, rt->unit_slot)) return;
    ShUnit *u = &b->units[rt->unit_slot];
    if (shadows < 0) shadows = 0;
    if (rt->spec.wolf_max_shadows > 0 && shadows > rt->spec.wolf_max_shadows) {
        shadows = rt->spec.wolf_max_shadows;
    }
    rt->wolf_shadows = shadows;
    int32_t per_blk = rt->spec.wolf_block_per_shadow > 0 ? rt->spec.wolf_block_per_shadow : 1;

    ShBuff bf;
    memset(&bf, 0, sizeof(bf));
    bf.key_hash = sh_key_hash("wolf:shadows");
    bf.source_uid = u->slot;
    bf.duration = INFINITY;
    bf.time_left = INFINITY;
    bf.stacks = 1;
    bf.max_stacks = 1;
    bf.refresh = SH_REFRESH_REPLACE;
    bf.persist = true;
    bf.add_mask = (1u << SH_ADD_BLOCK_CNT);
    bf.add_vals[SH_ADD_BLOCK_CNT] = (double)(shadows * per_blk);
    sh_unit_add_buff(b, u, &bf);

    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].base.block_cnt = 0.0;
        b->ally_ranges[u->ally_idx].profile.multi_hit = shadows > 0 ? shadows : 1;
    }
    sh_unit_mark_dirty(u);
    (void)sh_unit_stats(b, u);
    b->block_zone_dirty = true;
    b->block_gen++;
}

static void yanyou_refresh_range(ShBattle *b, ShTokenRuntime *rt, ShUnit *u) {
    if (u->ally_idx < 0 || !b->ally_ranges) return;
    if (rt->yan_range_valid &&
        fabs(rt->yan_last_range_x - u->x) < 0.05 &&
        fabs(rt->yan_last_range_y - u->y) < 0.05) {
        return;
    }
    ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    double rad = ar->base.range_radius > 0.0 ? ar->base.range_radius : 2.0;
    int32_t r0 = (int32_t)floor(u->y - rad);
    int32_t r1 = (int32_t)ceil(u->y + rad);
    int32_t c0 = (int32_t)floor(u->x - rad);
    int32_t c1 = (int32_t)ceil(u->x + rad);
    if (r0 < 0) r0 = 0;
    if (r1 >= SH_ROWS) r1 = SH_ROWS - 1;
    if (c0 < 0) c0 = 0;
    if (c1 >= SH_COLS) c1 = SH_COLS - 1;

    memset(ar->range_key_bits, 0, sizeof(ar->range_key_bits));
    int32_t cnt = 0;
    for (int32_t r = r0; r <= r1; r++) {
        for (int32_t c = c0; c <= c1; c++) {
            if (sh_hypot_fast((double)c - u->x, (double)r - u->y) <= rad + 1e-9) {
                int32_t k = r * SH_COLS + c;
                if (cnt < SH_MAX_RANGE_CELLS) ar->range_keys[cnt++] = (uint16_t)k;
                ar->range_key_bits[k >> 6] |= (UINT64_C(1) << (k & 63));
            }
        }
    }
    ar->range_key_count = (int16_t)cnt;
    rt->yan_last_range_x = u->x;
    rt->yan_last_range_y = u->y;
    rt->yan_range_valid = true;
}

static int32_t yanyou_top_aggro_enemy(const ShBattle *b, ShUnit *u) {
    int32_t best = -1;
    double best_taunt = -INFINITY;
    double best_rem = INFINITY;
    int32_t best_seq = INT32_MAX;

    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t eslot = b->enemy_slots[i];
        ShUnit *e = &b->units[eslot];
        if (!enemy_selectable(b, e, true, false)) continue;
        const ShUnitStats *es = sh_unit_stats_fast(b, e);
        double taunt = es->taunt;
        double rem = e->rem_dist_valid ? e->cached_rem_dist
                                       : sh_hypot_fast(e->x - u->x, e->y - u->y);
        int32_t seq = e->spawn_seq;

        bool better = false;
        if (best < 0) {
            better = true;
        } else if (taunt > best_taunt + 1e-9) {
            better = true;
        } else if (fabs(taunt - best_taunt) <= 1e-9) {
            if (rem < best_rem - 1e-9) better = true;
            else if (fabs(rem - best_rem) <= 1e-9 && seq < best_seq) better = true;
        }
        if (better) {
            best = eslot;
            best_taunt = taunt;
            best_rem = rem;
            best_seq = seq;
        }
    }
    return best;
}

static void deploy_token_now(ShTokenManager *mgr, ShBattle *b, ShTokenRuntime *rt, bool is_wolf_return);

static void enforce_deploy_limit(ShTokenManager *mgr, ShBattle *b, const ShTokenRuntime *newest) {
    if (!mgr || !b || !newest || newest->is_clone || newest->spec.uncapped_deploy) return;
    int32_t lim = newest->spec.deploy_limit;
    if (lim <= 0 || newest->owner_slot < 0) return;

    for (;;) {
        int32_t active_cnt = 0;
        int32_t oldest_idx = -1;
        int32_t oldest_seq = INT32_MAX;
        uint32_t oldest_ord = UINT32_MAX;

        for (int32_t i = 0; i < mgr->count; i++) {
            const ShTokenRuntime *t = &mgr->slots[i];
            if (!t->active || t->is_clone || t->owner_slot != newest->owner_slot) continue;
            if (t->spec.archetype != newest->spec.archetype) continue;
            if (newest->spec.token_id[0] != '\0' && t->spec.token_id[0] != '\0' &&
                strcmp(t->spec.token_id, newest->spec.token_id) != 0) continue;
            if (!valid_slot(b, t->unit_slot)) continue;
            const ShUnit *tu = &b->units[t->unit_slot];
            if (!tu->alive || !tu->deployed) continue;
            active_cnt++;
            if (t->unit_slot != newest->unit_slot) {
                if (tu->deploy_seq < oldest_seq ||
                    (tu->deploy_seq == oldest_seq && t->spawn_order < oldest_ord)) {
                    oldest_seq = tu->deploy_seq;
                    oldest_ord = t->spawn_order;
                    oldest_idx = i;
                }
            }
        }
        if (active_cnt <= lim || oldest_idx < 0) break;
        sh_token_retreat(mgr, b, mgr->slots[oldest_idx].unit_slot, true);
    }
}

static void run_appear_burst(ShBattle *b, ShTokenRuntime *rt, ShUnit *u) {
    double dmg_scale = rt->spec.appear_dmg_scale;
    double stun_dur = rt->spec.appear_stun_dur;
    if (!(dmg_scale > 0.0) && !(stun_dur > 0.0)) return;

    double rad = rt->spec.appear_radius > 0.0 ? rt->spec.appear_radius : 1.5;
    double amt = owner_or_self_atk(b, rt) * dmg_scale;

    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t eslot = b->enemy_slots[i];
        ShUnit *e = &b->units[eslot];
        if (!e->alive || e->hidden) continue;
        double d = sh_body_dist(e, u->x, u->y);
        if (d > rad + 1e-9) continue;
        if (amt > 0.0) {
            sh_deal_damage(b, u->slot, eslot, amt, rt->spec.appear_dmg_type,
                           1.0, 0.0, 0.0, 0.0, 0.0, true);
        }
        if (stun_dur > 0.0 && e->alive) {
            sh_unit_apply_status(b, e, SH_STATUS_STUN, stun_dur, 0.0, u->slot);
        }
    }
}

static void init_on_deploy(ShTokenManager *mgr, ShBattle *b, ShTokenRuntime *rt, bool is_wolf_return) {
    if (!valid_slot(b, rt->unit_slot)) return;
    ShUnit *u = &b->units[rt->unit_slot];

    rt->deploy_init_done = true;
    rt->last_deploy_seq = u->deploy_seq;
    rt->was_alive = u->alive;
    rt->aura_acc = 0.0;
    rt->trap_consumed = false;
    rt->last_stat_kills = u->stat_kills;
    rt->last_stat_attacks = u->stat_attacks;

    if (rt->spec.custom_aggro_seq) {
        u->aggro_seq = rt->spec.aggro_seq_override;
    }

    if (rt->spec.untargetable) {
        add_flag_buff(b, u, "trait:untargetable", SH_FLAG_UNTARGETABLE);
    }
    if (rt->spec.countdown) {
        add_flag_buff(b, u, "token:countdown",
                      SH_FLAG_INVULNERABLE | SH_FLAG_NO_HEAL | SH_FLAG_HEAL_FREE);
    }
    if (rt->spec.archetype == SH_TOK_MINE_TRAP) {
        add_flag_buff(b, u, "token:champagneHold",
                      SH_FLAG_UNTARGETABLE | SH_FLAG_INVULNERABLE |
                      SH_FLAG_NO_HEAL | SH_FLAG_HEAL_FREE | SH_FLAG_ISOLATED);
    }

    if (rt->spec.life_sec > 0.0) {
        rt->expires_at = b->time + rt->spec.life_sec;
    } else {
        rt->expires_at = 0.0;
    }

    if (rt->spec.archetype == SH_TOK_VIGIL_WOLF) {
        int32_t init_s = is_wolf_return ? 1 : (rt->spec.wolf_init_shadows > 0 ? rt->spec.wolf_init_shadows : 2);
        rt->wolf_tactical = false;
        rt->wolf_grow_acc = 0.0;
        wolf_apply_shadows(b, rt, init_s);
        u->hp = sh_unit_stats(b, u)->max_hp;
    } else if (rt->spec.archetype == SH_TOK_CLONE_COPY && !rt->is_clone) {
        if (rt->spec.auto_copy_on_deploy) {
            int32_t tgt = sh_token_pick_copy_target(b, u->slot);
            if (tgt >= 0) {
                sh_token_manifold_copy(mgr, b, u->slot, tgt);
            }
        }
    } else if (rt->spec.archetype == SH_TOK_YAN_GUARD) {
        u->motion = SH_MOTION_FLY;
        u->ground = false;
        rt->yan_range_valid = false;
        yanyou_refresh_range(b, rt, u);
        rt->yan_flame_cd_left = rt->spec.yan_flame_cd;
        rt->yan_channeling = false;
        rt->yan_lock_slot = -1;
        rt->aura_acc = SH_YANYOU_AURA_PERIOD;
    }

    run_appear_burst(b, rt, u);
    enforce_deploy_limit(mgr, b, rt);
}

static void deploy_token_now(ShTokenManager *mgr, ShBattle *b, ShTokenRuntime *rt, bool is_wolf_return) {
    if (!valid_slot(b, rt->unit_slot)) return;
    ShUnit *u = &b->units[rt->unit_slot];

    u->alive = true;
    u->deployed = true;
    u->removed = false;
    u->hidden = false;
    u->defer_deploy = false;
    u->block_used = 0;
    u->blocking_count = 0;
    u->tile_r = u->home_r;
    u->tile_c = u->home_c;
    u->x = (double)u->tile_c;
    u->y = (double)u->tile_r;
    u->atk_cd = 0.0;
    u->had_target = true;
    u->commit_target_count = 0;
    u->deployed_at = b->time;
    u->deploy_seq = ++b->deploy_seq;
    u->aggro_seq = rt->spec.custom_aggro_seq ? rt->spec.aggro_seq_override : u->deploy_seq;
    u->dirty = true;

    const ShUnitStats *s = sh_unit_stats(b, u);
    u->hp = s->max_hp;

    if (!rt->spec.flying && sh_grid_in_bounds(u->tile_r, u->tile_c)) {
        int32_t k = u->tile_r * SH_COLS + u->tile_c;
        if (b->occ[k] < 0) b->occ[k] = (int16_t)u->slot;
        b->block_zone_dirty = true;
        b->block_gen++;
    }
    sh_unit_refresh_range(b, u);

    rt->docked = false;
    rt->respawn_pending = false;
    init_on_deploy(mgr, b, rt, is_wolf_return);

    if (mgr->bus && sh_hooks_has(mgr->bus, SH_HOOK_DEPLOY)) {
        ShHookCtx dctx;
        sh_hook_ctx_init(&dctx);
        dctx.unit_slot = u->slot;
        dctx.source_slot = rt->owner_slot;
        sh_hooks_emit(mgr->bus, b, SH_HOOK_DEPLOY, &dctx);
    }
}

static void emit_summon_kill(ShTokenManager *mgr, ShBattle *b, ShTokenRuntime *rt, int32_t victim_slot) {
    if (!mgr || !b || !rt || rt->owner_slot < 0) return;
    rt->summon_kills_forwarded++;
    mgr->total_summon_kills++;

    /* Turret SP forwarding on kill */
    if (rt->spec.archetype == SH_TOK_TURRET_SUMMON && rt->spec.sp_on_kill_to_owner > 0.0 &&
        unit_live(b, rt->owner_slot)) {
        ShUnit *owner = &b->units[rt->owner_slot];
        if (owner->has_skill && owner->ally_idx >= 0 && b->ally_ranges) {
            ShSkill *sk = &b->ally_ranges[owner->ally_idx].skill;
            if (sk->enabled && !sk->active) {
                sk->sp += rt->spec.sp_on_kill_to_owner;
                if (sk->sp > sk->sp_cost) sk->sp = sk->sp_cost;
            }
        }
    }

    if (mgr->bus && sh_hooks_has(mgr->bus, SH_HOOK_SUMMON_KILL)) {
        ShHookCtx sctx;
        sh_hook_ctx_init(&sctx);
        sctx.source_slot = rt->unit_slot;
        sctx.credit_slot = rt->owner_slot;
        sctx.unit_slot = rt->owner_slot;
        sctx.target_slot = victim_slot;
        sh_hooks_emit(mgr->bus, b, SH_HOOK_SUMMON_KILL, &sctx);
    }
}

static void manifold_reset_uncopied(ShBattle *b, ShTokenRuntime *rt, ShUnit *u) {
    if (u->ally_idx >= 0 && b->ally_ranges) {
        ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
        ar->base = rt->manifold_orig_base;
        ar->profile = rt->manifold_orig_profile;
        ar->profile.no_attack = true;
        ar->rel_range_count = rt->manifold_orig_range_count;
        memcpy(ar->rel_range_rc, rt->manifold_orig_range_rc, sizeof(ar->rel_range_rc));
    }
    int32_t bi = sh_unit_find_buff(b, u, sh_key_hash("mlyss:steal"));
    if (bi >= 0) sh_unit_remove_buff_idx(b, u, bi);
    rt->manifold_copied = false;
    rt->manifold_ranged = false;
    rt->manifold_copied_id = 0;
    rt->manifold_atk_count = 0;
    rt->manifold_stolen_atk = 0.0;
    rt->manifold_stolen_def = 0.0;
    sh_unit_mark_dirty(u);
    sh_unit_refresh_range(b, u);
}

static void manifold_spawn_split_clone(ShTokenManager *mgr, ShBattle *b, ShTokenRuntime *origin_rt, ShUnit *origin_u) {
    static const int32_t DIRS[4][2] = { {0, 1}, {1, 0}, {-1, 0}, {0, -1} };
    const ShGrid *g = sh_battle_grid_ro(b);
    int32_t sr = -1, sc = -1;
    for (int32_t i = 0; i < 4; i++) {
        int32_t nr = origin_u->tile_r + DIRS[i][0];
        int32_t nc = origin_u->tile_c + DIRS[i][1];
        if (!sh_grid_in_rect(g, nr, nc)) continue;
        if (b->occ[nr * SH_COLS + nc] >= 0) continue;
        if (!sh_grid_can_stand(g, nr, nc, true) && !sh_grid_can_stand(g, nr, nc, false)) continue;
        sr = nr;
        sc = nc;
        break;
    }
    if (sr < 0) return;

    ShTokenSpec cspec = origin_rt->spec;
    cspec.auto_copy_on_deploy = false;
    cspec.defer_deploy = false;
    cspec.respawn_delay = 0.0;
    cspec.life_sec = origin_rt->spec.split_life > 0.0 ? origin_rt->spec.split_life : 25.0;
    cspec.uncapped_deploy = true;
    if (origin_u->ally_idx >= 0 && b->ally_ranges) {
        const ShAllyRange *oar = &b->ally_ranges[origin_u->ally_idx];
        cspec.base = oar->base;
        cspec.profile = oar->profile;
        cspec.profile.no_attack = false;
        cspec.rel_range_count = oar->rel_range_count;
        for (int32_t i = 0; i < oar->rel_range_count * 2; i++) {
            cspec.rel_range_rc[i] = oar->rel_range_rc[i];
        }
    }

    mgr->spawning_clone = true;
    int32_t cslot = sh_token_spawn(mgr, b, origin_rt->owner_slot, origin_rt->player_idx,
                                   sr, sc, (ShDir)origin_u->dir, &cspec);
    mgr->spawning_clone = false;
    if (cslot >= 0) {
        ShTokenRuntime *crt = find_rt_mut(mgr, cslot);
        if (crt) {
            crt->is_clone = true;
            crt->manifold_copied = true;
            crt->manifold_ranged = origin_rt->manifold_ranged;
            crt->manifold_copied_id = origin_rt->manifold_copied_id;
        }
        origin_rt->splits_created++;
    }
}

/* =========================================================================
 * Spec Initialization & 22 Official Archetype Mapping
 * ========================================================================= */

static const int32_t k_range_self[2] = { 0, 0 };
static const int32_t k_range_3x3[18] = {
    -1, -1, -1, 0, -1, 1,
     0, -1,  0, 0,  0, 1,
     1, -1,  1, 0,  1, 1
};
static const int32_t k_range_plus[10] = {
    -1, 0, 0, -1, 0, 0, 0, 1, 1, 0
};
static const int32_t k_range_ranged_3x3[24] = {
    -1, 0, -1, 1, -1, 2, -1, 3,
     0, 0,  0, 1,  0, 2,  0, 3,
     1, 0,  1, 1,  1, 2,  1, 3
};

static void copy_range_spec(ShTokenSpec *spec, const int32_t *rc, int32_t count) {
    int32_t n = count < SH_MAX_RANGE_CELLS ? count : SH_MAX_RANGE_CELLS;
    spec->rel_range_count = n;
    for (int32_t i = 0; i < n * 2; i++) spec->rel_range_rc[i] = rc[i];
}

void sh_token_spec_init(ShTokenSpec *spec, ShTokenArchetype archetype) {
    if (!spec) return;
    memset(spec, 0, sizeof(*spec));
    spec->archetype = archetype;
    spec->base.max_hp = 1000.0;
    spec->base.atk = 300.0;
    spec->base.def = 150.0;
    spec->base.res = 0.0;
    spec->base.aspd = 100.0;
    spec->base.bat = 1.0;
    spec->base.block_cnt = 1.0;
    spec->base.sp_recovery = 1.0;
    spec->profile.dmg_type = SH_DMG_PHYS;
    spec->profile.max_targets = 1;
    spec->profile.multi_hit = 1;
    spec->profile.dmg_mul = 1.0;
    spec->profile.splash_mul = 1.0;
    spec->profile.elem_id = -1;
    spec->owner_hp_scale = 1.0;
    spec->owner_atk_scale = 1.0;
    spec->owner_def_scale = 1.0;
    spec->owner_res_scale = 1.0;
    spec->appear_dmg_type = SH_DMG_ARTS;
    spec->appear_radius = 1.5;

    switch (archetype) {
        case SH_TOK_HEAL_DRONE:
            spec->deploy_limit = 1;
            spec->ground = false;
            spec->untargetable = true;
            spec->countdown = true;
            spec->leaves_with_owner = false;
            spec->life_sec = 10.0;
            spec->base.max_hp = 100.0;
            spec->base.atk = 150.0;
            spec->base.block_cnt = 0.0;
            spec->profile.dmg_type = SH_DMG_HEAL;
            spec->profile.is_heal = true;
            spec->profile.no_attack = true;
            spec->aura_period = 0.5;
            spec->aura_radius = 1.5;
            spec->heal_amount = 0.0; /* uses token ATK */
            copy_range_spec(spec, k_range_3x3, 9);
            break;

        case SH_TOK_SUMMON_MELEE:
            spec->deploy_limit = 2;
            spec->ground = true;
            spec->leaves_with_owner = true;
            spec->base.max_hp = 2000.0;
            spec->base.atk = 500.0;
            spec->base.def = 300.0;
            spec->base.res = 10.0;
            spec->base.bat = 1.25;
            spec->base.block_cnt = 1.0;
            spec->profile.dmg_type = SH_DMG_PHYS;
            copy_range_spec(spec, k_range_self, 1);
            break;

        case SH_TOK_SUMMON_RANGED:
            spec->deploy_limit = 1;
            spec->ground = false;
            spec->leaves_with_owner = true;
            spec->base.max_hp = 800.0;
            spec->base.atk = 400.0;
            spec->base.def = 100.0;
            spec->base.res = 15.0;
            spec->base.bat = 1.3;
            spec->base.block_cnt = 0.0;
            spec->profile.dmg_type = SH_DMG_ARTS;
            spec->profile.ranged = true;
            spec->profile.can_hit_fly = true;
            spec->aura_period = 0.2;
            spec->aura_radius = 1.5;
            copy_range_spec(spec, k_range_3x3, 9);
            break;

        case SH_TOK_CLONE_COPY:
            spec->deploy_limit = 1;
            spec->ground = true;
            spec->leaves_with_owner = true;
            spec->base.max_hp = 1200.0;
            spec->base.atk = 400.0;
            spec->base.def = 200.0;
            spec->base.res = 0.0;
            spec->base.bat = 1.0;
            spec->base.block_cnt = 0.0;
            spec->profile.no_attack = true;
            spec->copy_scale = 0.90;
            spec->steal_atk = 35.0;
            spec->steal_atk_max = 175.0;
            spec->steal_def = 35.0;
            spec->steal_def_max = 175.0;
            spec->split_every = 5;
            spec->split_life = 25.0;
            spec->respawn_delay = 25.0;
            spec->auto_copy_on_deploy = true;
            copy_range_spec(spec, k_range_self, 1);
            break;

        case SH_TOK_MINE_TRAP:
            spec->deploy_limit = 3;
            spec->ground = true;
            spec->untargetable = true;
            spec->leaves_with_owner = true;
            spec->base.max_hp = 1000.0;
            spec->base.atk = 400.0;
            spec->base.block_cnt = 0.0;
            spec->profile.no_attack = true;
            spec->trap_atk_scale = 2.0;
            spec->trap_dmg_type = SH_DMG_PHYS;
            spec->trap_blast_radius = 1.25;
            spec->trap_double_after = 5.0;
            spec->trap_status = SH_STATUS_STUN;
            spec->trap_status_dur = 2.0;
            spec->trap_fragile_val = 0.0;
            spec->trap_fragile_dur = 0.0;
            copy_range_spec(spec, k_range_self, 1);
            break;

        case SH_TOK_TURRET_SUMMON:
            spec->deploy_limit = 2;
            spec->ground = false;
            spec->leaves_with_owner = true;
            spec->share_owner_buffs = true;
            spec->base.max_hp = 1000.0;
            spec->base.atk = 450.0;
            spec->base.def = 150.0;
            spec->base.bat = 1.0;
            spec->base.block_cnt = 0.0;
            spec->profile.dmg_type = SH_DMG_PHYS;
            spec->profile.ranged = true;
            spec->profile.can_hit_fly = true;
            copy_range_spec(spec, k_range_ranged_3x3, 12);
            break;

        case SH_TOK_VIGIL_WOLF:
            spec->deploy_limit = 1;
            spec->ground = true;
            spec->leaves_with_owner = true;
            spec->base.max_hp = 1600.0;
            spec->base.atk = 450.0;
            spec->base.def = 260.0;
            spec->base.res = 0.0;
            spec->base.bat = 1.2;
            spec->base.block_cnt = 0.0; /* driven by wolf:shadows buff */
            spec->profile.dmg_type = SH_DMG_PHYS;
            spec->wolf_init_shadows = 2;
            spec->wolf_max_shadows = 3;
            spec->wolf_interval = 25.0;
            spec->wolf_block_per_shadow = 1;
            spec->wolf_def_pen_flat = 175.0;
            spec->wolf_owner_s3_scale = 0.45;
            copy_range_spec(spec, k_range_self, 1);
            break;

        case SH_TOK_YAN_GUARD:
            spec->deploy_limit = 2;
            spec->ground = false;
            spec->flying = true;
            spec->leaves_with_owner = false;
            spec->persistent = true;
            spec->base.max_hp = 12000.0;
            spec->base.atk = 600.0;
            spec->base.def = 300.0;
            spec->base.res = 30.0;
            spec->base.bat = 1.6;
            spec->base.aspd = 100.0;
            spec->base.block_cnt = 0.0;
            spec->base.range_radius = 2.0;
            spec->profile.dmg_type = SH_DMG_ARTS;
            spec->profile.ranged = true;
            spec->profile.can_hit_fly = true;
            spec->profile.max_targets = 3;
            spec->yan_burn_ratio = 0.20;
            spec->yan_fragile_val = 0.20;
            spec->yan_fragile_radius = SH_YANYOU_FRAGILE_RADIUS;
            spec->yan_move_speed = 1.0;
            spec->yan_flame_cd = 15.0;
            spec->yan_flame_dur = 20.0;
            spec->yan_flame_scale = 0.60;
            spec->yan_flame_radius = 1.0;
            copy_range_spec(spec, k_range_3x3, 9);
            break;

        case SH_TOK_INERT_MARKER:
        case SH_TOK_NONE:
        default:
            spec->ground = true;
            spec->untargetable = true;
            spec->leaves_with_owner = true;
            spec->base.max_hp = 100.0;
            spec->base.atk = 0.0;
            spec->base.block_cnt = 0.0;
            spec->profile.no_attack = true;
            copy_range_spec(spec, k_range_self, 1);
            break;
    }
}

typedef struct OfficialTokenMap {
    const char *id;
    ShTokenArchetype arch;
} OfficialTokenMap;

static const OfficialTokenMap k_official_tokens[22] = {
    { "token_10000_silent_healrb", SH_TOK_HEAL_DRONE },
    { "token_10006_vodfox_doll",   SH_TOK_SUMMON_RANGED },
    { "token_10011_beewax_oblisk", SH_TOK_SUMMON_MELEE },
    { "token_10012_rosmon_shield", SH_TOK_SUMMON_MELEE },
    { "token_10015_dusk_drgn",     SH_TOK_SUMMON_MELEE },
    { "token_10017_skadi2_dedant", SH_TOK_SUMMON_RANGED },
    { "token_10019_nearl2_sword",  SH_TOK_SUMMON_MELEE },
    { "token_10022_kazema_shadow", SH_TOK_SUMMON_MELEE },
    { "token_10028_vigil_wolf",    SH_TOK_VIGIL_WOLF },
    { "token_10030_mlyss_wtrman",  SH_TOK_CLONE_COPY },
    { "token_10031_swire2_gdtrap", SH_TOK_MINE_TRAP },
    { "token_10039_ulpia_block",   SH_TOK_INERT_MARKER },
    { "token_10040_siege2_vlion",  SH_TOK_SUMMON_MELEE },
    { "token_10041_cathy_catsld",  SH_TOK_SUMMON_RANGED },
    { "token_10056_angel2_target", SH_TOK_INERT_MARKER },
    { "token_10057_svash2_eagle1", SH_TOK_TURRET_SUMMON },
    { "token_10057_svash2_eagle2", SH_TOK_TURRET_SUMMON },
    { "token_10057_svash2_eagle3", SH_TOK_TURRET_SUMMON },
    { "token_10058_sbell2_icetgt", SH_TOK_INERT_MARKER },
    { "enemy_9012_acloon",         SH_TOK_YAN_GUARD },
    { "char_605_cmedic",           SH_TOK_SUMMON_RANGED },
    { "char_613_acmedc",           SH_TOK_SUMMON_RANGED },
};

ShTokenArchetype sh_token_archetype_from_id(const char *token_id) {
    if (!token_id || token_id[0] == '\0') return SH_TOK_NONE;
    for (size_t i = 0; i < sizeof(k_official_tokens) / sizeof(k_official_tokens[0]); i++) {
        if (strcmp(k_official_tokens[i].id, token_id) == 0) {
            return k_official_tokens[i].arch;
        }
    }
    return SH_TOK_NONE;
}

bool sh_token_spec_from_official_id(ShTokenSpec *spec, const char *token_id) {
    if (!spec || !token_id) return false;
    ShTokenArchetype arch = sh_token_archetype_from_id(token_id);
    if (arch == SH_TOK_NONE) return false;
    sh_token_spec_init(spec, arch);
    copy_str(spec->token_id, sizeof(spec->token_id), token_id);

    /* Official per-token refinements matching server/sim/content/tokens.js */
    if (strcmp(token_id, "token_10006_vodfox_doll") == 0) {
        spec->untargetable = true;
        spec->countdown = true;
        spec->profile.no_attack = true;
        spec->life_sec = 15.0;
        spec->debuff_atk_pct = -0.25;
        spec->debuff_def_pct = -0.30;
        spec->leaves_with_owner = true;
    } else if (strcmp(token_id, "token_10011_beewax_oblisk") == 0) {
        spec->base.block_cnt = 3.0;
        spec->profile.no_attack = true;
        spec->appear_dmg_scale = 2.0;
        spec->appear_dmg_type = SH_DMG_ARTS;
        spec->appear_stun_dur = 2.0;
        spec->life_sec = 20.0;
    } else if (strcmp(token_id, "token_10012_rosmon_shield") == 0) {
        spec->deploy_limit = 2;
        spec->base.block_cnt = 2.0;
        spec->profile.no_attack = true;
        spec->appear_stun_dur = 1.5;
        spec->life_sec = 25.0;
    } else if (strcmp(token_id, "token_10015_dusk_drgn") == 0) {
        spec->profile.dmg_type = SH_DMG_ARTS;
        spec->life_sec = 25.0;
        spec->deploy_limit = 3;
    } else if (strcmp(token_id, "token_10017_skadi2_dedant") == 0) {
        spec->untargetable = true;
        spec->countdown = true;
        spec->profile.no_attack = true;
        spec->life_sec = 25.0;
        spec->respawn_delay = 30.0;
        spec->aura_period = 1.0;
        spec->heal_amount = 50.0;
    } else if (strcmp(token_id, "token_10019_nearl2_sword") == 0) {
        spec->base.block_cnt = 2.0;
        spec->bind_to_owner_skill = true;
        spec->appear_dmg_scale = 1.8;
        spec->appear_dmg_type = SH_DMG_TRUE;
        spec->appear_stun_dur = 3.0;
        copy_range_spec(spec, k_range_plus, 5);
    } else if (strcmp(token_id, "token_10022_kazema_shadow") == 0) {
        spec->base.block_cnt = 0.0;
        spec->appear_dmg_scale = 2.5;
        spec->appear_dmg_type = SH_DMG_ARTS;
    } else if (strcmp(token_id, "token_10031_swire2_gdtrap") == 0) {
        spec->trap_status = SH_STATUS_SLUGGISH;
        spec->trap_status_dur = 2.0;
        spec->trap_double_after = 5.0;
    } else if (strcmp(token_id, "token_10040_siege2_vlion") == 0) {
        spec->uncapped_deploy = true;
        spec->bind_to_owner_skill = true;
        spec->profile.dmg_type = SH_DMG_TRUE;
    } else if (strcmp(token_id, "token_10041_cathy_catsld") == 0) {
        spec->untargetable = true;
        spec->countdown = true;
        spec->profile.no_attack = true;
        spec->shield_max_hp_ratio = 0.20;
        spec->aura_period = 1.0;
    } else if (strcmp(token_id, "char_605_cmedic") == 0 || strcmp(token_id, "char_613_acmedc") == 0) {
        spec->leaves_with_owner = false;
        spec->persistent = true;
        spec->profile.dmg_type = SH_DMG_HEAL;
        spec->profile.is_heal = true;
    }
    return true;
}

const char *sh_token_archetype_name(ShTokenArchetype archetype) {
    switch (archetype) {
        case SH_TOK_HEAL_DRONE:     return "heal_drone";
        case SH_TOK_SUMMON_MELEE:   return "summon_melee";
        case SH_TOK_SUMMON_RANGED:  return "summon_ranged";
        case SH_TOK_CLONE_COPY:     return "clone_copy";
        case SH_TOK_MINE_TRAP:      return "mine_trap";
        case SH_TOK_TURRET_SUMMON:  return "turret_summon";
        case SH_TOK_VIGIL_WOLF:     return "vigil_wolf";
        case SH_TOK_YAN_GUARD:      return "yan_guard";
        case SH_TOK_INERT_MARKER:   return "inert_marker";
        case SH_TOK_NONE:
        default:                    return "none";
    }
}

/* =========================================================================
 * Tick & Hook Handlers
 * ========================================================================= */

static void tick_heal_drone(ShBattle *b, ShTokenRuntime *rt, ShUnit *u, double dt) {
    double period = rt->spec.aura_period > 0.0 ? rt->spec.aura_period : 0.5;
    rt->aura_acc += dt;
    if (rt->aura_acc + 1e-9 < period) return;
    rt->aura_acc -= period;

    double rad = rt->spec.aura_radius > 0.0 ? rt->spec.aura_radius : 1.5;
    double amt = rt->spec.heal_amount > 0.0 ? rt->spec.heal_amount : sh_unit_stats_fast(b, u)->atk;
    if (!(amt > 0.0)) return;

    rt->aura_pulses++;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t aslot = b->ally_slots[i];
        ShUnit *a = &b->units[aslot];
        if (!a->alive || !a->deployed || a->hidden || a->kind == SH_KIND_DEVICE) continue;
        if (aslot == u->slot || a->player_idx != u->player_idx) continue;
        if (sh_hypot_fast(a->x - u->x, a->y - u->y) <= rad + 1e-9) {
            sh_heal_unit(b, u->slot, aslot, amt, false);
        }
    }
}

static void tick_ranged_aura(ShBattle *b, ShTokenRuntime *rt, ShUnit *u, double dt) {
    bool has_debuff = (rt->spec.debuff_atk_pct != 0.0 || rt->spec.debuff_def_pct != 0.0);
    bool has_heal = (rt->spec.heal_amount > 0.0);
    bool has_shield = (rt->spec.shield_max_hp_ratio > 0.0);
    if (!has_debuff && !has_heal && !has_shield) return;

    double period = rt->spec.aura_period > 0.0 ? rt->spec.aura_period : 0.2;
    rt->aura_acc += dt;
    if (rt->aura_acc + 1e-9 < period) return;
    rt->aura_acc -= period;
    rt->aura_pulses++;

    double rad = rt->spec.aura_radius > 0.0 ? rt->spec.aura_radius : 1.5;
    if (has_debuff) {
        for (int32_t i = 0; i < b->enemy_count; i++) {
            int32_t eslot = b->enemy_slots[i];
            ShUnit *e = &b->units[eslot];
            if (!e->alive || e->hidden) continue;
            if (sh_body_dist(e, u->x, u->y) <= rad + 1e-9) {
                ShBuff db;
                memset(&db, 0, sizeof(db));
                db.key_hash = sh_key_hash("token:curseDoll");
                db.source_uid = u->slot;
                db.duration = period + 0.15;
                db.time_left = period + 0.15;
                db.stacks = 1;
                db.max_stacks = 1;
                db.refresh = SH_REFRESH_EXTEND;
                if (rt->spec.debuff_atk_pct != 0.0) {
                    db.add_mask |= (1u << SH_ADD_ATK_PCT);
                    db.add_vals[SH_ADD_ATK_PCT] = rt->spec.debuff_atk_pct;
                }
                if (rt->spec.debuff_def_pct != 0.0) {
                    db.add_mask |= (1u << SH_ADD_DEF_PCT);
                    db.add_vals[SH_ADD_DEF_PCT] = rt->spec.debuff_def_pct;
                }
                sh_unit_add_buff(b, e, &db);
            }
        }
    }
    if (has_heal) {
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t aslot = b->ally_slots[i];
            ShUnit *a = &b->units[aslot];
            if (!a->alive || !a->deployed || a->hidden || aslot == u->slot) continue;
            if (a->player_idx != u->player_idx || a->kind == SH_KIND_DEVICE) continue;
            if (sh_hypot_fast(a->x - u->x, a->y - u->y) <= rad + 1e-9) {
                sh_heal_unit(b, u->slot, aslot, rt->spec.heal_amount, false);
            }
        }
    }
    if (has_shield) {
        double owner_hp = (rt->owner_slot >= 0 && valid_slot(b, rt->owner_slot))
            ? sh_unit_stats_fast(b, &b->units[rt->owner_slot])->max_hp
            : sh_unit_stats_fast(b, u)->max_hp;
        double cap = owner_hp * rt->spec.shield_max_hp_ratio;
        if (cap > 0.0) {
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t aslot = b->ally_slots[i];
                ShUnit *a = &b->units[aslot];
                if (!a->alive || !a->deployed || a->kind != SH_KIND_OP) continue;
                if (a->player_idx != u->player_idx) continue;
                if (sh_hypot_fast(a->x - u->x, a->y - u->y) <= rad + 1e-9) {
                    ShBuff sb;
                    memset(&sb, 0, sizeof(sb));
                    sb.key_hash = sh_key_hash("cathy:shield");
                    sb.source_uid = u->slot;
                    sb.duration = INFINITY;
                    sb.time_left = INFINITY;
                    sb.stacks = 1;
                    sb.max_stacks = 1;
                    sb.refresh = SH_REFRESH_REPLACE;
                    sb.shield = cap;
                    sb.visible = true;
                    sh_unit_add_buff(b, a, &sb);
                    break;
                }
            }
        }
    }
}

static void tick_mine_trap(ShTokenManager *mgr, ShBattle *b, ShTokenRuntime *rt, ShUnit *u) {
    if (rt->trap_consumed) return;
    int32_t trigger_slot = -1;
    int32_t best_seq = INT32_MAX;

    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t eslot = b->enemy_slots[i];
        ShUnit *e = &b->units[eslot];
        if (!enemy_selectable(b, e, false, true)) continue;
        bool on_tile = e->hit_area.active
            ? sh_body_on_tile(e, u->tile_r, u->tile_c)
            : (fabs(e->x - (double)u->tile_c) <= 0.5 + 1e-9 &&
               fabs(e->y - (double)u->tile_r) <= 0.5 + 1e-9);
        if (on_tile && e->spawn_seq < best_seq) {
            best_seq = e->spawn_seq;
            trigger_slot = eslot;
        }
    }
    if (trigger_slot < 0) return;

    int32_t hits = (rt->spec.trap_double_after > 0.0 &&
                    b->time - u->deployed_at >= rt->spec.trap_double_after - 1e-9) ? 2 : 1;
    double amt = owner_or_self_atk(b, rt) * rt->spec.trap_atk_scale;
    double blast_r = rt->spec.trap_blast_radius > 0.0 ? rt->spec.trap_blast_radius : 1.25;

    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t eslot = b->enemy_slots[i];
        ShUnit *e = &b->units[eslot];
        if (!e->alive || e->hidden) continue;
        bool is_trig = (eslot == trigger_slot);
        if (!is_trig) {
            if (sh_unit_is_flying_fast(b, e)) continue;
            if (sh_body_dist(e, u->x, u->y) > blast_r + 1e-9) continue;
        }
        for (int32_t h = 0; h < hits && e->alive && amt > 0.0; h++) {
            sh_deal_damage(b, u->slot, eslot, amt, rt->spec.trap_dmg_type,
                           1.0, 0.0, 0.0, 0.0, 0.0, true);
        }
        if (e->alive && rt->spec.trap_status != SH_STATUS_NONE && rt->spec.trap_status_dur > 0.0) {
            sh_unit_apply_status(b, e, rt->spec.trap_status, rt->spec.trap_status_dur, 0.0, u->slot);
        }
        if (e->alive && rt->spec.trap_fragile_val > 0.0 && rt->spec.trap_fragile_dur > 0.0) {
            sh_unit_apply_status(b, e, SH_STATUS_FRAGILE, rt->spec.trap_fragile_dur,
                                 rt->spec.trap_fragile_val, u->slot);
        }
    }

    rt->trap_consumed = true;
    rt->traps_triggered++;

    /* Forward any kills caused by the trap explosion before retiring */
    if (u->stat_kills > rt->last_stat_kills) {
        int32_t dk = u->stat_kills - rt->last_stat_kills;
        rt->last_stat_kills = u->stat_kills;
        for (int32_t k = 0; k < dk; k++) emit_summon_kill(mgr, b, rt, trigger_slot);
    }

    sh_token_retreat(mgr, b, u->slot, true);
}

static void tick_turret_summon(ShBattle *b, ShTokenRuntime *rt, ShUnit *u) {
    if (rt->spec.share_owner_buffs && unit_live(b, rt->owner_slot)) {
        ShUnit *owner = &b->units[rt->owner_slot];
        const ShUnitBase *ob = sh_unit_base_ro(b, owner);
        const ShUnitStats *os = sh_unit_stats_fast(b, owner);
        if (ob && ob->atk > 0.0) {
            double atk_pct = (os->atk / ob->atk) - 1.0;
            double aspd_delta = os->aspd - ob->aspd;
            ShBuff sb;
            memset(&sb, 0, sizeof(sb));
            sb.key_hash = sh_key_hash("tok:owner_buffs");
            sb.source_uid = owner->slot;
            sb.duration = 0.5;
            sb.time_left = 0.5;
            sb.stacks = 1;
            sb.max_stacks = 1;
            sb.refresh = SH_REFRESH_REPLACE;
            if (fabs(atk_pct) > 1e-6) {
                sb.add_mask |= (1u << SH_ADD_ATK_PCT);
                sb.add_vals[SH_ADD_ATK_PCT] = atk_pct;
            }
            if (fabs(aspd_delta) > 1e-6) {
                sb.add_mask |= (1u << SH_ADD_ASPD);
                sb.add_vals[SH_ADD_ASPD] = aspd_delta;
            }
            if (sb.add_mask != 0u) sh_unit_add_buff(b, u, &sb);
        }
    }

    if (u->stat_attacks > rt->last_stat_attacks) {
        int32_t da = u->stat_attacks - rt->last_stat_attacks;
        rt->last_stat_attacks = u->stat_attacks;
        if (rt->spec.sp_on_attack_to_owner > 0.0 && unit_live(b, rt->owner_slot)) {
            ShUnit *owner = &b->units[rt->owner_slot];
            if (owner->has_skill && owner->ally_idx >= 0 && b->ally_ranges) {
                ShSkill *sk = &b->ally_ranges[owner->ally_idx].skill;
                if (sk->enabled && !sk->active) {
                    sk->sp += rt->spec.sp_on_attack_to_owner * (double)da;
                    if (sk->sp > sk->sp_cost) sk->sp = sk->sp_cost;
                }
            }
        }
    }
}

static void tick_manifold_clone(ShTokenManager *mgr, ShBattle *b, ShTokenRuntime *rt, ShUnit *u) {
    if (!rt->manifold_copied && !rt->is_clone && rt->spec.auto_copy_on_deploy) {
        int32_t tgt = sh_token_pick_copy_target(b, u->slot);
        if (tgt >= 0) sh_token_manifold_copy(mgr, b, u->slot, tgt);
        return;
    }
    if (!rt->manifold_copied) return;

    if (u->stat_attacks > rt->last_stat_attacks) {
        int32_t da = u->stat_attacks - rt->last_stat_attacks;
        rt->last_stat_attacks = u->stat_attacks;
        for (int32_t k = 0; k < da && u->alive; k++) {
            rt->manifold_atk_count++;
            if (rt->manifold_ranged) {
                if (!rt->is_clone && rt->spec.split_every > 0 &&
                    (rt->manifold_atk_count % rt->spec.split_every) == 0) {
                    manifold_spawn_split_clone(mgr, b, rt, u);
                }
            } else {
                /* Melee copy steals ATK/DEF from nearest/blocked enemy */
                int32_t victim = -1;
                if (u->blocking_count > 0 && u->ally_idx >= 0 && b->ally_ranges) {
                    victim = b->ally_ranges[u->ally_idx].blocking[0];
                } else {
                    double bd = INFINITY;
                    for (int32_t i = 0; i < b->enemy_count; i++) {
                        int32_t eslot = b->enemy_slots[i];
                        ShUnit *e = &b->units[eslot];
                        if (!e->alive || e->hidden) continue;
                        double d = sh_hypot_fast(e->x - u->x, e->y - u->y);
                        if (d < bd) { bd = d; victim = eslot; }
                    }
                }
                if (victim >= 0 && valid_slot(b, victim) && b->units[victim].alive) {
                    double ga = rt->spec.steal_atk;
                    double rem_a = rt->spec.steal_atk_max - rt->manifold_stolen_atk;
                    if (ga > rem_a) ga = rem_a;
                    if (ga < 0.0) ga = 0.0;

                    double gd = rt->spec.steal_def;
                    double rem_d = rt->spec.steal_def_max - rt->manifold_stolen_def;
                    if (gd > rem_d) gd = rem_d;
                    if (gd < 0.0) gd = 0.0;

                    if (ga > 0.0 || gd > 0.0) {
                        rt->manifold_stolen_atk += ga;
                        rt->manifold_stolen_def += gd;
                        ShBuff sb;
                        memset(&sb, 0, sizeof(sb));
                        sb.key_hash = sh_key_hash("mlyss:steal");
                        sb.source_uid = u->slot;
                        sb.duration = INFINITY;
                        sb.time_left = INFINITY;
                        sb.stacks = 1;
                        sb.max_stacks = 1;
                        sb.refresh = SH_REFRESH_REPLACE;
                        sb.add_mask = (1u << SH_ADD_ATK_FLAT) | (1u << SH_ADD_DEF_FLAT);
                        sb.add_vals[SH_ADD_ATK_FLAT] = rt->manifold_stolen_atk;
                        sb.add_vals[SH_ADD_DEF_FLAT] = rt->manifold_stolen_def;
                        sh_unit_add_buff(b, u, &sb);

                        ShBuff db;
                        memset(&db, 0, sizeof(db));
                        db.key_hash = sh_key_hash("mlyss:stolen");
                        db.source_uid = u->slot;
                        db.duration = INFINITY;
                        db.time_left = INFINITY;
                        db.stacks = 1;
                        db.max_stacks = 1;
                        db.refresh = SH_REFRESH_REPLACE;
                        db.add_mask = (1u << SH_ADD_ATK_FLAT) | (1u << SH_ADD_DEF_FLAT);
                        db.add_vals[SH_ADD_ATK_FLAT] = -ga;
                        db.add_vals[SH_ADD_DEF_FLAT] = -gd;
                        sh_unit_add_buff(b, &b->units[victim], &db);
                    }
                }
            }
        }
    }
}

static void tick_vigil_wolf(ShBattle *b, ShTokenRuntime *rt, ShUnit *u, double dt) {
    if (rt->spec.wolf_interval > 0.0 && rt->wolf_shadows < rt->spec.wolf_max_shadows) {
        rt->wolf_grow_acc += dt;
        if (rt->wolf_grow_acc + 1e-9 >= rt->spec.wolf_interval) {
            rt->wolf_grow_acc -= rt->spec.wolf_interval;
            wolf_apply_shadows(b, rt, rt->wolf_shadows + 1);
        }
    }
    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.def_ignore_flat =
            (u->blocking_count > 0) ? rt->spec.wolf_def_pen_flat : 0.0;
    }
    /* Owner S3 bonus arts damage on attacks against wolf-blocked enemies */
    if (u->stat_attacks > rt->last_stat_attacks) {
        int32_t da = u->stat_attacks - rt->last_stat_attacks;
        rt->last_stat_attacks = u->stat_attacks;
        if (rt->spec.wolf_owner_s3_scale > 0.0 && u->blocking_count > 0 &&
            unit_live(b, rt->owner_slot)) {
            ShUnit *o = &b->units[rt->owner_slot];
            bool skill_on = (o->has_skill && o->ally_idx >= 0 && b->ally_ranges &&
                             b->ally_ranges[o->ally_idx].skill.active);
            if (skill_on) {
                double bonus = sh_unit_stats_fast(b, o)->atk * rt->spec.wolf_owner_s3_scale;
                int32_t tgt = b->ally_ranges[u->ally_idx].blocking[0];
                if (valid_slot(b, tgt) && b->units[tgt].alive) {
                    int32_t bites = rt->wolf_shadows > 0 ? rt->wolf_shadows : 1;
                    for (int32_t k = 0; k < da * bites && b->units[tgt].alive; k++) {
                        sh_deal_damage(b, u->slot, tgt, bonus, SH_DMG_ARTS,
                                       1.0, 0.0, 0.0, 0.0, 0.0, true);
                    }
                }
            }
        }
    }
}

static void tick_yan_guard(ShBattle *b, ShTokenRuntime *rt, ShUnit *u, double dt) {
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    bool can_act = !(us->flags & (SH_FLAG_STUN | SH_FLAG_FREEZE | SH_FLAG_SLEEP));

    /* 1. Flight tracking toward locked or highest-aggro enemy */
    int32_t track_slot = -1;
    if (rt->yan_channeling && valid_slot(b, rt->yan_lock_slot) &&
        enemy_selectable(b, &b->units[rt->yan_lock_slot], true, false)) {
        track_slot = rt->yan_lock_slot;
    } else {
        track_slot = yanyou_top_aggro_enemy(b, u);
    }

    if (can_act && !(us->flags & SH_FLAG_NO_MOVE) && rt->spec.yan_move_speed > 0.0 && track_slot >= 0) {
        const ShUnit *tgt = &b->units[track_slot];
        double dx = tgt->x - u->x;
        double dy = (tgt->y + rt->spec.yan_hover_dy) - u->y;
        double d = sh_hypot_fast(dx, dy);
        if (d > SH_YANYOU_STOP_DIST + 1e-6) {
            double step = rt->spec.yan_move_speed * SH_MOVE_SCALE * dt;
            if (step > d - SH_YANYOU_STOP_DIST) step = d - SH_YANYOU_STOP_DIST;
            u->x = clamp_d(u->x + (dx / d) * step, (double)b->cfg.rect.c0, (double)b->cfg.rect.c1);
            u->y = clamp_d(u->y + (dy / d) * step, (double)b->cfg.rect.r0, (double)b->cfg.rect.r1);
            u->tile_c = (int16_t)sh_js_round_i32(u->x);
            u->tile_r = (int16_t)sh_js_round_i32(u->y);
        }
    }
    yanyou_refresh_range(b, rt, u);

    /* 2. Elemental Fragile aura within 1.5 tiles */
    rt->aura_acc += dt;
    if (rt->spec.yan_fragile_val > 0.0 && rt->aura_acc + 1e-9 >= SH_YANYOU_AURA_PERIOD) {
        rt->aura_acc = 0.0;
        rt->aura_pulses++;
        double rad = rt->spec.yan_fragile_radius > 0.0 ? rt->spec.yan_fragile_radius : SH_YANYOU_FRAGILE_RADIUS;
        for (int32_t i = 0; i < b->enemy_count; i++) {
            int32_t eslot = b->enemy_slots[i];
            ShUnit *e = &b->units[eslot];
            if (!e->alive || e->hidden) continue;
            if (sh_body_dist(e, u->x, u->y) <= rad + 1e-9) {
                sh_unit_apply_status(b, e, SH_STATUS_ELEM_FRAGILE,
                                     2.0 * SH_YANYOU_AURA_PERIOD, rt->spec.yan_fragile_val, u->slot);
            }
        }
    }

    /* 3. Attach burn element on native 3-target attacks */
    if (u->stat_attacks > rt->last_stat_attacks) {
        int32_t da = u->stat_attacks - rt->last_stat_attacks;
        rt->last_stat_attacks = u->stat_attacks;
        if (rt->spec.yan_burn_ratio > 0.0) {
            double burn_amt = us->atk * rt->spec.yan_burn_ratio;
            double rad = (u->ally_idx >= 0 && b->ally_ranges && b->ally_ranges[u->ally_idx].base.range_radius > 0.0)
                ? b->ally_ranges[u->ally_idx].base.range_radius : 2.0;
            int32_t max_t = (u->ally_idx >= 0 && b->ally_ranges && b->ally_ranges[u->ally_idx].profile.max_targets > 0)
                ? b->ally_ranges[u->ally_idx].profile.max_targets : 3;
            for (int32_t a = 0; a < da; a++) {
                int32_t applied = 0;
                for (int32_t i = 0; i < b->enemy_count && applied < max_t; i++) {
                    int32_t eslot = b->enemy_slots[i];
                    ShUnit *e = &b->units[eslot];
                    if (!enemy_selectable(b, e, true, false)) continue;
                    if (sh_body_dist(e, u->x, u->y) <= rad + 0.5 + 1e-9) {
                        sh_apply_element(b, u->slot, eslot, SH_ELEM_BURN, burn_amt);
                        rt->yan_burn_procs++;
                        applied++;
                    }
                }
            }
        }
    }

    /* 4. Optional Flame Channel (cooldown 15s, up to 20s, 0.6x ATK arts + burn / sec) */
    if (rt->spec.yan_flame_cd > 0.0 && rt->spec.yan_flame_dur > 0.0 && rt->spec.yan_flame_scale > 0.0) {
        if (rt->yan_channeling) {
            bool silenced = (us->flags & SH_FLAG_SILENCE) != 0u;
            bool lock_ok = valid_slot(b, rt->yan_lock_slot) &&
                           enemy_selectable(b, &b->units[rt->yan_lock_slot], true, false);
            rt->yan_flame_left -= dt;
            if (silenced || !lock_ok || rt->yan_flame_left <= 1e-9) {
                rt->yan_channeling = false;
                rt->yan_lock_slot = -1;
                rt->yan_flame_cd_left = rt->spec.yan_flame_cd;
                if (u->ally_idx >= 0 && b->ally_ranges) {
                    b->ally_ranges[u->ally_idx].profile.no_attack = false;
                }
            } else if (can_act) {
                rt->yan_flame_acc += dt;
                if (rt->yan_flame_acc + 1e-9 >= 1.0) {
                    rt->yan_flame_acc -= 1.0;
                    const ShUnit *lt = &b->units[rt->yan_lock_slot];
                    double lx = lt->x, ly = lt->y;
                    double fr = rt->spec.yan_flame_radius > 0.0 ? rt->spec.yan_flame_radius : 1.0;
                    double dmg = us->atk * rt->spec.yan_flame_scale;
                    double burn = us->atk * rt->spec.yan_burn_ratio;
                    for (int32_t i = 0; i < b->enemy_count; i++) {
                        int32_t eslot = b->enemy_slots[i];
                        ShUnit *e = &b->units[eslot];
                        if (!e->alive || e->hidden) continue;
                        if (eslot == rt->yan_lock_slot || sh_body_dist(e, lx, ly) <= fr + 1e-9) {
                            double dealt = sh_deal_damage(b, u->slot, eslot, dmg, SH_DMG_ARTS,
                                                          1.0, 0.0, 0.0, 0.0, 0.0, true);
                            if (dealt > 0.0 && e->alive && burn > 0.0) {
                                sh_apply_element(b, u->slot, eslot, SH_ELEM_BURN, burn);
                                rt->yan_burn_procs++;
                            }
                        }
                    }
                }
            }
        } else if (can_act && !(us->flags & SH_FLAG_SILENCE)) {
            rt->yan_flame_cd_left -= dt;
            if (rt->yan_flame_cd_left <= 1e-9 && track_slot >= 0) {
                const ShUnit *lt = &b->units[track_slot];
                double rad = (u->ally_idx >= 0 && b->ally_ranges && b->ally_ranges[u->ally_idx].base.range_radius > 0.0)
                    ? b->ally_ranges[u->ally_idx].base.range_radius : 2.0;
                if (sh_body_dist(lt, u->x, u->y) <= rad + 0.5 + 1e-9) {
                    rt->yan_channeling = true;
                    rt->yan_lock_slot = track_slot;
                    rt->yan_flame_left = rt->spec.yan_flame_dur;
                    rt->yan_flame_acc = 1.0; /* immediate first tick */
                    if (u->ally_idx >= 0 && b->ally_ranges) {
                        b->ally_ranges[u->ally_idx].profile.no_attack = true;
                    }
                }
            }
        }
    }
}

static void tokens_on_tick(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShTokenManager *mgr = (ShTokenManager *)user_ctx;
    if (!mgr || !b || b->finished) return;
    double dt = (ctx && ctx->dt > 0.0) ? ctx->dt : b->dt;

    /* Snapshot count so newly spawned split clones don't iterate twice in same tick */
    int32_t snap_count = mgr->count;
    for (int32_t i = 0; i < snap_count; i++) {
        ShTokenRuntime *rt = &mgr->slots[i];
        if (!rt->active || !valid_slot(b, rt->unit_slot)) continue;
        ShUnit *u = &b->units[rt->unit_slot];

        /* Detect owner death natively (when battle.c kills owner without emitting SH_HOOK_DEATH) */
        if (rt->owner_slot >= 0 && valid_slot(b, rt->owner_slot)) {
            const ShUnit *ou = &b->units[rt->owner_slot];
            bool owner_died = (rt->owner_was_alive && !ou->alive) ||
                              (rt->owner_deploy_seq > 0 && ou->deploy_seq > rt->owner_deploy_seq);
            if (owner_died) {
                rt->owner_was_alive = ou->alive;
                rt->owner_deploy_seq = ou->deploy_seq;
                sh_tokens_on_owner_death(mgr, b, rt->owner_slot);
                if (!rt->active) continue;
            } else if (ou->alive) {
                rt->owner_was_alive = true;
                rt->owner_deploy_seq = ou->deploy_seq;
            }
        }

        /* Forward any native kills on this token */
        if (u->stat_kills > rt->last_stat_kills) {
            int32_t dk = u->stat_kills - rt->last_stat_kills;
            rt->last_stat_kills = u->stat_kills;
            for (int32_t k = 0; k < dk; k++) emit_summon_kill(mgr, b, rt, -1);
        }

        /* Detect battle-start deployment for pre-spawned tokens */
        if (u->alive && u->deployed && (!rt->deploy_init_done || u->deploy_seq != rt->last_deploy_seq)) {
            init_on_deploy(mgr, b, rt, false);
        }

        /* Detect native death on Vigil Wolf or auto-respawning tokens */
        if (!u->alive && rt->was_alive) {
            rt->was_alive = false;
            if (rt->spec.archetype == SH_TOK_VIGIL_WOLF && !rt->wolf_tactical) {
                bool owner_ok = (rt->owner_slot < 0) || unit_live(b, rt->owner_slot);
                if (rt->wolf_shadows > 1) {
                    /* Absorb fatal hit by consuming 1 shadow and reviving immediately */
                    rt->wolf_fatal_absorbs++;
                    u->alive = true;
                    u->deployed = true;
                    u->removed = false;
                    if (sh_grid_in_bounds(u->tile_r, u->tile_c)) {
                        int32_t k = u->tile_r * SH_COLS + u->tile_c;
                        if (b->occ[k] < 0) b->occ[k] = (int16_t)u->slot;
                    }
                    wolf_apply_shadows(b, rt, rt->wolf_shadows - 1);
                    u->hp = sh_unit_stats(b, u)->max_hp;
                    rt->was_alive = true;
                } else if (owner_ok) {
                    /* Last shadow lost -> Tactical Point form */
                    u->removed = false;
                    rt->wolf_tactical = true;
                    wolf_apply_shadows(b, rt, 0);
                    double iv = rt->spec.wolf_interval > 0.0 ? rt->spec.wolf_interval : 25.0;
                    rt->wolf_tactical_until = b->time + iv;
                }
            } else if (!rt->is_clone && !rt->docked && rt->spec.respawn_delay > 0.0) {
                bool owner_ok = (rt->owner_slot < 0) || unit_live(b, rt->owner_slot);
                if (owner_ok) {
                    u->removed = false;
                    rt->respawn_pending = true;
                    rt->respawn_at = b->time + rt->spec.respawn_delay;
                }
            }
        }

        /* Handle Tactical Point return for Vigil Wolf */
        if (rt->spec.archetype == SH_TOK_VIGIL_WOLF && rt->wolf_tactical && !u->alive && !u->removed) {
            if (b->time + 1e-9 >= rt->wolf_tactical_until) {
                sh_token_wolf_return_now(mgr, b, u->slot);
            }
            continue;
        }

        /* Handle delayed auto-respawn (e.g. Manifold, Seaborn) */
        if (rt->respawn_pending && !u->alive && !u->removed) {
            bool owner_ok = (rt->owner_slot < 0) || unit_live(b, rt->owner_slot);
            if (owner_ok && b->time + 1e-9 >= rt->respawn_at) {
                if (rt->spec.archetype == SH_TOK_CLONE_COPY) {
                    manifold_reset_uncopied(b, rt, u);
                }
                deploy_token_now(mgr, b, rt, false);
            }
            continue;
        }

        if (!u->alive || !u->deployed) continue;
        rt->was_alive = true;

        /* Timed expiry check */
        if (rt->expires_at > 0.0 && b->time + 1e-9 >= rt->expires_at) {
            mgr->total_expired++;
            sh_token_retreat(mgr, b, u->slot, true);
            continue;
        }

        /* Archetype-specific tick logic */
        switch (rt->spec.archetype) {
            case SH_TOK_HEAL_DRONE:
                tick_heal_drone(b, rt, u, dt);
                break;
            case SH_TOK_SUMMON_RANGED:
                tick_ranged_aura(b, rt, u, dt);
                break;
            case SH_TOK_CLONE_COPY:
                tick_manifold_clone(mgr, b, rt, u);
                break;
            case SH_TOK_MINE_TRAP:
                tick_mine_trap(mgr, b, rt, u);
                break;
            case SH_TOK_TURRET_SUMMON:
                tick_turret_summon(b, rt, u);
                break;
            case SH_TOK_VIGIL_WOLF:
                tick_vigil_wolf(b, rt, u, dt);
                break;
            case SH_TOK_YAN_GUARD:
                tick_yan_guard(b, rt, u, dt);
                break;
            default:
                break;
        }
    }
}

static void tokens_on_kill(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShTokenManager *mgr = (ShTokenManager *)user_ctx;
    if (!mgr || !b || !ctx) return;
    int32_t kslot = ctx->source_slot >= 0 ? ctx->source_slot : ctx->credit_slot;
    ShTokenRuntime *rt = find_rt_mut(mgr, kslot);
    if (!rt || rt->owner_slot < 0) return;
    if (valid_slot(b, kslot)) {
        rt->last_stat_kills = b->units[kslot].stat_kills;
    }
    emit_summon_kill(mgr, b, rt, ctx->target_slot);
}

static void tokens_on_death(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShTokenManager *mgr = (ShTokenManager *)user_ctx;
    if (!mgr || !b || !ctx) return;
    int32_t dead_slot = ctx->unit_slot >= 0 ? ctx->unit_slot : ctx->target_slot;
    if (!valid_slot(b, dead_slot)) return;
    sh_tokens_on_owner_death(mgr, b, dead_slot);
}

static void tokens_on_fatal(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShTokenManager *mgr = (ShTokenManager *)user_ctx;
    if (!mgr || !b || !ctx || ctx->prevented) return;
    int32_t uslot = ctx->unit_slot >= 0 ? ctx->unit_slot : ctx->target_slot;
    ShTokenRuntime *rt = find_rt_mut(mgr, uslot);
    if (!rt) return;

    if (rt->spec.archetype == SH_TOK_VIGIL_WOLF && rt->wolf_shadows > 1) {
        ctx->prevented = true;
        rt->wolf_fatal_absorbs++;
        wolf_apply_shadows(b, rt, rt->wolf_shadows - 1);
        ShUnit *u = &b->units[uslot];
        u->hp = sh_unit_stats(b, u)->max_hp;
        return;
    }
    if (rt->spec.archetype == SH_TOK_MINE_TRAP || rt->spec.countdown) {
        ctx->prevented = true;
        ShUnit *u = &b->units[uslot];
        u->hp = sh_unit_stats(b, u)->max_hp;
    }
}

static void tokens_on_damaged(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShTokenManager *mgr = (ShTokenManager *)user_ctx;
    if (!mgr || !b || !ctx) return;
    if (ctx->source_slot < 0 || !valid_slot(b, ctx->target_slot)) return;

    ShTokenRuntime *rt = find_rt_mut(mgr, ctx->source_slot);
    if (!rt) return;

    /* Yan Guard burn on every damage dealt */
    if (rt->spec.archetype == SH_TOK_YAN_GUARD && rt->spec.yan_burn_ratio > 0.0) {
        ShUnit *t = &b->units[ctx->target_slot];
        if (t->side == SH_SIDE_ENEMY && t->alive && t->hp > 0.0 &&
            ctx->dmg_type != SH_DMG_ELEMENTAL && ctx->amount > 0.0) {
            ShUnit *u = &b->units[rt->unit_slot];
            double burn = sh_unit_stats_fast(b, u)->atk * rt->spec.yan_burn_ratio;
            sh_apply_element(b, u->slot, t->slot, SH_ELEM_BURN, burn);
            rt->yan_burn_procs++;
        }
    }
}

static void tokens_on_elem_hit(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShTokenManager *mgr = (ShTokenManager *)user_ctx;
    if (!mgr || !b || !ctx) return;
    int32_t tslot = ctx->target_slot >= 0 ? ctx->target_slot : ctx->unit_slot;
    ShTokenRuntime *rt = find_rt_mut(mgr, tslot);
    if (!rt) return;
    if (rt->spec.archetype == SH_TOK_YAN_GUARD || rt->spec.archetype == SH_TOK_MINE_TRAP) {
        ctx->cancel = true;
    }
}

static void tokens_on_skill_start(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShTokenManager *mgr = (ShTokenManager *)user_ctx;
    if (!mgr || !b || !ctx) return;
    int32_t owner_slot = ctx->unit_slot >= 0 ? ctx->unit_slot : ctx->source_slot;
    if (!valid_slot(b, owner_slot)) return;

    for (int32_t i = 0; i < mgr->count; i++) {
        ShTokenRuntime *rt = &mgr->slots[i];
        if (!rt->active || rt->owner_slot != owner_slot) continue;
        if (!rt->spec.respawn_on_owner_skill && !rt->docked) continue;
        if (!valid_slot(b, rt->unit_slot)) continue;
        ShUnit *u = &b->units[rt->unit_slot];
        if (!u->alive || rt->docked) {
            deploy_token_now(mgr, b, rt, false);
        }
    }
}

static void tokens_on_skill_end(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShTokenManager *mgr = (ShTokenManager *)user_ctx;
    if (!mgr || !b || !ctx) return;
    int32_t owner_slot = ctx->unit_slot >= 0 ? ctx->unit_slot : ctx->source_slot;
    if (!valid_slot(b, owner_slot)) return;

    for (int32_t i = 0; i < mgr->count; i++) {
        ShTokenRuntime *rt = &mgr->slots[i];
        if (!rt->active || rt->owner_slot != owner_slot || !rt->spec.bind_to_owner_skill) continue;
        if (valid_slot(b, rt->unit_slot) && b->units[rt->unit_slot].alive) {
            sh_token_retreat(mgr, b, rt->unit_slot, true);
        }
    }
}

/* =========================================================================
 * Public Token Manager API
 * ========================================================================= */

void sh_tokens_init(ShTokenManager *mgr) {
    if (!mgr) return;
    memset(mgr, 0, sizeof(*mgr));
    for (int32_t i = 0; i < SH_MAX_TOKENS; i++) {
        mgr->slots[i].unit_slot = -1;
        mgr->slots[i].owner_slot = -1;
        mgr->slots[i].yan_lock_slot = -1;
    }
}

bool sh_tokens_install(ShTokenManager *mgr, ShBattle *b, ShHookBus *bus) {
    if (!mgr || !b || !bus) return false;
    if (mgr->installed) sh_tokens_uninstall(mgr);

    mgr->battle = b;
    mgr->bus = bus;
    mgr->h_tick        = sh_hooks_on(bus, SH_HOOK_TICK, tokens_on_tick, mgr, -10, -1, false);
    mgr->h_kill        = sh_hooks_on(bus, SH_HOOK_KILL, tokens_on_kill, mgr, -100, -1, false);
    mgr->h_death       = sh_hooks_on(bus, SH_HOOK_DEATH, tokens_on_death, mgr, -20, -1, false);
    mgr->h_fatal       = sh_hooks_on(bus, SH_HOOK_FATAL, tokens_on_fatal, mgr, -50, -1, false);
    mgr->h_damaged     = sh_hooks_on(bus, SH_HOOK_DAMAGED, tokens_on_damaged, mgr, -10, -1, false);
    mgr->h_elem_hit    = sh_hooks_on(bus, SH_HOOK_ELEMENT_HIT, tokens_on_elem_hit, mgr, 1000, -1, false);
    mgr->h_skill_start = sh_hooks_on(bus, SH_HOOK_SKILL_START, tokens_on_skill_start, mgr, -10, -1, false);
    mgr->h_skill_end   = sh_hooks_on(bus, SH_HOOK_SKILL_END, tokens_on_skill_end, mgr, -10, -1, false);
    mgr->installed = true;
    return true;
}

void sh_tokens_uninstall(ShTokenManager *mgr) {
    if (!mgr || !mgr->installed) return;
    if (mgr->bus) {
        if (mgr->h_tick)        sh_hooks_off(mgr->bus, mgr->h_tick);
        if (mgr->h_kill)        sh_hooks_off(mgr->bus, mgr->h_kill);
        if (mgr->h_death)       sh_hooks_off(mgr->bus, mgr->h_death);
        if (mgr->h_fatal)       sh_hooks_off(mgr->bus, mgr->h_fatal);
        if (mgr->h_damaged)     sh_hooks_off(mgr->bus, mgr->h_damaged);
        if (mgr->h_elem_hit)    sh_hooks_off(mgr->bus, mgr->h_elem_hit);
        if (mgr->h_skill_start) sh_hooks_off(mgr->bus, mgr->h_skill_start);
        if (mgr->h_skill_end)   sh_hooks_off(mgr->bus, mgr->h_skill_end);
    }
    mgr->h_tick = mgr->h_kill = mgr->h_death = mgr->h_fatal = 0;
    mgr->h_damaged = mgr->h_elem_hit = mgr->h_skill_start = mgr->h_skill_end = 0;
    mgr->battle = NULL;
    mgr->bus = NULL;
    mgr->installed = false;
}

int32_t sh_token_spawn(ShTokenManager *mgr, ShBattle *b,
                       int32_t owner_slot, int32_t player_idx,
                       int32_t row, int32_t col, ShDir dir,
                       const ShTokenSpec *spec) {
    if (!mgr || !b || !spec) return -1;
    if (player_idx < 0 && valid_slot(b, owner_slot)) {
        player_idx = b->units[owner_slot].player_idx;
    }
    if (player_idx < 0 || player_idx >= b->player_count) return -1;

    ShTokenRuntime *rt = alloc_rt(mgr);
    if (!rt) return -1;

    ShTokenSpec resolved = *spec;
    ShUnitBase base = resolved.base;
    ShAttackProfile prof = resolved.profile;

    /* Copy / scale stats from owner if requested */
    if (resolved.copy_owner_stats && valid_slot(b, owner_slot)) {
        const ShUnitStats *os = sh_unit_stats_fast(b, &b->units[owner_slot]);
        base.max_hp = os->max_hp * (resolved.owner_hp_scale > 0.0 ? resolved.owner_hp_scale : 1.0);
        if (base.max_hp < 1.0) base.max_hp = 1.0;
        base.atk = os->atk * (resolved.owner_atk_scale > 0.0 ? resolved.owner_atk_scale : 1.0);
        base.def = os->def * (resolved.owner_def_scale >= 0.0 ? resolved.owner_def_scale : 1.0);
        base.res = os->res * (resolved.owner_res_scale >= 0.0 ? resolved.owner_res_scale : 1.0);
    }

    const int32_t *range_ptr = resolved.rel_range_count > 0 ? resolved.rel_range_rc : k_range_self;
    int32_t range_cnt = resolved.rel_range_count > 0 ? resolved.rel_range_count : 1;

    /* Inherit owner's relative range if requested */
    int32_t inherited_rc[SH_MAX_RANGE_CELLS * 2];
    if (resolved.owner_range && valid_slot(b, owner_slot)) {
        const ShUnit *ou = &b->units[owner_slot];
        if (ou->ally_idx >= 0 && b->ally_ranges && b->ally_ranges[ou->ally_idx].rel_range_count > 0) {
            const ShAllyRange *oar = &b->ally_ranges[ou->ally_idx];
            range_cnt = oar->rel_range_count;
            for (int32_t i = 0; i < range_cnt * 2; i++) inherited_rc[i] = oar->rel_range_rc[i];
            range_ptr = inherited_rc;
        }
    }

    int32_t slot = sh_battle_add_ally(b, player_idx, SH_KIND_TOKEN,
                                      row, col, dir, resolved.ground,
                                      &base, &prof, NULL, range_ptr, range_cnt);
    if (slot < 0) return -1;

    ShUnit *u = &b->units[slot];
    u->owner_slot = (int16_t)(valid_slot(b, owner_slot) ? owner_slot : -1);
    u->tile_r = (int16_t)row;
    u->tile_c = (int16_t)col;
    u->home_r = (int16_t)row;
    u->home_c = (int16_t)col;
    u->x = (double)col;
    u->y = (double)row;
    u->dir = (uint8_t)dir;
    u->motion = resolved.flying ? SH_MOTION_FLY : SH_MOTION_GROUND;
    u->defer_deploy = resolved.defer_deploy;
    if (resolved.defer_deploy) {
        u->alive = false;
        u->deployed = false;
        u->removed = false;
    }

    rt->active = true;
    rt->is_clone = mgr->spawning_clone;
    rt->docked = resolved.defer_deploy;
    rt->unit_slot = slot;
    rt->owner_slot = u->owner_slot;
    rt->player_idx = player_idx;
    rt->spawn_order = ++mgr->next_spawn_order;
    rt->spec = resolved;
    rt->owner_was_alive = (rt->owner_slot >= 0 && valid_slot(b, rt->owner_slot))
        ? b->units[rt->owner_slot].alive : false;
    rt->owner_deploy_seq = (rt->owner_slot >= 0 && valid_slot(b, rt->owner_slot))
        ? b->units[rt->owner_slot].deploy_seq : 0;

    /* Snapshot original Manifold state for uncopied respawns */
    if (resolved.archetype == SH_TOK_CLONE_COPY && u->ally_idx >= 0 && b->ally_ranges) {
        const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
        rt->manifold_orig_base = ar->base;
        rt->manifold_orig_profile = ar->profile;
        rt->manifold_orig_range_count = ar->rel_range_count;
        memcpy(rt->manifold_orig_range_rc, ar->rel_range_rc, sizeof(rt->manifold_orig_range_rc));
    }

    mgr->total_spawned++;

    if (b->started && !resolved.defer_deploy) {
        deploy_token_now(mgr, b, rt, false);
    }
    return slot;
}

int32_t sh_token_release_docked(ShTokenManager *mgr, ShBattle *b,
                                int32_t owner_slot, ShTokenArchetype archetype) {
    if (!mgr || !b) return -1;
    for (int32_t i = 0; i < mgr->count; i++) {
        ShTokenRuntime *rt = &mgr->slots[i];
        if (!rt->active || rt->owner_slot != owner_slot) continue;
        if (archetype != SH_TOK_NONE && rt->spec.archetype != archetype) continue;
        if (!valid_slot(b, rt->unit_slot)) continue;
        ShUnit *u = &b->units[rt->unit_slot];
        if (rt->docked || (!u->alive && !u->removed)) {
            deploy_token_now(mgr, b, rt, false);
            return rt->unit_slot;
        }
    }
    return -1;
}

bool sh_token_retreat(ShTokenManager *mgr, ShBattle *b, int32_t token_slot, bool permanent) {
    if (!mgr || !b || !valid_slot(b, token_slot)) return false;
    ShUnit *u = &b->units[token_slot];
    ShTokenRuntime *rt = find_rt_mut(mgr, token_slot);

    if (u->alive) {
        sh_battle_kill_unit(b, token_slot, -1);
    } else if (sh_grid_in_bounds(u->tile_r, u->tile_c) &&
               b->occ[u->tile_r * SH_COLS + u->tile_c] == u->slot) {
        b->occ[u->tile_r * SH_COLS + u->tile_c] = -1;
        b->block_zone_dirty = true;
        b->block_gen++;
    }
    u->removed = permanent;

    if (rt) {
        rt->was_alive = false;
        rt->yan_channeling = false;
        rt->yan_lock_slot = -1;
        if (permanent) {
            rt->wolf_tactical = false;
            rt->respawn_pending = false;
            rt->docked = false;
            rt->active = false;
        }
    }
    return true;
}

int32_t sh_tokens_on_owner_death(ShTokenManager *mgr, ShBattle *b, int32_t owner_slot) {
    if (!mgr || !b || owner_slot < 0) return 0;
    int32_t retreated = 0;
    for (int32_t i = 0; i < mgr->count; i++) {
        ShTokenRuntime *rt = &mgr->slots[i];
        if (!rt->active || rt->owner_slot != owner_slot) continue;
        if (!rt->spec.leaves_with_owner || rt->spec.persistent) continue;
        if (!valid_slot(b, rt->unit_slot)) continue;
        ShUnit *u = &b->units[rt->unit_slot];
        bool had_presence = u->alive || rt->wolf_tactical || rt->respawn_pending;
        rt->wolf_tactical = false;
        rt->respawn_pending = false;
        if (had_presence) {
            sh_token_retreat(mgr, b, rt->unit_slot, true);
            retreated++;
            mgr->total_owner_cleanups++;
        }
    }
    return retreated;
}

/* =========================================================================
 * Manifold Clone Copy (Chebyshev -> higher base ATK -> lower id)
 * ========================================================================= */

int32_t sh_token_pick_copy_target(const ShBattle *b, int32_t token_slot) {
    if (!valid_slot(b, token_slot)) return -1;
    const ShUnit *tok = &b->units[token_slot];

    int32_t best_slot = -1;
    int32_t best_dist = INT32_MAX;
    double best_atk = -INFINITY;
    int32_t best_id = INT32_MAX;

    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t aslot = b->ally_slots[i];
        const ShUnit *a = &b->units[aslot];
        if (a->kind != SH_KIND_OP || !a->alive || !a->deployed || a->removed || a->hidden) continue;
        if (aslot == tok->owner_slot || aslot == token_slot) continue;
        if (a->player_idx != tok->player_idx) continue;

        int32_t dr = a->tile_r - tok->tile_r;
        int32_t dc = a->tile_c - tok->tile_c;
        if (dr < 0) dr = -dr;
        if (dc < 0) dc = -dc;
        int32_t cheb = dr > dc ? dr : dc;

        const ShUnitBase *ab = sh_unit_base_ro(b, a);
        double base_atk = ab ? ab->atk : 0.0;

        bool better = false;
        if (best_slot < 0) {
            better = true;
        } else if (cheb < best_dist) {
            better = true;
        } else if (cheb == best_dist) {
            if (base_atk > best_atk + 1e-9) {
                better = true;
            } else if (fabs(base_atk - best_atk) <= 1e-9 && a->id < best_id) {
                better = true;
            }
        }
        if (better) {
            best_slot = aslot;
            best_dist = cheb;
            best_atk = base_atk;
            best_id = a->id;
        }
    }
    return best_slot;
}

bool sh_token_manifold_copy(ShTokenManager *mgr, ShBattle *b,
                            int32_t token_slot, int32_t target_slot) {
    if (!mgr || !b || !valid_slot(b, token_slot) || !valid_slot(b, target_slot)) return false;
    ShTokenRuntime *rt = find_rt_mut(mgr, token_slot);
    if (!rt) return false;
    ShUnit *u = &b->units[token_slot];
    const ShUnit *t = &b->units[target_slot];
    if (u->ally_idx < 0 || t->ally_idx < 0 || !b->ally_ranges) return false;

    const ShAllyRange *tar = &b->ally_ranges[t->ally_idx];
    ShAllyRange *uar = &b->ally_ranges[u->ally_idx];
    double scale = rt->spec.copy_scale > 0.0 ? rt->spec.copy_scale : 0.90;

    uar->base.max_hp = tar->base.max_hp * scale;
    if (uar->base.max_hp < 1.0) uar->base.max_hp = 1.0;
    uar->base.atk = tar->base.atk * scale;
    uar->base.def = tar->base.def * scale;
    uar->base.res = tar->base.res * scale;
    uar->base.block_cnt = tar->base.block_cnt;
    uar->base.bat = tar->base.bat;
    uar->base.aspd = tar->base.aspd;

    if (tar->rel_range_count > 0) {
        uar->rel_range_count = tar->rel_range_count;
        memcpy(uar->rel_range_rc, tar->rel_range_rc, sizeof(uar->rel_range_rc));
    }

    bool ranged = tar->profile.ranged || !t->ground;
    uar->profile.ranged = ranged;
    uar->profile.can_hit_fly = ranged ? true : tar->profile.can_hit_fly;
    if (tar->profile.dmg_type != SH_DMG_HEAL && !tar->profile.no_attack && !tar->profile.no_attack_unless_skill) {
        uar->profile.dmg_type = tar->profile.dmg_type;
    }
    uar->profile.is_heal = false;
    uar->profile.no_attack = false;
    uar->profile.no_attack_unless_skill = false;
    uar->profile.max_targets = 1;
    uar->profile.multi_hit = 1;
    uar->profile.splash_radius = 0.0;

    int32_t bi = sh_unit_find_buff(b, u, sh_key_hash("mlyss:steal"));
    if (bi >= 0) sh_unit_remove_buff_idx(b, u, bi);

    sh_unit_mark_dirty(u);
    const ShUnitStats *us = sh_unit_stats(b, u);
    u->hp = us->max_hp;
    sh_unit_refresh_range(b, u);
    b->block_zone_dirty = true;
    b->block_gen++;

    rt->manifold_copied = true;
    rt->manifold_ranged = ranged;
    rt->manifold_copied_id = t->id;
    rt->manifold_atk_count = 0;
    rt->manifold_stolen_atk = 0.0;
    rt->manifold_stolen_def = 0.0;
    rt->last_stat_attacks = u->stat_attacks;
    return true;
}

/* =========================================================================
 * Vigil Wolf Pack Helpers
 * ========================================================================= */

int32_t sh_token_wolf_shadows(const ShTokenManager *mgr, int32_t token_slot) {
    const ShTokenRuntime *rt = sh_token_find_runtime(mgr, token_slot);
    if (!rt || rt->spec.archetype != SH_TOK_VIGIL_WOLF) return 0;
    return rt->wolf_shadows;
}

bool sh_token_wolf_in_tactical(const ShTokenManager *mgr, int32_t token_slot) {
    const ShTokenRuntime *rt = sh_token_find_runtime(mgr, token_slot);
    if (!rt || rt->spec.archetype != SH_TOK_VIGIL_WOLF) return false;
    return rt->wolf_tactical;
}

bool sh_token_wolf_return_now(ShTokenManager *mgr, ShBattle *b, int32_t token_slot) {
    if (!mgr || !b || !valid_slot(b, token_slot)) return false;
    ShTokenRuntime *rt = find_rt_mut(mgr, token_slot);
    if (!rt || rt->spec.archetype != SH_TOK_VIGIL_WOLF || !rt->wolf_tactical) return false;
    if (rt->owner_slot >= 0 && !unit_live(b, rt->owner_slot)) return false;

    ShUnit *u = &b->units[token_slot];
    if (u->removed) return false;
    if (sh_grid_in_bounds(u->home_r, u->home_c)) {
        int32_t k = u->home_r * SH_COLS + u->home_c;
        if (b->occ[k] >= 0 && b->occ[k] != u->slot) return false;
    }

    rt->wolf_tactical = false;
    deploy_token_now(mgr, b, rt, true);
    return true;
}

/* =========================================================================
 * Yan Guard (6-tier / 9-tier Yan Bond Summon)
 * ========================================================================= */

int32_t sh_token_spawn_yan_guard(ShTokenManager *mgr, ShBattle *b,
                                 int32_t player_idx,
                                 double yan_hp_sum, double yan_atk_sum,
                                 double atk_mul, double dmg_taken_mul,
                                 int32_t row, int32_t col) {
    if (!mgr || !b || player_idx < 0 || player_idx >= b->player_count) return -1;

    ShTokenSpec spec;
    sh_token_spec_from_official_id(&spec, "enemy_9012_acloon");

    /* Official Yan 6-tier formula: template (12000 HP, 600 ATK) + 30% summed Yan HP/ATK */
    if (yan_hp_sum > 0.0) spec.base.max_hp += 0.30 * yan_hp_sum;
    if (yan_atk_sum > 0.0) spec.base.atk += 0.30 * yan_atk_sum;

    int32_t existing = sh_token_count_active(mgr, -1, SH_TOK_YAN_GUARD);
    spec.yan_hover_dy = (existing == 0) ? 0.0 : ((existing & 1) ? 0.8 : -0.8);

    int32_t slot = sh_token_spawn(mgr, b, -1, player_idx, row, col, SH_DIR_RIGHT, &spec);
    if (slot < 0) return -1;

    ShUnit *u = &b->units[slot];
    if ((atk_mul > 0.0 && fabs(atk_mul - 1.0) > 1e-9) ||
        (dmg_taken_mul >= 0.0 && fabs(dmg_taken_mul - 1.0) > 1e-9)) {
        ShBuff bf;
        memset(&bf, 0, sizeof(bf));
        bf.key_hash = sh_key_hash("bond:yanyou");
        bf.source_uid = slot;
        bf.duration = INFINITY;
        bf.time_left = INFINITY;
        bf.stacks = 1;
        bf.max_stacks = 1;
        bf.refresh = SH_REFRESH_REPLACE;
        bf.persist = true;
        if (atk_mul > 0.0 && fabs(atk_mul - 1.0) > 1e-9) {
            bf.mul_mask |= (1u << SH_MUL_ATK);
            bf.mul_vals[SH_MUL_ATK] = atk_mul;
        }
        if (dmg_taken_mul >= 0.0 && fabs(dmg_taken_mul - 1.0) > 1e-9) {
            bf.mul_mask |= (1u << SH_MUL_DMG_TAKEN);
            bf.mul_vals[SH_MUL_DMG_TAKEN] = dmg_taken_mul;
        }
        sh_unit_add_buff(b, u, &bf);
        u->hp = sh_unit_stats(b, u)->max_hp;
    }
    return slot;
}

/* =========================================================================
 * Query Helpers
 * ========================================================================= */

const ShTokenRuntime *sh_token_find_runtime(const ShTokenManager *mgr, int32_t unit_slot) {
    if (!mgr || unit_slot < 0) return NULL;
    for (int32_t i = 0; i < mgr->count; i++) {
        if (mgr->slots[i].active && mgr->slots[i].unit_slot == unit_slot) {
            return &mgr->slots[i];
        }
    }
    return NULL;
}

int32_t sh_token_count_active(const ShTokenManager *mgr, int32_t owner_slot,
                              ShTokenArchetype archetype) {
    if (!mgr) return 0;
    int32_t n = 0;
    for (int32_t i = 0; i < mgr->count; i++) {
        const ShTokenRuntime *rt = &mgr->slots[i];
        if (!rt->active) continue;
        if (owner_slot >= 0 && rt->owner_slot != owner_slot) continue;
        if (archetype != SH_TOK_NONE && rt->spec.archetype != archetype) continue;
        n++;
    }
    return n;
}
