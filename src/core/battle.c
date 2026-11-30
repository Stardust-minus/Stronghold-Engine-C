/* src/core/battle.c — Ultra-fast, L1-cache-hot, bit-exact C23 Battle simulation engine
 * Exact tick-phase ordering and mechanics matching Stronghold-Protocol (c6f76bcd4) */

#include "stronghold/sh_sim.h"
#include "stronghold/sh_hooks.h"
#include "stronghold/sh_mechanics.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#if defined(__AVX512F__) || defined(__AVX2__) || defined(__SSE4_1__)
#include <immintrin.h>
#elif defined(__SSE2__)
#include <emmintrin.h>
#endif

/* =========================================================================
 * Thread-local per-tick workspace (~38 KB, stays L1-hot per worker core across
 * 3,000+ concurrent battles instead of bloating every ShBattle struct!)
 * ========================================================================= */
typedef struct ShTickWorkspace {
    const ShBattle *owner;
    uint64_t owner_gen;
    uint32_t query_stamp;
    int32_t dirty_tile_count;
    uint8_t tile_enemy_count[SH_TILES];
    uint16_t dirty_tiles[SH_TILES];
    int16_t tile_enemies[SH_TILES][SH_MAX_TILE_ENEMIES];
    uint32_t unit_seen_stamp[SH_MAX_UNITS];
    int32_t scratch_targets[SH_MAX_ENEMIES];
    int32_t scratch_cands[SH_MAX_ENEMIES];
    ShProjectile scratch_arrived[SH_MAX_PROJECTILES];
} ShTickWorkspace;

static _Thread_local ShTickWorkspace g_tick_ws;

static inline void mark_enemy_index_dirty(ShBattle *b) {
    b->enemy_index_dirty = true;
    b->ws_gen++;
}

static inline const ShGrid *battle_grid_ro_inline(const ShBattle *b) {
    return b->shared_grid ? b->shared_grid : b->owned_grid;
}

static inline const ShRouteSpec *battle_route_spec(const ShBattle *b, int32_t sidx) {
    if (b->shared_wave) {
        return (sidx >= 0 && sidx < b->shared_wave->count) ? &b->shared_wave->entries[sidx].route : NULL;
    }
    return (b->spawns && sidx >= 0 && sidx < b->spawn_count) ? &b->spawns[sidx].route : NULL;
}

const ShGrid *sh_battle_grid_ro(const ShBattle *b) {
    return b ? battle_grid_ro_inline(b) : NULL;
}

ShGrid *sh_battle_grid_mut(ShBattle *b) {
    if (!b) return NULL;
    if (!b->owned_grid) {
        b->owned_grid = (ShGrid *)malloc(sizeof(ShGrid));
        if (!b->owned_grid) return NULL;
        b->owned_grid->cache_fields = NULL;
        b->owned_grid->cache_count = 0;
        b->owned_grid->cache_cap = 0;
        if (b->shared_grid) {
            sh_grid_copy(b->owned_grid, b->shared_grid);
            b->shared_grid = NULL;
        } else {
            sh_grid_init(b->owned_grid, b->cfg.rect);
        }
    } else if (b->shared_grid) {
        sh_grid_copy(b->owned_grid, b->shared_grid);
        b->shared_grid = NULL;
    }
    return b->owned_grid;
}

void sh_battle_attach_hooks(ShBattle *b, struct ShHookBus *hooks) {
    if (b) b->hooks = hooks;
}

void sh_battle_enable_terrains(ShBattle *b, bool enabled) {
    if (b) b->terrains_enabled = enabled;
}

void sh_battle_attach_shared_grid(ShBattle *b, const ShGrid *shared_tpl) {
    if (!b) return;
    if (shared_tpl && b->owned_grid) {
        sh_grid_free(b->owned_grid);
        free(b->owned_grid);
        b->owned_grid = NULL;
    }
    b->shared_grid = shared_tpl;
    if (shared_tpl) {
        const ShRect *R = &shared_tpl->rect;
        b->clamp_x0 = (double)R->c0 - 0.5 + SH_FIELD_EDGE_INSET;
        b->clamp_x1 = (double)R->c1 + 0.5 - SH_FIELD_EDGE_INSET;
        b->clamp_y0 = (double)R->r0 - 0.5 + SH_FIELD_EDGE_INSET;
        b->clamp_y1 = (double)R->r1 + 0.5 - SH_FIELD_EDGE_INSET;
        b->clamp_grid_ver = shared_tpl->version;
    }
}

static inline void route_pt_xy(const ShRoute *rt, int32_t idx, double *ox, double *oy) {
    if (idx < 0 || idx >= rt->pt_count - 1) {
        *ox = rt->end_x;
        *oy = rt->end_y;
    } else {
        *ox = (double)rt->pts_c[idx];
        *oy = (double)rt->pts_r[idx];
    }
}

static inline void sync_unit_waypoint(ShUnit *e, const ShRoute *rt) {
    e->rem_dist_valid = false;
    if (e->motion != SH_MOTION_FLY && !e->is_ranged_enemy &&
        rt->cur_leg_type == SH_LEG_MOVE && rt->plan_valid && rt->pt_idx < rt->pt_count) {
        route_pt_xy(rt, rt->pt_idx, &e->cur_tx, &e->cur_ty);
        e->plan_grid_ver = rt->plan_version;
        e->fast_walk_ready = true;
    } else {
        e->fast_walk_ready = false;
    }
}

static inline double attack_countdown(double cd, double dt) {
    double left = cd - dt;
    return left > 1e-9 ? left : 0.0;
}

static inline void step_diag_exact(double *px, double *py, double dx, double dy, double d, double step) {
#if defined(__SSE2__)
    /* Exact IEEE-754 double-precision packed div/mul/add (no FMA): bit-identical to scalar */
    __m128d v_dxy = _mm_set_pd(dy, dx);
    __m128d v_d   = _mm_set1_pd(d);
    __m128d v_st  = _mm_set1_pd(step);
    __m128d v_pos = _mm_set_pd(*py, *px);
    __m128d v_res = _mm_add_pd(v_pos, _mm_mul_pd(_mm_div_pd(v_dxy, v_d), v_st));
    *px = _mm_cvtsd_f64(v_res);
    *py = _mm_cvtsd_f64(_mm_unpackhi_pd(v_res, v_res));
#else
    *px += (dx / d) * step;
    *py += (dy / d) * step;
#endif
}

static void battle_unblock_enemy(ShBattle *b, ShUnit *e);
static void battle_release_all_blocked(ShBattle *b, ShUnit *u);
static double enemy_remaining_distance(ShBattle *b, ShUnit *e);
static void rebuild_block_zone(ShBattle *b);
static void build_enemy_index(ShBattle *b, ShTickWorkspace *ws);
static int32_t acquire_targets(ShBattle *b, ShTickWorkspace *ws, ShUnit *u, const ShAttackProfile *prof, int32_t *out, int32_t max_out);

static bool ensure_unit_cap(ShBattle *b, int32_t needed) {
    if (needed <= b->unit_cap) return true;
    int32_t ncap = b->unit_cap ? b->unit_cap * 2 : 8;
    while (ncap < needed) ncap *= 2;
    if (ncap > SH_MAX_UNITS) ncap = SH_MAX_UNITS;
    if (needed > ncap) return false;
    ShUnit *nu = (ShUnit *)realloc(b->units, (size_t)ncap * sizeof(ShUnit));
    if (!nu) return false;
    b->units = nu;
    b->unit_cap = ncap;
    return true;
}

static bool ensure_ally_range_cap(ShBattle *b, int32_t needed) {
    if (needed <= b->ally_range_cap) return true;
    int32_t ncap = b->ally_range_cap ? b->ally_range_cap * 2 : 4;
    while (ncap < needed) ncap *= 2;
    if (ncap > SH_MAX_ALLIES) ncap = SH_MAX_ALLIES;
    if (needed > ncap) return false;
    ShAllyRange *nr = (ShAllyRange *)realloc(b->ally_ranges, (size_t)ncap * sizeof(ShAllyRange));
    if (!nr) return false;
    b->ally_ranges = nr;
    b->ally_range_cap = ncap;
    return true;
}

static bool ensure_route_cap(ShBattle *b, int32_t needed) {
    if (needed <= b->route_cap) return true;
    int32_t ncap = b->route_cap ? b->route_cap * 2 : 8;
    while (ncap < needed) ncap *= 2;
    if (ncap > SH_MAX_UNITS) ncap = SH_MAX_UNITS;
    if (needed > ncap) return false;
    ShRoute *nr = (ShRoute *)realloc(b->routes, (size_t)ncap * sizeof(ShRoute));
    if (!nr) return false;
    b->routes = nr;
    b->route_cap = ncap;
    return true;
}

static bool ensure_spawn_cap(ShBattle *b, int32_t needed) {
    if (needed <= b->spawn_cap) return true;
    int32_t ncap = b->spawn_cap ? b->spawn_cap * 2 : 8;
    while (ncap < needed) ncap *= 2;
    if (ncap > SH_MAX_SPAWNS) ncap = SH_MAX_SPAWNS;
    if (needed > ncap) return false;
    ShSpawnEntry *ns = (ShSpawnEntry *)realloc(b->spawns, (size_t)ncap * sizeof(ShSpawnEntry));
    if (!ns) return false;
    b->spawns = ns;
    int32_t *no = (int32_t *)realloc(b->spawn_order, (size_t)ncap * sizeof(int32_t));
    if (!no) return false;
    b->spawn_order = no;
    double *nt = (double *)realloc(b->spawn_times, (size_t)ncap * sizeof(double));
    if (!nt) return false;
    b->spawn_times = nt;
    b->spawn_cap = ncap;
    return true;
}

static bool ensure_proj_cap(ShBattle *b, int32_t needed) {
    if (needed <= b->projectile_cap) return true;
    int32_t ncap = b->projectile_cap ? b->projectile_cap * 2 : 8;
    while (ncap < needed) ncap *= 2;
    if (ncap > SH_MAX_PROJECTILES) ncap = SH_MAX_PROJECTILES;
    if (needed > ncap) return false;
    ShProjectile *np = (ShProjectile *)realloc(b->projectiles, (size_t)ncap * sizeof(ShProjectile));
    if (!np) return false;
    b->projectiles = np;
    b->projectile_cap = ncap;
    return true;
}

bool sh_battle_reserve(ShBattle *b, int32_t units, int32_t allies, int32_t routes, int32_t spawns) {
    if (!b) return false;
    if (units > b->unit_cap) {
        if (units > SH_MAX_UNITS) units = SH_MAX_UNITS;
        ShUnit *nu = (ShUnit *)realloc(b->units, (size_t)units * sizeof(ShUnit));
        if (!nu) return false;
        b->units = nu;
        b->unit_cap = units;
    }
    if (allies > b->ally_range_cap) {
        if (allies > SH_MAX_ALLIES) allies = SH_MAX_ALLIES;
        ShAllyRange *nr = (ShAllyRange *)realloc(b->ally_ranges, (size_t)allies * sizeof(ShAllyRange));
        if (!nr) return false;
        b->ally_ranges = nr;
        b->ally_range_cap = allies;
    }
    if (routes > b->route_cap) {
        if (routes > SH_MAX_UNITS) routes = SH_MAX_UNITS;
        ShRoute *nr = (ShRoute *)realloc(b->routes, (size_t)routes * sizeof(ShRoute));
        if (!nr) return false;
        b->routes = nr;
        b->route_cap = routes;
    }
    if (spawns > b->spawn_cap) {
        if (spawns > SH_MAX_SPAWNS) spawns = SH_MAX_SPAWNS;
        ShSpawnEntry *ns = (ShSpawnEntry *)realloc(b->spawns, (size_t)spawns * sizeof(ShSpawnEntry));
        if (!ns) return false;
        b->spawns = ns;
        int32_t *no = (int32_t *)realloc(b->spawn_order, (size_t)spawns * sizeof(int32_t));
        if (!no) return false;
        b->spawn_order = no;
        double *nt = (double *)realloc(b->spawn_times, (size_t)spawns * sizeof(double));
        if (!nt) return false;
        b->spawn_times = nt;
        b->spawn_cap = spawns;
    }
    return true;
}

static inline int32_t alloc_route_slot(ShBattle *b) {
    if (b->route_free_head >= 0) {
        int32_t idx = b->route_free_head;
        b->route_free_head = b->routes[idx].leg_idx;
        return idx;
    }
    if (!ensure_route_cap(b, b->route_count + 1)) return -1;
    return b->route_count++;
}

static inline void free_route_slot(ShBattle *b, ShUnit *e) {
    int32_t ridx = e->route_idx;
    if (ridx >= 0 && b->routes) {
        b->routes[ridx].leg_idx = b->route_free_head;
        b->route_free_head = (int16_t)ridx;
        e->route_idx = -1;
        e->fast_walk_ready = false;
    }
}

static inline void refresh_clamp_bounds(ShBattle *b) {
    const ShGrid *g = battle_grid_ro_inline(b);
    const ShRect *R = g ? &g->rect : &b->cfg.rect;
    b->clamp_x0 = (double)R->c0 - 0.5 + SH_FIELD_EDGE_INSET;
    b->clamp_x1 = (double)R->c1 + 0.5 - SH_FIELD_EDGE_INSET;
    b->clamp_y0 = (double)R->r0 - 0.5 + SH_FIELD_EDGE_INSET;
    b->clamp_y1 = (double)R->r1 + 0.5 - SH_FIELD_EDGE_INSET;
    b->clamp_grid_ver = g ? g->version : 0u;
}

ShWaveTemplate *sh_wave_template_create(const ShSpawnEntry *entries, int32_t count) {
    if (count < 0) count = 0;
    if (count > SH_MAX_SPAWNS) count = SH_MAX_SPAWNS;
    ShWaveTemplate *wt = (ShWaveTemplate *)calloc(1, sizeof(ShWaveTemplate));
    if (!wt) return NULL;
    if (count == 0 || !entries) return wt;

    wt->entries = (ShSpawnEntry *)malloc((size_t)count * sizeof(ShSpawnEntry));
    wt->order = (int32_t *)malloc((size_t)count * sizeof(int32_t));
    wt->times = (double *)malloc((size_t)count * sizeof(double));
    if (!wt->entries || !wt->order || !wt->times) {
        sh_wave_template_destroy(wt);
        return NULL;
    }
    memcpy(wt->entries, entries, (size_t)count * sizeof(ShSpawnEntry));
    int32_t pre = 0;
    for (int32_t i = 0; i < count; i++) {
        wt->entries[i].spawned = false;
        wt->order[i] = i;
        wt->times[i] = wt->entries[i].time;
        if (wt->entries[i].precounted) pre++;
    }
    /* Stable insertion sort by spawn time (exact match to build_spawn_schedule) */
    for (int32_t i = 1; i < count; i++) {
        int32_t ord = wt->order[i];
        double t = wt->times[i];
        int32_t j = i - 1;
        while (j >= 0 && wt->times[j] > t) {
            wt->order[j + 1] = wt->order[j];
            wt->times[j + 1] = wt->times[j];
            j--;
        }
        wt->order[j + 1] = ord;
        wt->times[j + 1] = t;
    }
    wt->count = count;
    wt->precounted_total = pre;
    return wt;
}

void sh_wave_template_destroy(ShWaveTemplate *wt) {
    if (!wt) return;
    free(wt->entries);
    free(wt->order);
    free(wt->times);
    free(wt);
}

void sh_battle_attach_shared_wave(ShBattle *b, const ShWaveTemplate *wt) {
    if (!b) return;
    if (b->shared_wave) {
        b->total -= b->shared_wave->precounted_total;
        if (b->total < 0) b->total = 0;
        b->shared_wave = NULL;
    }
    if (b->spawns) {
        for (int32_t i = 0; i < b->spawn_count; i++) {
            if (b->spawns[i].precounted) b->total--;
        }
        if (b->total < 0) b->total = 0;
        free(b->spawns); b->spawns = NULL;
        free(b->spawn_order); b->spawn_order = NULL;
        free(b->spawn_times); b->spawn_times = NULL;
        b->spawn_cap = 0;
    }
    b->shared_wave = wt;
    b->spawn_cursor = 0;
    if (wt) {
        b->spawn_count = wt->count;
        b->pending_spawns = wt->count;
        b->total += wt->precounted_total;
        b->spawns_sorted = true;
    } else {
        b->spawn_count = 0;
        b->pending_spawns = 0;
        b->spawns_sorted = false;
    }
}

void sh_battle_config_default(ShBattleConfig *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->seed = 1u;
    cfg->kind = SH_BATTLE_NORMAL;
    cfg->rect.r0 = 9;
    cfg->rect.r1 = 12;
    cfg->rect.c0 = 0;
    cfg->rect.c1 = 10;
    cfg->time_limit = 180.0;
    cfg->dp_init = 10.0;
    cfg->dp_per_sec = 1.0;
    cfg->dp_max = 99.0;
    cfg->start_op_cooldown = SH_AUTO_OP_COOLDOWN;
    cfg->auto_finish = true;
}

void sh_battle_init(ShBattle *b, const ShBattleConfig *cfg) {
    if (cfg) b->cfg = *cfg;
    else sh_battle_config_default(&b->cfg);
    b->shared_grid = NULL;
    b->owned_grid = NULL;
    b->shared_wave = NULL;
    sh_rng_init(&b->rng, b->cfg.seed);

    b->dt = SH_TICK;
    b->time = 0.0;
    b->tick_count = 0;
    b->started = false;
    b->finished = false;
    b->stepping = false;
    b->reason = SH_END_NONE;
    b->end_req = SH_END_NONE;
    b->next_unit_id = 0;
    b->deploy_seq = 0;
    b->spawn_seq = 0;
    b->buff_seq = 0;
    b->proj_seq = 0;
    b->killed = 0;
    b->total = 0;
    b->leaked_count = 0;
    b->unspawned_count = 0;
    b->shared_boss_hp = b->cfg.shared_boss_hp;
    b->shared_boss_max_hp = b->cfg.shared_boss_max_hp;
    b->player_count = 0;
    b->units = NULL;
    b->unit_cap = 0;
    b->unit_count = 0;
    b->buff_pool = NULL;
    b->buff_pool_cap = 0;
    b->buff_pool_count = 0;
    b->ally_count = 0;
    b->ally_ranges = NULL;
    b->ally_range_cap = 0;
    b->enemy_count = 0;
    b->routes = NULL;
    b->route_cap = 0;
    b->route_count = 0;
    b->route_free_head = -1;
    b->enemies_dirty = false;
    b->enemy_index_dirty = true;
    b->block_zone_dirty = true;
    b->block_gen = 1u;
    b->ws_gen = 1u;
    b->active_buff_units = 0;
    b->active_regen_units = 0;
    b->active_skill_allies = 0;
    b->down_op_count = 0;
    b->projectiles = NULL;
    b->projectile_cap = 0;
    b->projectile_count = 0;
    b->spawns = NULL;
    b->spawn_order = NULL;
    b->spawn_times = NULL;
    b->spawn_cap = 0;
    b->spawn_count = 0;
    b->spawn_cursor = 0;
    b->pending_spawns = 0;
    b->spawns_sorted = false;
    b->hooks = NULL;
    b->terrains_enabled = false;
    refresh_clamp_bounds(b);
    memset(&b->last_result, 0, sizeof(b->last_result));
    for (int32_t i = 0; i < SH_TILES; i++) b->occ[i] = -1;
    memset(b->ground_block_mask, 0, sizeof(b->ground_block_mask));
}

void sh_battle_free_pools(ShBattle *b) {
    if (!b) return;
    if (g_tick_ws.owner == b) g_tick_ws.owner = NULL;
    b->shared_grid = NULL;
    b->shared_wave = NULL;
    if (b->owned_grid) {
        sh_grid_free(b->owned_grid);
        free(b->owned_grid);
        b->owned_grid = NULL;
    }
    free(b->units);
    free(b->ally_ranges);
    free(b->routes);
    free(b->buff_pool);
    free(b->projectiles);
    free(b->spawns);
    free(b->spawn_order);
    free(b->spawn_times);
    b->units = NULL;
    b->ally_ranges = NULL;
    b->routes = NULL;
    b->buff_pool = NULL;
    b->projectiles = NULL;
    b->spawns = NULL;
    b->spawn_order = NULL;
    b->spawn_times = NULL;
    b->unit_cap = b->ally_range_cap = b->route_cap = b->buff_pool_cap = b->projectile_cap = b->spawn_cap = 0;
    b->route_free_head = -1;
}

void sh_battle_reset(ShBattle *b, uint32_t new_seed) {
    if (!b) return;
    if (g_tick_ws.owner == b) g_tick_ws.owner = NULL;

    b->cfg.seed = new_seed;
    sh_rng_init(&b->rng, new_seed);

    b->time = 0.0;
    b->tick_count = 0;
    b->started = false;
    b->finished = false;
    b->stepping = false;
    b->reason = SH_END_NONE;
    b->end_req = SH_END_NONE;

    b->deploy_seq = 0;
    b->spawn_seq = 0;
    b->buff_seq = 0;
    b->proj_seq = 0;

    b->killed = 0;
    b->leaked_count = 0;
    b->unspawned_count = 0;
    b->shared_boss_hp = b->cfg.shared_boss_hp;
    b->shared_boss_max_hp = b->cfg.shared_boss_max_hp;

    for (int32_t i = 0; i < b->player_count; i++) {
        ShPlayerState *ps = &b->players[i];
        ps->dp = b->cfg.dp_init;
        ps->leaked = 0;
        ps->leak_lpr = 0;
        ps->killed = 0;
        ps->boss_dmg = 0.0;
    }

    b->enemy_count = 0;
    b->route_count = 0;
    b->route_free_head = -1;
    b->buff_pool_count = 0;
    b->projectile_count = 0;
    b->enemies_dirty = false;
    b->enemy_index_dirty = true;
    b->block_zone_dirty = true;
    b->block_gen = 1u;
    b->ws_gen++;
    b->active_buff_units = 0;
    b->active_regen_units = 0;
    b->active_skill_allies = 0;
    b->down_op_count = 0;

    /* Reset initial allies in-place (0 malloc/free) */
    b->unit_count = b->ally_count;
    b->next_unit_id = b->ally_count;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t slot = b->ally_slots[i];
        ShUnit *u = &b->units[slot];
        u->tile_r = u->home_r;
        u->tile_c = u->home_c;
        u->x = (double)u->home_c;
        u->y = (double)u->home_r;
        u->cur_tx = 0.0;
        u->cur_ty = 0.0;
        const ShUnitBase *ub = sh_unit_base_ro(b, u);
        u->hp = ub ? ub->max_hp : 1.0;
        u->atk_cd = 0.0;
        u->move_hold_until = 0.0;
        u->cached_rem_dist = 0.0;
        u->last_block_gen = 0u;
        u->plan_grid_ver = 0u;
        u->blocked_by = -1;
        u->route_idx = -1;
        u->block_used = 0;
        u->blocking_count = 0;
        u->buff_count = 0;
        u->commit_target_count = 0;
        u->swing_target_count = 0;
        u->alive = true;
        u->deployed = false;
        u->removed = false;
        u->hidden = false;
        u->moving = false;
        u->dirty = true;
        u->has_stats = false;
        u->fast_walk_ready = false;
        u->rem_dist_valid = false;
        u->swing_active = false;
        u->swing_ranged = false;
        u->had_target = false;
        u->has_body = false;
        u->body_r = 0;
        u->body_c = 0;
        u->deploy_seq = 0;
        u->aggro_seq = 0;
        u->spawn_seq = 0;
        u->last_attack_at = -INFINITY;
        u->last_hit_at = -INFINITY;
        u->deployed_at = -INFINITY;
        u->death_at = -INFINITY;
        u->respawn_at = INFINITY;
        u->pause_until = 0.0;
        u->atk_stand_until = 0.0;
        u->unbalance_until = 0.0;
        u->regen_acc = 0.0;
        u->persist_redeploy_mul = 1.0;
        u->persist_free_redeploys = 0;
        u->swing_strike_at = 0.0;
        memset(u->elem, 0, sizeof(u->elem));
        u->burst_pending_mask = 0u;
        u->stat_dmg = 0.0;
        u->stat_kills = 0;
        u->stat_heal = 0.0;
        u->stat_taken = 0.0;
        u->stat_attacks = 0;
        if (ub && ub->hp_recovery_per_sec > 0.0) b->active_regen_units++;
        if (u->ally_idx >= 0 && b->ally_ranges) {
            ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
            ar->cached_range_extend = -1;
            ar->cached_base_extend = -1;
            ar->skill.sp = 0.0;
            ar->skill.active = false;
            ar->skill.active_left = 0.0;
            ar->skill.op_ready_at = 0.0;
            if (ar->skill.enabled) {
                u->has_skill = true;
                b->active_skill_allies++;
            } else {
                u->has_skill = false;
            }
        }
    }

    /* Reset spawn schedule without freeing spawn buffers */
    b->spawn_cursor = 0;
    if (b->shared_wave) {
        b->spawn_count = b->shared_wave->count;
        b->pending_spawns = b->shared_wave->count;
        b->total = b->shared_wave->precounted_total;
        b->spawns_sorted = true;
    } else {
        int32_t pre = 0;
        for (int32_t i = 0; i < b->spawn_count; i++) {
            b->spawns[i].spawned = false;
            if (b->spawns[i].precounted) pre++;
        }
        b->pending_spawns = b->spawn_count;
        b->total = pre;
        b->spawns_sorted = false;
    }

    refresh_clamp_bounds(b);
    memset(&b->last_result, 0, sizeof(b->last_result));
    for (int32_t i = 0; i < SH_TILES; i++) b->occ[i] = -1;
    memset(b->ground_block_mask, 0, sizeof(b->ground_block_mask));
}

ShBattle *sh_battle_create(const ShBattleConfig *cfg) {
    ShBattle *b = (ShBattle *)malloc(sizeof(ShBattle));
    if (!b) return NULL;
    sh_battle_init(b, cfg);
    return b;
}

void sh_battle_destroy(ShBattle *b) {
    if (!b) return;
    sh_battle_free_pools(b);
    free(b);
}

int32_t sh_battle_add_player(ShBattle *b, int32_t player_id, int32_t col_offset, bool mirror, bool coords_field) {
    if (!b || b->player_count >= SH_MAX_PLAYERS) return -1;
    int32_t idx = b->player_count++;
    ShPlayerState *ps = &b->players[idx];
    memset(ps, 0, sizeof(*ps));
    ps->id = player_id;
    ps->col_offset = col_offset;
    ps->mirror = mirror;
    ps->coords_field = coords_field;
    ps->dp = b->cfg.dp_init;
    return idx;
}

int32_t sh_battle_add_ally(ShBattle *b, int32_t player_idx, ShUnitKind kind,
                           int32_t board_r, int32_t board_c, ShDir dir, bool ground,
                           const ShUnitBase *base, const ShAttackProfile *profile,
                           const ShSkill *skill, const int32_t *rel_range_rc, int32_t rel_range_count) {
    if (!b || b->ally_count >= SH_MAX_ALLIES || player_idx < 0 || player_idx >= b->player_count) return -1;
    if (!ensure_unit_cap(b, b->unit_count + 1)) return -1;
    if (!ensure_ally_range_cap(b, b->ally_count + 1)) return -1;

    int32_t slot = b->unit_count++;
    int32_t aidx = b->ally_count++;
    ShUnit *u = &b->units[slot];
    sh_unit_init_defaults(u);
    u->id = ++b->next_unit_id;
    u->slot = (int16_t)slot;
    u->ally_idx = (int16_t)aidx;
    u->side = SH_SIDE_ALLY;
    u->kind = (uint8_t)kind;
    u->player_idx = (int16_t)player_idx;
    u->ground = ground;

    const ShPlayerState *ps = &b->players[player_idx];
    int32_t fr = board_r, fc = board_c;
    ShDir fdir = dir;
    if (!ps->coords_field) {
        if (b->cfg.kind == SH_BATTLE_BOSS || b->cfg.kind == SH_BATTLE_HIDDEN) {
            if (fr >= 7) fr += SH_BOSS_ROW_OFFSET;
            if (ps->mirror) {
                fc = (SH_COLS - 1) - fc;
                fdir = sh_mirror_dir(fdir);
            }
        } else {
            fc += ps->col_offset;
        }
    }
    u->tile_r = (int16_t)fr;
    u->tile_c = (int16_t)fc;
    u->home_r = (int16_t)fr;
    u->home_c = (int16_t)fc;
    u->x = (double)fc;
    u->y = (double)fr;
    u->dir = (uint8_t)fdir;

    ShAllyRange *ar = &b->ally_ranges[aidx];
    memset(ar, 0, sizeof(*ar));
    ar->cached_range_extend = -1;
    ar->cached_base_extend = -1;
    ar->base.max_hp = 1.0;
    ar->base.aspd = 100.0;
    ar->base.bat = 1.0;
    ar->base.sp_recovery = 1.0;
    ar->profile.max_targets = 1;
    ar->profile.multi_hit = 1;
    ar->profile.dmg_mul = 1.0;
    ar->profile.splash_mul = 1.0;
    ar->profile.elem_id = -1;
    ar->skill.dmg_type_override = -1;
    if (base) ar->base = *base;
    if (profile) ar->profile = *profile;
    if (ar->base.hp_recovery_per_sec > 0.0) b->active_regen_units++;
    if (skill) {
        ar->skill = *skill;
        if (ar->skill.enabled) {
            u->has_skill = true;
            b->active_skill_allies++;
        }
    }
    if (rel_range_rc && rel_range_count > 0) {
        int32_t cnt = rel_range_count < SH_MAX_RANGE_CELLS ? rel_range_count : SH_MAX_RANGE_CELLS;
        for (int32_t i = 0; i < cnt * 2; i++) ar->rel_range_rc[i] = (int8_t)rel_range_rc[i];
        ar->rel_range_count = (int16_t)cnt;
    }

    u->hp = ar->base.max_hp;
    b->ally_slots[aidx] = (int16_t)slot;
    return slot;
}

int32_t sh_battle_add_spawn(ShBattle *b, const ShSpawnEntry *entry) {
    if (!b || !entry) return -1;
    if (b->shared_wave) {
        /* Copy-on-Write materialize shared wave into owned spawn table */
        const ShWaveTemplate *wt = b->shared_wave;
        if (!ensure_spawn_cap(b, wt->count + 1)) return -1;
        if (wt->count > 0) {
            memcpy(b->spawns, wt->entries, (size_t)wt->count * sizeof(ShSpawnEntry));
            for (int32_t i = 0; i < b->spawn_cursor && i < wt->count; i++) {
                b->spawns[wt->order[i]].spawned = true;
            }
        }
        b->spawn_count = wt->count;
        b->shared_wave = NULL;
        b->spawns_sorted = false;
    }
    if (!ensure_spawn_cap(b, b->spawn_count + 1)) return -1;
    int32_t idx = b->spawn_count++;
    b->spawns[idx] = *entry;
    b->spawns[idx].spawned = false;
    b->pending_spawns++;
    b->spawns_sorted = false;
    if (entry->precounted) b->total++;
    return idx;
}

/* Rebuild 5-bit capacity-aware ground-blocker proximity bitmap (399 bytes in L1).
 * Only marks blockers with FREE capacity (block_used < block_cnt) so enemies walking past
 * full blockers reject in 1 single byte load! */
static void rebuild_block_zone(ShBattle *b) {
    memset(b->ground_block_mask, 0, sizeof(b->ground_block_mask));
    const ShGrid *g = battle_grid_ro_inline(b);
    static const int32_t REV[5][2] = { { 1, 0 }, { 0, 1 }, { 0, 0 }, { 0, -1 }, { -1, 0 } };
    for (int32_t i = 0; i < b->ally_count; i++) {
        ShUnit *u = &b->units[b->ally_slots[i]];
        if (!u->alive || !u->deployed || u->hidden || !u->ground) continue;
        int32_t br = u->tile_r, bc = u->tile_c;
        if (!sh_grid_in_bounds(br, bc) || g->tiles[br * SH_COLS + bc].pass != SH_PASS_ALL) continue;
        const ShUnitStats *us = sh_unit_stats_fast(b, u);
        if (us->block_cnt <= u->block_used) continue;
        if (us->flags & (SH_FLAG_NO_BLOCK | SH_FLAG_SLEEP | SH_FLAG_NO_NEW_BLOCK | SH_FLAG_LIFTOFF)) continue;
        for (int32_t k = 0; k < 5; k++) {
            int32_t r0 = br + REV[k][0], c0 = bc + REV[k][1];
            if (r0 >= 0 && r0 < SH_ROWS && c0 >= 0 && c0 < SH_COLS) {
                b->ground_block_mask[r0 * SH_COLS + c0] |= (uint8_t)(1u << k);
            }
        }
    }
    b->block_zone_dirty = false;
}

static void deploy_unit(ShBattle *b, ShUnit *u, bool initial) {
    u->alive = true;
    u->deployed = true;
    u->removed = false;
    u->hidden = false;
    u->block_used = 0;
    u->blocking_count = 0;
    if (u->has_body) { u->has_body = false; if (b->down_op_count > 0) b->down_op_count--; }
    u->deployed_at = b->time;
    u->deploy_seq = ++b->deploy_seq;
    u->aggro_seq = u->deploy_seq;
    u->x = (double)u->tile_c;
    u->y = (double)u->tile_r;
    u->atk_cd = 0.0;
    u->had_target = true;
    u->commit_target_count = 0;

    const ShUnitStats *s = sh_unit_stats(b, u);
    u->hp = s->max_hp;
    if (u->has_skill && u->ally_idx >= 0 && b->ally_ranges) {
        ShSkill *sk = &b->ally_ranges[u->ally_idx].skill;
        if (sk->enabled) {
            sk->sp = sk->init_sp;
            sk->active = false;
            sk->active_left = 0.0;
            if (initial) sk->op_ready_at = b->time + b->cfg.start_op_cooldown;
        }
    }
    if (u->side == SH_SIDE_ALLY && sh_grid_in_bounds(u->tile_r, u->tile_c)) {
        b->occ[u->tile_r * SH_COLS + u->tile_c] = (int16_t)u->slot;
        b->block_zone_dirty = true;
        b->block_gen++;
    }
    sh_unit_refresh_range(b, u);
    if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_DEPLOY)) {
        ShHookCtx dctx;
        sh_hook_ctx_init(&dctx);
        dctx.unit_slot = u->slot;
        dctx.target_slot = u->slot;
        dctx.initial = initial;
        sh_hooks_emit(b->hooks, b, SH_HOOK_DEPLOY, &dctx);
    }
}

static void stealth_switch_on_unblock(ShBattle *b, ShUnit *e) {
    if (!b || !e || !e->alive || !b->buff_pool || e->buff_count <= 0) return;
    double max_rest = -1.0;
    uint32_t target_key = 0u;
    for (int32_t i = 0; i < e->buff_count; i++) {
        const ShBuff *bf = &b->buff_pool[e->buff_ids[i]];
        if (bf->flags & SH_FLAG_STEALTH) {
            double r = (bf->stealth_restore >= 0.0) ? bf->stealth_restore : SH_STEALTH_RESTORE;
            if (r > max_rest) { max_rest = r; target_key = bf->key_hash; }
        }
    }
    if (max_rest > 0.0) {
        ShBuff so;
        memset(&so, 0, sizeof(so));
        so.key_hash = sh_key_hash("stealth:off");
        so.source_uid = e->slot;
        so.duration = max_rest;
        so.stacks = 1;
        so.max_stacks = 1;
        so.refresh = SH_REFRESH_EXTEND;
        so.flags = SH_FLAG_STEALTH_OFF;
        so.stealth_target_key = target_key;
        sh_unit_add_buff(b, e, &so);
    }
}

static void battle_unblock_enemy(ShBattle *b, ShUnit *e) {
    if (!e || e->blocked_by < 0) return;
    ShUnit *bl = &b->units[e->blocked_by];
    if (bl->ally_idx >= 0 && b->ally_ranges) {
        int16_t *blk = b->ally_ranges[bl->ally_idx].blocking;
        for (int32_t i = 0; i < bl->blocking_count; i++) {
            if (blk[i] == e->slot) {
                for (int32_t j = i; j < bl->blocking_count - 1; j++) blk[j] = blk[j + 1];
                bl->blocking_count--;
                bl->block_used = (int16_t)(bl->block_used - e->block_weight);
                if (bl->block_used < 0) bl->block_used = 0;
                b->block_zone_dirty = true;
                b->block_gen++;
                break;
            }
        }
    }
    e->blocked_by = -1;
    stealth_switch_on_unblock(b, e);
}

static void battle_release_all_blocked(ShBattle *b, ShUnit *u) {
    if (u->blocking_count > 0) {
        b->block_zone_dirty = true;
        b->block_gen++;
    }
    if (u->ally_idx >= 0 && b->ally_ranges) {
        int16_t *blk = b->ally_ranges[u->ally_idx].blocking;
        while (u->blocking_count > 0) {
            int32_t eslot = blk[--u->blocking_count];
            if (eslot >= 0 && eslot < b->unit_count && b->units[eslot].blocked_by == u->slot) {
                b->units[eslot].blocked_by = -1;
                stealth_switch_on_unblock(b, &b->units[eslot]);
            }
        }
    } else {
        u->blocking_count = 0;
    }
    u->block_used = 0;
}

void sh_battle_kill_unit(ShBattle *b, int32_t unit_slot, int32_t killer_slot) {
    if (!b || unit_slot < 0 || unit_slot >= b->unit_count) return;
    ShUnit *u = &b->units[unit_slot];
    if (!u->alive) return;

    u->hp = 0.0;
    if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_KILL)) {
        ShHookCtx kctx;
        sh_hook_ctx_init(&kctx);
        kctx.source_slot = killer_slot;
        kctx.credit_slot = killer_slot;
        kctx.target_slot = unit_slot;
        kctx.unit_slot = unit_slot;
        sh_hooks_emit(b->hooks, b, SH_HOOK_KILL, &kctx);
        if (kctx.prevented || u->hp > 0.0) return;
    }

    u->alive = false;
    u->deployed = false;
    u->hp = 0.0;
    u->death_at = b->time;
    u->moving = false;
    u->swing_active = false;

    if (u->side == SH_SIDE_ENEMY) {
        battle_unblock_enemy(b, u);
        free_route_slot(b, u);
        u->removed = true;
        b->enemies_dirty = true;
        mark_enemy_index_dirty(b);
        if (u->in_total && !u->counted) {
            u->counted = true;
            b->killed++;
            if (u->player_idx >= 0 && u->player_idx < b->player_count) b->players[u->player_idx].killed++;
        }
        if (killer_slot >= 0 && killer_slot < b->unit_count) b->units[killer_slot].stat_kills++;
    } else {
        battle_release_all_blocked(b, u);
        if (sh_grid_in_bounds(u->tile_r, u->tile_c) && b->occ[u->tile_r * SH_COLS + u->tile_c] == u->slot) {
            b->occ[u->tile_r * SH_COLS + u->tile_c] = -1;
        }
        b->block_zone_dirty = true;
        b->block_gen++;
        if (u->kind == SH_KIND_OP) {
            u->has_body = true;
            b->down_op_count++;
            u->body_r = u->down_at_home ? u->home_r : u->tile_r;
            u->body_c = u->down_at_home ? u->home_c : u->tile_c;
            const ShUnitStats *s = sh_unit_stats_fast(b, u);
            const ShUnitBase *ub = sh_unit_base_ro(b, u);
            double rt = (ub ? ub->respawn_time : 0.0) * u->persist_redeploy_mul * s->redeploy_mul;
            if (rt < 0.0) rt = 0.0;
            u->respawn_at = b->time + rt;
            bool had_buffs = (u->buff_count > 0);
            int32_t w = 0;
            if (b->buff_pool) {
                for (int32_t i = 0; i < u->buff_count; i++) {
                    if (b->buff_pool[u->buff_ids[i]].persist) u->buff_ids[w++] = u->buff_ids[i];
                }
            }
            u->buff_count = (int16_t)w;
            if (had_buffs && w == 0 && b->active_buff_units > 0) b->active_buff_units--;
            u->dirty = true;
        } else {
            u->removed = true;
        }
    }
    if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_DEATH)) {
        ShHookCtx dctx;
        sh_hook_ctx_init(&dctx);
        dctx.unit_slot = unit_slot;
        dctx.target_slot = unit_slot;
        dctx.source_slot = killer_slot;
        dctx.credit_slot = killer_slot;
        sh_hooks_emit(b->hooks, b, SH_HOOK_DEATH, &dctx);
    }
}

static void record_leak(ShBattle *b, ShUnit *e) {
    if (!e || !e->alive) return;
    battle_unblock_enemy(b, e);
    free_route_slot(b, e);
    e->alive = false;
    e->deployed = false;
    e->removed = true;
    e->moving = false;
    b->enemies_dirty = true;
    mark_enemy_index_dirty(b);
    if (e->in_total && !e->no_leak && !e->counted) {
        e->counted = true;
        b->leaked_count++;
        if (e->player_idx >= 0 && e->player_idx < b->player_count) {
            b->players[e->player_idx].leaked++;
            b->players[e->player_idx].leak_lpr += e->lpr;
        }
    }
    if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_ENEMY_LEAK)) {
        ShHookCtx lctx;
        sh_hook_ctx_init(&lctx);
        lctx.unit_slot = e->slot;
        lctx.target_slot = e->slot;
        sh_hooks_emit(b->hooks, b, SH_HOOK_ENEMY_LEAK, &lctx);
    }
}

void sh_battle_start(ShBattle *b) {
    if (!b || b->started) return;
    if (!b->shared_grid && !b->owned_grid) {
        if (!sh_battle_grid_mut(b)) return;
    }
    b->started = true;

    int32_t seq0 = b->deploy_seq;
    bool row_bu = b->cfg.row_bottom_up_deploy;

    int32_t per_p[SH_MAX_PLAYERS][SH_MAX_ALLIES];
    int32_t per_n[SH_MAX_PLAYERS];
    memset(per_n, 0, sizeof(per_n));

    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t slot = b->ally_slots[i];
        ShUnit *u = &b->units[slot];
        if ((u->kind == SH_KIND_OP || u->kind == SH_KIND_TOKEN) && u->player_idx >= 0 && u->player_idx < b->player_count) {
            per_p[u->player_idx][per_n[u->player_idx]++] = slot;
        }
    }

    for (int32_t p = 0; p < b->player_count; p++) {
        bool mirror = b->players[p].mirror;
        int32_t n = per_n[p];
        for (int32_t i = 1; i < n; i++) {
            int32_t key = per_p[p][i];
            const ShUnit *uk = &b->units[key];
            int32_t j = i - 1;
            while (j >= 0) {
                const ShUnit *uj = &b->units[per_p[p][j]];
                int32_t col = mirror ? (uk->home_c - uj->home_c) : (uj->home_c - uk->home_c);
                int32_t cmp = row_bu ? ((uj->home_r - uk->home_r) ? (uj->home_r - uk->home_r) : col)
                                     : (col ? col : (uk->home_r - uj->home_r));
                if (cmp == 0) cmp = uj->id - uk->id;
                if (cmp <= 0) break;
                per_p[p][j + 1] = per_p[p][j];
                j--;
            }
            per_p[p][j + 1] = key;
        }
    }

    for (int32_t kind_pass = 0; kind_pass < 2; kind_pass++) {
        ShUnitKind target_kind = kind_pass == 0 ? SH_KIND_OP : SH_KIND_TOKEN;
        int32_t filtered[SH_MAX_PLAYERS][SH_MAX_ALLIES];
        int32_t fn[SH_MAX_PLAYERS];
        int32_t max_len = 0;
        for (int32_t p = 0; p < b->player_count; p++) {
            fn[p] = 0;
            for (int32_t i = 0; i < per_n[p]; i++) {
                ShUnit *u = &b->units[per_p[p][i]];
                if (u->kind == target_kind && !u->defer_deploy) filtered[p][fn[p]++] = u->slot;
            }
            if (fn[p] > max_len) max_len = fn[p];
        }
        for (int32_t i = 0; i < max_len; i++) {
            for (int32_t p = 0; p < b->player_count; p++) {
                if (i < fn[p]) deploy_unit(b, &b->units[filtered[p][i]], true);
            }
        }
    }

    int32_t summons[SH_MAX_ALLIES];
    int32_t sn = 0;
    for (int32_t i = 0; i < b->ally_count; i++) {
        ShUnit *u = &b->units[b->ally_slots[i]];
        if (u->kind == SH_KIND_TOKEN && u->alive && u->deployed && u->deploy_seq > seq0) summons[sn++] = u->slot;
    }
    for (int32_t i = 1; i < sn; i++) {
        int32_t k = summons[i];
        int32_t j = i - 1;
        while (j >= 0 && b->units[summons[j]].deploy_seq > b->units[k].deploy_seq) {
            summons[j + 1] = summons[j];
            j--;
        }
        summons[j + 1] = k;
    }
    for (int32_t i = 0; i < sn; i++) b->units[summons[i]].aggro_seq = ++b->deploy_seq;
    refresh_clamp_bounds(b);
    rebuild_block_zone(b);
    if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_BATTLE_START)) {
        ShHookCtx sctx;
        sh_hook_ctx_init(&sctx);
        sh_hooks_emit(b->hooks, b, SH_HOOK_BATTLE_START, &sctx);
    }
}

static void build_spawn_schedule(ShBattle *b) {
    int32_t n = 0;
    for (int32_t i = 0; i < b->spawn_count; i++) {
        if (!b->spawns[i].spawned) {
            b->spawn_order[n] = i;
            b->spawn_times[n] = b->spawns[i].time;
            n++;
        }
    }
    /* Stable insertion sort by spawn time (preserves original index order on ties!) */
    for (int32_t i = 1; i < n; i++) {
        int32_t ord = b->spawn_order[i];
        double t = b->spawn_times[i];
        int32_t j = i - 1;
        while (j >= 0 && b->spawn_times[j] > t) {
            b->spawn_order[j + 1] = b->spawn_order[j];
            b->spawn_times[j + 1] = b->spawn_times[j];
            j--;
        }
        b->spawn_order[j + 1] = ord;
        b->spawn_times[j + 1] = t;
    }
    b->spawn_cursor = 0;
    b->pending_spawns = n;
    b->spawns_sorted = true;
}

static void process_spawns(ShBattle *b) {
    if (b->pending_spawns <= 0) return;
    double tlim = b->time + 1e-9;

    const double *times;
    const int32_t *order;
    int32_t rem_end;
    const ShWaveTemplate *wt = b->shared_wave;
    if (wt) {
        times = wt->times;
        order = wt->order;
        rem_end = wt->count;
    } else {
        if (!b->spawns_sorted) build_spawn_schedule(b);
        times = b->spawn_times;
        order = b->spawn_order;
        rem_end = b->spawn_cursor + b->pending_spawns;
    }

    /* O(1) early exit on 95%+ of ticks without touching ShSpawnEntry structs! */
    if (b->spawn_cursor >= rem_end || times[b->spawn_cursor] > tlim) return;

    while (b->spawn_cursor < rem_end && times[b->spawn_cursor] <= tlim) {
        int32_t sidx = order[b->spawn_cursor++];
        const ShSpawnEntry *sp;
        if (wt) {
            sp = &wt->entries[sidx];
        } else {
            ShSpawnEntry *msp = &b->spawns[sidx];
            if (msp->spawned) continue;
            msp->spawned = true;
            sp = msp;
        }
        b->pending_spawns--;
        if (b->enemy_count >= SH_MAX_ENEMIES || !ensure_unit_cap(b, b->unit_count + 1)) continue;
        int32_t ridx = alloc_route_slot(b);
        if (ridx < 0) continue;

        int32_t slot = b->unit_count++;
        ShUnit *e = &b->units[slot];
        sh_unit_init_defaults(e);
        e->id = ++b->next_unit_id;
        e->slot = (int16_t)slot;
        e->route_idx = (int16_t)ridx;
        e->spawn_idx = (int16_t)sidx;
        e->side = SH_SIDE_ENEMY;
        e->kind = SH_KIND_ENEMY;
        e->player_idx = (int16_t)sp->player_idx;
        e->def_id = sp->def_id;
        e->motion = sp->motion;
        e->is_boss = sp->is_boss;
        e->in_total = sp->precounted;
        e->block_weight = (int16_t)(sp->block_weight > 0 ? sp->block_weight : 1);
        e->lpr = (int16_t)(sp->lpr > 0 ? sp->lpr : 1);
        e->x = sp->x;
        e->y = sp->y;
        e->tile_r = (int16_t)sh_round_half_even_i32(sp->y);
        e->tile_c = (int16_t)sh_round_half_even_i32(sp->x);
        e->home_r = e->tile_r;
        e->home_c = e->tile_c;
        e->hit_area = sp->hit_area;
        e->is_ranged_enemy = (sp->base.range_radius > 0.0 && !sp->base.melee_apply);
        if (sp->base.hp_recovery_per_sec > 0.0) b->active_regen_units++;

        ShRoute *rt = &b->routes[ridx];
        rt->plan_valid = false;
        rt->finished = false;
        rt->allow_diagonal = sp->route.allow_diagonal;
        rt->spawn_idx = (int16_t)sidx;
        rt->leg_count = (int16_t)sp->route.leg_count;
        rt->leg_idx = 0;
        rt->pt_count = 0;
        rt->pt_idx = 0;
        rt->plan_dest = -1;
        rt->plan_version = 0u;
        rt->tail_version = 0u;
        rt->wait_left = 0.0;
        rt->cur_leg_type = (sp->route.leg_count > 0) ? sp->route.legs[0].type : SH_LEG_MOVE;

        e->alive = true;
        e->deployed = true;
        e->deployed_at = b->time;
        e->deploy_seq = ++b->deploy_seq;
        e->aggro_seq = e->deploy_seq;
        e->spawn_seq = ++b->spawn_seq;
        e->last_block_gen = 0u; /* force initial check_block */

        const ShUnitStats *s = sh_unit_stats(b, e);
        e->hp = (e->is_boss && b->cfg.has_shared_boss) ? b->shared_boss_hp : s->max_hp;
        b->enemy_slots[b->enemy_count++] = (int16_t)slot;
        mark_enemy_index_dirty(b);
        if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_ENEMY_SPAWN)) {
            ShHookCtx ectx;
            sh_hook_ctx_init(&ectx);
            ectx.unit_slot = slot;
            ectx.target_slot = slot;
            sh_hooks_emit(b->hooks, b, SH_HOOK_ENEMY_SPAWN, &ectx);
        }
    }
}

static void tick_buffs(ShBattle *b, double dt) {
    /* O(1) skip when no unit in the battle has any active buffs or HP regeneration */
    if (b->active_buff_units <= 0 && b->active_regen_units <= 0) return;

    bool has_pool = (b->active_buff_units > 0 && b->buff_pool_count > 0);
    bool has_regen = (b->active_regen_units > 0);
    int32_t rem_buff_units = b->active_buff_units;

    for (int32_t pass = 0; pass < 2; pass++) {
        const int16_t *slots = pass == 0 ? b->ally_slots : b->enemy_slots;
        int32_t n = pass == 0 ? b->ally_count : b->enemy_count;
        for (int32_t i = 0; i < n; i++) {
            ShUnit *u = &b->units[slots[i]];
            if (!u->alive || !u->deployed) continue;
            if (!has_regen && u->buff_count == 0) continue;

            if (has_pool && u->buff_count > 0) {
                rem_buff_units--;
                for (int32_t j = u->buff_count - 1; j >= 0; j--) {
                    ShBuff *bf = &b->buff_pool[u->buff_ids[j]];
                    if (isfinite(bf->time_left)) {
                        bf->time_left -= dt;
                        if (bf->time_left <= 1e-9) {
                            sh_unit_remove_buff_idx(b, u, j);
                            continue;
                        }
                    }
                    if (bf->interval > 0.0) {
                        bf->acc += dt;
                        if (bf->acc + 1e-9 >= bf->interval) {
                            bf->acc -= bf->interval;
                            if (bf->status == SH_STATUS_RESIST) {
                                int32_t pidx = sh_unit_find_buff(b, u, 0x57A70000u + (uint32_t)SH_STATUS_PALSY);
                                if (pidx >= 0) {
                                    ShBuff *pb = &b->buff_pool[u->buff_ids[pidx]];
                                    if (--pb->stacks <= 0) sh_unit_remove_buff_idx(b, u, pidx);
                                    else u->dirty = true;
                                }
                            }
                        }
                    }
                }
            }

            if (has_regen || u->buff_count > 0) {
                const ShUnitStats *s = sh_unit_stats_fast(b, u);
                if (s->hp_regen > 0.0 && u->hp < s->max_hp) {
                    double nh = u->hp + s->hp_regen * dt;
                    u->hp = nh < s->max_hp ? nh : s->max_hp;
                }
            }
            if (!has_regen && rem_buff_units <= 0) break;
        }
    }
    if (b->active_buff_units > 0) sh_tick_elem_bursts(b, dt);
}

static void compact_enemies(ShBattle *b) {
    int32_t w = 0;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int16_t slot = b->enemy_slots[i];
        if (b->units[slot].alive) b->enemy_slots[w++] = slot;
    }
    b->enemy_count = w;
    b->enemies_dirty = false;
    mark_enemy_index_dirty(b);
}

static inline void index_add_tile(ShTickWorkspace *ws, int32_t k, int16_t slot) {
    uint8_t cnt = ws->tile_enemy_count[k];
    if (cnt == 0) ws->dirty_tiles[ws->dirty_tile_count++] = (uint16_t)k;
    if (cnt < SH_MAX_TILE_ENEMIES) {
        ws->tile_enemies[k][cnt] = slot;
        ws->tile_enemy_count[k] = (uint8_t)(cnt + 1);
    }
}

static void build_enemy_index(ShBattle *b, ShTickWorkspace *ws) {
    b->enemy_index_dirty = false;
    ws->owner = b;
    ws->owner_gen = b->ws_gen;

    for (int32_t i = 0; i < ws->dirty_tile_count; i++) {
        ws->tile_enemy_count[ws->dirty_tiles[i]] = 0;
    }
    ws->dirty_tile_count = 0;
    if (b->enemy_count <= 0) return;

    int32_t keys[32];
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t slot = b->enemy_slots[i];
        ShUnit *e = &b->units[slot];
        if (!e->alive || !e->deployed || e->hidden) continue;
        /* Zero-floor/ceil exact collider index for regular point enemies (radius 0.1) */
        if (!e->hit_area.active) {
            int32_t r = e->tile_r, c = e->tile_c;
            if (r >= 0 && r < SH_ROWS && c >= 0 && c < SH_COLS) {
                double dx = e->x - (double)c;
                double dy = e->y - (double)r;
                double adx = fabs(dx), ady = fabs(dy);
                /* Strictly inside tile interior (|dx| < 0.4 && |dy| < 0.4): single tile */
                if (adx < 0.399999999 && ady < 0.399999999) {
                    index_add_tile(ws, r * SH_COLS + c, (int16_t)slot);
                    continue;
                }
                /* Fast 1..4 neighbor check around (r, c) without floor/ceil */
                if (adx <= 0.5 + 1e-9 && ady <= 0.5 + 1e-9) {
                    index_add_tile(ws, r * SH_COLS + c, (int16_t)slot);
                    int32_t nc = (dx > 0.4 + 1e-9) ? (c + 1) : ((dx < -0.4 - 1e-9) ? (c - 1) : -1);
                    int32_t nr = (dy > 0.4 + 1e-9) ? (r + 1) : ((dy < -0.4 - 1e-9) ? (r - 1) : -1);
                    bool ok_c = (nc >= 0 && nc < SH_COLS);
                    bool ok_r = (nr >= 0 && nr < SH_ROWS);
                    if (ok_c) index_add_tile(ws, r * SH_COLS + nc, (int16_t)slot);
                    if (ok_r) index_add_tile(ws, nr * SH_COLS + c, (int16_t)slot);
                    if (ok_c && ok_r) {
                        double ex = 0.5 - adx; if (ex < 0.0) ex = 0.0;
                        double ey = 0.5 - ady; if (ey < 0.0) ey = 0.0;
                        if (ex * ex + ey * ey < 0.01) {
                            index_add_tile(ws, nr * SH_COLS + nc, (int16_t)slot);
                        }
                    }
                    continue;
                }
            }
        }
        int32_t kn = sh_collider_keys(e, keys, 32);
        for (int32_t j = 0; j < kn; j++) {
            int32_t k = keys[j];
            if (k >= 0 && k < SH_TILES) index_add_tile(ws, k, (int16_t)slot);
        }
    }
}

static inline bool blocker_for(ShBattle *b, ShUnit *u, int32_t w, bool fly) {
    if (!u->alive || !u->deployed || u->hidden) return false;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    if (us->flags & (SH_FLAG_NO_BLOCK | SH_FLAG_SLEEP | SH_FLAG_NO_NEW_BLOCK)) return false;
    if (fly && !(us->flags & SH_FLAG_BLOCK_FLY)) return false;
    if (!fly) {
        if (!u->ground || (us->flags & SH_FLAG_LIFTOFF)) return false;
        if (!sh_grid_in_bounds(u->tile_r, u->tile_c)) return false;
        if (battle_grid_ro_inline(b)->tiles[u->tile_r * SH_COLS + u->tile_c].pass != SH_PASS_ALL) return false;
    }
    return (u->block_used + w) <= us->block_cnt;
}

static bool check_block(ShBattle *b, ShUnit *e) {
    if (e->blocked_by >= 0 || e->hidden || !e->alive) return e->blocked_by >= 0;
    const ShUnitStats *es = sh_unit_stats_fast(b, e);
    if (es->flags & (SH_FLAG_UNBLOCKABLE | SH_FLAG_LEVITATE | SH_FLAG_FEAR | SH_FLAG_SLEEP)) return false;

    double ex = e->x, ey = e->y;
    int32_t r0 = sh_js_round_i32_fast(ey), c0 = sh_js_round_i32_fast(ex);
    bool fly = sh_unit_is_flying_fast(b, e);

    if (!fly) {
        if (r0 < 0 || r0 >= SH_ROWS || c0 < 0 || c0 >= SH_COLS) return false;
        uint8_t mask = b->ground_block_mask[r0 * SH_COLS + c0];
        if (!mask) return false;

        static const int32_t OFF[5][2] = { { -1, 0 }, { 0, -1 }, { 0, 0 }, { 0, 1 }, { 1, 0 } };
        int32_t w = e->block_weight;
        int32_t best_slot = -1;
        double bd = INFINITY;
        while (mask) {
            int32_t i = __builtin_ctz(mask);
            mask &= (uint8_t)(mask - 1u);
            int32_t r = r0 + OFF[i][0], c = c0 + OFF[i][1];
            int32_t oslot = b->occ[r * SH_COLS + c];
            if (oslot < 0) continue;
            ShUnit *o = &b->units[oslot];
            double dx = ex - (double)c, dy = ey - (double)r;
            double d2 = dx * dx + dy * dy;
            double r2 = (o->kind == SH_KIND_DEVICE) ? SH_BLOCK_RADIUS_SQ_DEVICE : SH_BLOCK_RADIUS_SQ_GROUND;
            if (d2 < r2 && d2 < bd && blocker_for(b, o, w, false)) {
                best_slot = oslot;
                bd = d2;
            }
        }
        if (best_slot < 0) return false;
        ShUnit *u = &b->units[best_slot];
        if (u->blocking_count >= SH_MAX_BLOCKING || u->ally_idx < 0 || !b->ally_ranges) return false;
        e->blocked_by = (int16_t)best_slot;
        b->ally_ranges[u->ally_idx].blocking[u->blocking_count++] = (int16_t)e->slot;
        u->block_used = (int16_t)(u->block_used + w);
        if (u->block_used >= sh_unit_stats_fast(b, u)->block_cnt) b->block_zone_dirty = true;
        e->moving = false;
        if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_BLOCKED)) {
            ShHookCtx bctx;
            sh_hook_ctx_init(&bctx);
            bctx.unit_slot = e->slot;
            bctx.target_slot = e->slot;
            bctx.source_slot = best_slot;
            sh_hooks_emit(b->hooks, b, SH_HOOK_BLOCKED, &bctx);
        }
        return true;
    }

    int32_t w = e->block_weight;
    int32_t best_slot = -1;
    double bd = INFINITY;
    for (int32_t r = r0 - 1; r <= r0 + 1; r++) {
        if (r < 0 || r >= SH_ROWS) continue;
        for (int32_t c = c0 - 1; c <= c0 + 1; c++) {
            if (c < 0 || c >= SH_COLS) continue;
            int32_t oslot = b->occ[r * SH_COLS + c];
            if (oslot < 0) continue;
            ShUnit *o = &b->units[oslot];
            if (!blocker_for(b, o, w, true)) continue;
            double dx = ex - (double)c, dy = ey - (double)r;
            double d2 = dx * dx + dy * dy;
            double k = 1.0 + sh_unit_stats_fast(b, o)->block_radius_scale;
            double r2 = (o->kind == SH_KIND_DEVICE) ? SH_BLOCK_RADIUS_SQ_DEVICE : (SH_BLOCK_RADIUS_SQ_FLY * k * k);
            if (d2 < r2 && d2 < bd) { best_slot = oslot; bd = d2; }
        }
    }
    if (best_slot < 0) return false;
    ShUnit *u = &b->units[best_slot];
    if (u->blocking_count >= SH_MAX_BLOCKING || u->ally_idx < 0 || !b->ally_ranges) return false;
    e->blocked_by = (int16_t)best_slot;
    b->ally_ranges[u->ally_idx].blocking[u->blocking_count++] = (int16_t)e->slot;
    u->block_used = (int16_t)(u->block_used + w);
    if (u->block_used >= sh_unit_stats_fast(b, u)->block_cnt) b->block_zone_dirty = true;
    e->moving = false;
    if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_BLOCKED)) {
        ShHookCtx bctx;
        sh_hook_ctx_init(&bctx);
        bctx.unit_slot = e->slot;
        bctx.target_slot = e->slot;
        bctx.source_slot = best_slot;
        sh_hooks_emit(b->hooks, b, SH_HOOK_BLOCKED, &bctx);
    }
    return true;
}

static void enforce_block_capacity(ShBattle *b, ShUnit *u) {
    int32_t cap = (u->alive && u->deployed) ? sh_unit_stats_fast(b, u)->block_cnt : 0;
    if (u->block_used <= cap) return;
    if (u->ally_idx >= 0 && b->ally_ranges) {
        int16_t *blk = b->ally_ranges[u->ally_idx].blocking;
        while (u->block_used > cap && u->blocking_count > 0) {
            int32_t eslot = blk[--u->blocking_count];
            ShUnit *e = &b->units[eslot];
            if (e->blocked_by == u->slot) e->blocked_by = -1;
            u->block_used = (int16_t)(u->block_used - e->block_weight);
        }
    }
    if (u->block_used < 0) u->block_used = 0;
    b->block_zone_dirty = true;
    b->block_gen++;
}

static inline void clamp_pos(ShBattle *b, ShUnit *e) {
    if (b->clamp_grid_ver != battle_grid_ro_inline(b)->version) refresh_clamp_bounds(b);
    if (e->x < b->clamp_x0) e->x = b->clamp_x0;
    else if (e->x > b->clamp_x1) e->x = b->clamp_x1;
    if (e->y < b->clamp_y0) e->y = b->clamp_y0;
    else if (e->y > b->clamp_y1) e->y = b->clamp_y1;
    e->tile_r = (int16_t)sh_round_half_even_i32(e->y);
    e->tile_c = (int16_t)sh_round_half_even_i32(e->x);
}

static const ShFlowField *battle_flow_field_ro(const ShGrid *g, int32_t er, int32_t ec,
                                               bool allow_diagonal, bool ignore_obstacles) {
    if (!g || !g->cache_fields || g->cache_count <= 0 || !sh_grid_in_bounds(er, ec)) return NULL;
    int32_t dest = er * SH_COLS + ec;
    int32_t key = (dest << 2) | ((allow_diagonal ? 1 : 0) << 1) | (ignore_obstacles ? 1 : 0);
    for (int32_t i = 0; i < g->cache_count; i++) {
        if (g->cache_keys[i] == key && g->cache_fields[i].version == g->version) {
            return &g->cache_fields[i];
        }
    }
    return NULL;
}

static int32_t battle_waypoints_ro(const ShGrid *g, int32_t sr, int32_t sc, int32_t er, int32_t ec,
                                   bool allow_diagonal, bool ignore_obstacles,
                                   int32_t *out_rc, int32_t max_pts, bool *out_cache_hit) {
    if (out_cache_hit) *out_cache_hit = false;
    if (!sh_grid_in_bounds(sr, sc) || !sh_grid_in_bounds(er, ec) || max_pts <= 0) return -1;
    int32_t start = sr * SH_COLS + sc;
    int32_t goal = er * SH_COLS + ec;
    if (start == goal) {
        if (out_cache_hit) *out_cache_hit = true;
        out_rc[0] = sr; out_rc[1] = sc;
        return 1;
    }
    const ShFlowField *f = battle_flow_field_ro(g, er, ec, allow_diagonal, ignore_obstacles);
    if (!f) return -1;
    if (out_cache_hit) *out_cache_hit = true;
    if (f->dist[start] < 0) return -1;
    int32_t n = 0;
    out_rc[n * 2] = sr; out_rc[n * 2 + 1] = sc; n++;
    int32_t k = start, guard = SH_TILES;
    while (k != goal && guard-- > 0) {
        k = f->next[k];
        if (k < 0) return -1;
        if (n < max_pts) {
            out_rc[n * 2] = k / SH_COLS;
            out_rc[n * 2 + 1] = k % SH_COLS;
            n++;
        }
    }
    return n;
}

static void plan_walk_leg(ShBattle *b, ShUnit *e, ShRoute *rt, const ShRouteLeg *leg) {
    const ShGrid *gro = battle_grid_ro_inline(b);
    int32_t sr = sh_js_round_i32_fast(e->y), sc = sh_js_round_i32_fast(e->x);
    int32_t er = leg->r, ec = leg->c;
    int32_t dest = er * SH_COLS + ec;

    rt->plan_version = gro->version;
    rt->plan_dest = (int16_t)dest;
    rt->plan_valid = true;
    rt->pt_count = 0;
    rt->pt_idx = 0;

    int32_t wp[SH_MAX_ROUTE_PTS * 2];
    bool hit = false;
    int32_t wn = battle_waypoints_ro(gro, sr, sc, er, ec, rt->allow_diagonal, false, wp, SH_MAX_ROUTE_PTS, &hit);
    if (!hit) {
        ShGrid *gm = sh_battle_grid_mut(b);
        wn = sh_grid_waypoints(gm, sr, sc, er, ec, rt->allow_diagonal, false, wp, SH_MAX_ROUTE_PTS);
        gro = gm;
    }
    if (wn <= 0) {
        bool hit2 = false;
        wn = battle_waypoints_ro(gro, sr, sc, er, ec, rt->allow_diagonal, true, wp, SH_MAX_ROUTE_PTS, &hit2);
        if (!hit2) {
            ShGrid *gm = sh_battle_grid_mut(b);
            wn = sh_grid_waypoints(gm, sr, sc, er, ec, rt->allow_diagonal, true, wp, SH_MAX_ROUTE_PTS);
            gro = gm;
        }
    }
    if (wn <= 0) {
        rt->end_x = (double)ec + leg->reach_offset_x;
        rt->end_y = (double)er + leg->reach_offset_y;
        rt->pt_count = 1;
        sync_unit_waypoint(e, rt);
        return;
    }

    int32_t start_i = 0;
    if (wn >= 2 && sh_grid_straight_clear(gro, e->x, e->y, wp[2], wp[3])) start_i = 1;
    for (int32_t i = start_i; i < wn && rt->pt_count < SH_MAX_ROUTE_PTS; i++) {
        int32_t pi = rt->pt_count++;
        rt->pts_c[pi] = (uint8_t)wp[i * 2 + 1];
        rt->pts_r[pi] = (uint8_t)wp[i * 2];
    }

    if (rt->pt_count > 0) {
        int32_t last = rt->pt_count - 1;
        rt->end_x = (double)rt->pts_c[last];
        rt->end_y = (double)rt->pts_r[last];
        if (start_i + last == wn - 1) {
            rt->end_x += leg->reach_offset_x;
            rt->end_y += leg->reach_offset_y;
        }
    }
    sync_unit_waypoint(e, rt);
}

static double route_tail_length(ShBattle *b, ShUnit *e, ShRoute *rt, int32_t idx) {
    if (idx >= rt->leg_count) return 0.0;
    const ShRouteSpec *rs = battle_route_spec(b, rt->spawn_idx);
    if (!rs) return 0.0;
    const ShGrid *gro = battle_grid_ro_inline(b);
    if (rt->tail_version != gro->version) {
        rt->leg_tail[rt->leg_count] = 0.0;
        int32_t pr = e->home_r, pc = e->home_c;
        int32_t start_r[SH_MAX_ROUTE_LEGS], start_c[SH_MAX_ROUTE_LEGS];
        for (int32_t i = 0; i < rt->leg_count; i++) {
            start_r[i] = pr; start_c[i] = pc;
            if (rs->legs[i].type == SH_LEG_MOVE || rs->legs[i].type == SH_LEG_APPEAR) {
                pr = rs->legs[i].r; pc = rs->legs[i].c;
            }
        }
        for (int32_t i = rt->leg_count - 1; i >= 0; i--) {
            const ShRouteLeg *L = &rs->legs[i];
            double len = 0.0;
            if (L->type == SH_LEG_MOVE) {
                len = sh_hypot_fast((double)(L->r - start_r[i]), (double)(L->c - start_c[i]));
                if (e->motion != SH_MOTION_FLY && sh_grid_in_bounds(start_r[i], start_c[i]) && sh_grid_in_bounds(L->r, L->c)) {
                    const ShFlowField *fro = battle_flow_field_ro(gro, L->r, L->c, rt->allow_diagonal, false);
                    double fl;
                    if (fro) {
                        fl = sh_grid_field_length_ro(fro, start_r[i] * SH_COLS + start_c[i]);
                    } else {
                        ShGrid *gm = sh_battle_grid_mut(b);
                        ShFlowField *f = sh_grid_flow_field(gm, L->r, L->c, rt->allow_diagonal, false);
                        fl = sh_grid_field_length(f, start_r[i] * SH_COLS + start_c[i]);
                        gro = gm;
                    }
                    if (isfinite(fl)) len = fl;
                }
            }
            rt->leg_tail[i] = rt->leg_tail[i + 1] + len;
        }
        rt->tail_version = gro->version;
    }
    return rt->leg_tail[idx];
}

static inline double enemy_remaining_distance(ShBattle *b, ShUnit *e) {
    uint32_t gver = battle_grid_ro_inline(b)->version;
    if (e->rem_dist_valid && e->plan_grid_ver == gver) return e->cached_rem_dist;
    if (e->route_idx < 0 || !b->routes) return 0.0;
    ShRoute *rt = &b->routes[e->route_idx];
    if (rt->finished || rt->leg_idx >= rt->leg_count) return 0.0;
    const ShRouteSpec *rs = battle_route_spec(b, rt->spawn_idx);
    if (!rs) return 0.0;
    double d = (rt->leg_idx + 1 < rt->leg_count) ? route_tail_length(b, e, rt, rt->leg_idx + 1) : 0.0;
    const ShRouteLeg *leg = &rs->legs[rt->leg_idx];
    if (leg->type == SH_LEG_MOVE && rt->plan_valid && rt->pt_idx < rt->pt_count) {
        double tx, ty;
        route_pt_xy(rt, rt->pt_idx, &tx, &ty);
        /* Exact reverse-order suffix sum: bit-identical to precomputed pts_suffix[rt->pt_idx] */
        double suf = 0.0;
        double nx = rt->end_x, ny = rt->end_y;
        for (int32_t i = rt->pt_count - 2; i >= rt->pt_idx; i--) {
            double cx = (double)rt->pts_c[i], cy = (double)rt->pts_r[i];
            suf += sh_hypot_fast(nx - cx, ny - cy);
            nx = cx; ny = cy;
        }
        d += sh_hypot_fast(tx - e->x, ty - e->y) + suf;
    } else if (leg->type == SH_LEG_MOVE) {
        d += sh_hypot_fast((double)leg->c + leg->reach_offset_x - e->x, (double)leg->r + leg->reach_offset_y - e->y);
    }
    e->cached_rem_dist = d;
    e->plan_grid_ver = gver;
    e->rem_dist_valid = true;
    return d;
}

static inline bool post_move_check_block(ShBattle *b, ShUnit *e, uint64_t eflags) {
    if (b->block_zone_dirty) rebuild_block_zone(b);
    /* Ultra-fast ground blocker reject directly inlined (1 byte load, zero function call) */
    if (e->motion != SH_MOTION_FLY &&
        !(eflags & (SH_FLAG_UNBLOCKABLE | SH_FLAG_LEVITATE | SH_FLAG_FEAR | SH_FLAG_SLEEP | SH_FLAG_FLOAT))) {
        int32_t r0 = sh_js_round_i32_fast(e->y);
        int32_t c0 = sh_js_round_i32_fast(e->x);
        if ((uint32_t)r0 >= (uint32_t)SH_ROWS || (uint32_t)c0 >= (uint32_t)SH_COLS) return false;
        if (!b->ground_block_mask[r0 * SH_COLS + c0]) return false;
    }
    return check_block(b, e);
}

static void advance_route(ShBattle *b, ShUnit *e, const ShUnitStats *es, double dt) {
    if (e->route_idx < 0 || !b->routes) { record_leak(b, e); return; }
    ShRoute *rt = &b->routes[e->route_idx];
    if (rt->finished || rt->leg_idx >= rt->leg_count) { record_leak(b, e); return; }
    uint64_t eflags = es->flags;
    if (eflags & SH_FLAG_NO_MOVE) return;

    double step_left = es->move_speed * SH_MOVE_SCALE * dt;
    if (step_left <= 0.0) return;

    uint32_t gver = battle_grid_ro_inline(b)->version;
    const ShRouteSpec *rs = battle_route_spec(b, rt->spawn_idx);
    if (!rs) { record_leak(b, e); return; }
    const ShRouteLeg *legs = rs->legs;

    /* Ultra-hot path: ground enemy walking along already-planned straight/diagonal segment */
    if (e->motion != SH_MOTION_FLY && rt->cur_leg_type == SH_LEG_MOVE &&
        rt->plan_valid && rt->plan_version == gver && rt->pt_idx < rt->pt_count) {
        while (rt->pt_idx < rt->pt_count && step_left > 1e-9) {
            double tx, ty;
            route_pt_xy(rt, rt->pt_idx, &tx, &ty);
            double dx = tx - e->x, dy = ty - e->y;
            if (dy == 0.0) {
                double d = fabs(dx);
                if (d <= step_left + 1e-9) { e->x = tx; step_left -= d; rt->pt_idx++; sync_unit_waypoint(e, rt); }
                else { e->x += (dx > 0.0 ? step_left : -step_left); step_left = 0.0; }
            } else if (dx == 0.0) {
                double d = fabs(dy);
                if (d <= step_left + 1e-9) { e->y = ty; step_left -= d; rt->pt_idx++; sync_unit_waypoint(e, rt); }
                else { e->y += (dy > 0.0 ? step_left : -step_left); step_left = 0.0; }
            } else {
                double d = sqrt(dx * dx + dy * dy);
                if (d <= step_left + 1e-9) { e->x = tx; e->y = ty; step_left -= d; rt->pt_idx++; sync_unit_waypoint(e, rt); }
                else { step_diag_exact(&e->x, &e->y, dx, dy, d, step_left); step_left = 0.0; }
            }
            e->moving = true;
            e->rem_dist_valid = false;
            mark_enemy_index_dirty(b);
            if (post_move_check_block(b, e, eflags)) return;
        }
        if (rt->pt_idx < rt->pt_count) return;
        rt->leg_idx++;
        rt->plan_valid = false;
        e->fast_walk_ready = false;
        if (rt->leg_idx < rt->leg_count) rt->cur_leg_type = legs[rt->leg_idx].type;
        if (rt->leg_idx >= rt->leg_count) {
            rt->finished = true;
            record_leak(b, e);
            return;
        }
        if (step_left <= 1e-9) return;
    }

    for (int32_t guard = 0; guard < 16 && e->alive && rt->leg_idx < rt->leg_count; guard++) {
        const ShRouteLeg *leg = &legs[rt->leg_idx];
        rt->cur_leg_type = leg->type;
        if (leg->type == SH_LEG_WAIT) {
            e->fast_walk_ready = false;
            if (rt->wait_left <= 0.0) rt->wait_left = leg->wait_time;
            rt->wait_left -= dt;
            if (rt->wait_left <= 1e-9) {
                rt->wait_left = 0.0; rt->leg_idx++; rt->plan_valid = false;
                if (rt->leg_idx < rt->leg_count) rt->cur_leg_type = legs[rt->leg_idx].type;
            }
            return;
        }
        if (leg->type == SH_LEG_DISAPPEAR) {
            e->hidden = true;
            e->fast_walk_ready = false;
            e->rem_dist_valid = false;
            battle_unblock_enemy(b, e);
            mark_enemy_index_dirty(b);
            rt->leg_idx++; rt->plan_valid = false;
            if (rt->leg_idx < rt->leg_count) rt->cur_leg_type = legs[rt->leg_idx].type;
            continue;
        }
        if (leg->type == SH_LEG_APPEAR) {
            e->hidden = false;
            e->fast_walk_ready = false;
            e->rem_dist_valid = false;
            e->x = (double)leg->c; e->y = (double)leg->r;
            mark_enemy_index_dirty(b);
            rt->leg_idx++; rt->plan_valid = false;
            if (rt->leg_idx < rt->leg_count) rt->cur_leg_type = legs[rt->leg_idx].type;
            continue;
        }

        if (e->motion == SH_MOTION_FLY) {
            double tx = (double)leg->c + leg->reach_offset_x;
            double ty = (double)leg->r + leg->reach_offset_y;
            double dx = tx - e->x, dy = ty - e->y;
            double d = (dy == 0.0) ? fabs(dx) : ((dx == 0.0) ? fabs(dy) : sh_hypot_fast(dx, dy));
            if (d <= step_left + 1e-9) {
                e->x = tx; e->y = ty;
                e->moving = true;
                e->rem_dist_valid = false;
                mark_enemy_index_dirty(b);
                step_left -= d;
                rt->leg_idx++; rt->plan_valid = false;
                if (rt->leg_idx < rt->leg_count) rt->cur_leg_type = legs[rt->leg_idx].type;
                if (post_move_check_block(b, e, eflags)) return;
                if (step_left <= 1e-9) break;
            } else {
                if (dy == 0.0) e->x += (dx > 0.0 ? step_left : -step_left);
                else if (dx == 0.0) e->y += (dy > 0.0 ? step_left : -step_left);
                else step_diag_exact(&e->x, &e->y, dx, dy, d, step_left);
                e->moving = true;
                e->rem_dist_valid = false;
                mark_enemy_index_dirty(b);
                if (post_move_check_block(b, e, eflags)) return;
                break;
            }
        } else {
            int32_t dest = leg->r * SH_COLS + leg->c;
            gver = battle_grid_ro_inline(b)->version;
            if (!rt->plan_valid || rt->plan_version != gver || rt->plan_dest != dest) {
                plan_walk_leg(b, e, rt, leg);
            }
            while (rt->pt_idx < rt->pt_count && step_left > 1e-9) {
                double tx, ty;
                route_pt_xy(rt, rt->pt_idx, &tx, &ty);
                double dx = tx - e->x, dy = ty - e->y;
                if (dy == 0.0) {
                    double d = fabs(dx);
                    if (d <= step_left + 1e-9) { e->x = tx; step_left -= d; rt->pt_idx++; sync_unit_waypoint(e, rt); }
                    else { e->x += (dx > 0.0 ? step_left : -step_left); step_left = 0.0; }
                } else if (dx == 0.0) {
                    double d = fabs(dy);
                    if (d <= step_left + 1e-9) { e->y = ty; step_left -= d; rt->pt_idx++; sync_unit_waypoint(e, rt); }
                    else { e->y += (dy > 0.0 ? step_left : -step_left); step_left = 0.0; }
                } else {
                    double d = sqrt(dx * dx + dy * dy);
                    if (d <= step_left + 1e-9) { e->x = tx; e->y = ty; step_left -= d; rt->pt_idx++; sync_unit_waypoint(e, rt); }
                    else { step_diag_exact(&e->x, &e->y, dx, dy, d, step_left); step_left = 0.0; }
                }
                e->moving = true;
                e->rem_dist_valid = false;
                mark_enemy_index_dirty(b);
                if (post_move_check_block(b, e, eflags)) return;
            }
            if (rt->pt_idx >= rt->pt_count) {
                rt->leg_idx++; rt->plan_valid = false;
                e->fast_walk_ready = false;
                if (rt->leg_idx < rt->leg_count) rt->cur_leg_type = legs[rt->leg_idx].type;
            }
            if (step_left <= 1e-9) break;
        }
    }

    if (e->alive && rt->leg_idx >= rt->leg_count) {
        rt->finished = true;
        e->fast_walk_ready = false;
        record_leak(b, e);
    }
}

static inline bool can_target_enemy(const ShBattle *b, ShUnit *attacker, ShUnit *e, const ShAttackProfile *prof) {
    if (!e->alive || e->hidden || !e->deployed) return false;
    const ShUnitStats *es = sh_unit_stats_fast(b, e);
    if (es->flags & SH_FLAG_UNTARGETABLE) return false;
    if ((es->flags & SH_FLAG_SLEEP) && !prof->hit_sleep) return false;
    if ((es->flags & SH_FLAG_STEALTH) && !(es->flags & (SH_FLAG_REVEAL | SH_FLAG_STEALTH_OFF)) && e->blocked_by < 0) return false;
    bool fly = sh_unit_is_flying_fast(b, e);
    if (fly && !prof->can_hit_fly) return false;
    if (prof->ground_only && fly) return false;
    (void)attacker;
    return true;
}

static inline bool can_target_ally(const ShBattle *b, ShUnit *e, ShUnit *a, bool ranged) {
    if (!a->alive || !a->deployed || a->hidden || a->kind == SH_KIND_DEVICE) return false;
    const ShUnitStats *as = sh_unit_stats_fast(b, a);
    if (as->flags & (SH_FLAG_UNTARGETABLE | SH_FLAG_SLEEP)) return false;
    if (ranged && (as->flags & (SH_FLAG_STEALTH | SH_FLAG_CAMOU))) {
        const ShAttackProfile *ep = sh_unit_profile_ro(b, e);
        if (e->blocked_by != a->slot || (ep && ep->block_free)) return false;
    }
    if ((as->flags & SH_FLAG_LIFTOFF) && !sh_unit_is_flying_fast(b, e)) return false;
    return true;
}

static inline int32_t aggro_cmp(const ShBattle *b, ShUnit *a, ShUnit *c) {
    double ta = sh_unit_stats_fast(b, a)->taunt, tb = sh_unit_stats_fast(b, c)->taunt;
    if (ta != tb) return tb > ta ? 1 : -1;
    int32_t sa = a->aggro_seq ? a->aggro_seq : a->deploy_seq;
    int32_t sb = c->aggro_seq ? c->aggro_seq : c->deploy_seq;
    return sb - sa;
}

static void spawn_projectile(ShBattle *b, int32_t src_slot, int32_t dst_slot, double speed,
                             ShDmgType type, double amount, double mul,
                             double def_ign_flat, double def_ign_pct,
                             double res_ign_flat, double res_ign_pct,
                             double splash_radius, double splash_mul,
                             int32_t elem_id, double elem_amount) {
    if (b->projectile_count >= SH_MAX_PROJECTILES || !ensure_proj_cap(b, b->projectile_count + 1)) return;
    ShUnit *src = &b->units[src_slot];
    ShUnit *dst = &b->units[dst_slot];
    ShProjectile *p = &b->projectiles[b->projectile_count++];
    p->id = ++b->proj_seq;
    p->x = src->x; p->y = src->y;
    p->tx = dst->x; p->ty = dst->y;
    p->source_slot = src_slot;
    p->target_slot = dst_slot;
    p->target_deploy_seq = dst->deploy_seq;
    p->speed = speed > 0.0 ? speed : SH_PROJECTILE_SPEED;
    p->age = 0.0;
    p->max_age = 10.0;
    p->hit_dead = false;
    p->alive = true;
    p->dmg_type = (uint8_t)type;
    p->amount = amount;
    p->mul = mul;
    p->def_ignore_flat = def_ign_flat;
    p->def_ignore_pct = def_ign_pct;
    p->res_ignore_flat = res_ign_flat;
    p->res_ignore_pct = res_ign_pct;
    p->splash_radius = splash_radius;
    p->splash_mul = splash_mul;
    p->elem_id = elem_id;
    p->elem_amount = elem_amount;
}

static double resolve_damage_hooked(ShBattle *b, int32_t src_slot, int32_t dst_slot,
                                    double amount, ShDmgType type, double mul,
                                    double def_ign_flat, double def_ign_pct,
                                    double res_ign_flat, double res_ign_pct) {
    if (!b->hooks) {
        return sh_deal_damage(b, src_slot, dst_slot, amount, type, mul,
                              def_ign_flat, def_ign_pct, res_ign_flat, res_ign_pct, false);
    }
    if (dst_slot < 0 || dst_slot >= b->unit_count) return 0.0;
    ShUnit *dst = &b->units[dst_slot];
    if (!dst->alive || !dst->deployed || dst->hidden) return 0.0;

    ShHookCtx hc;
    sh_hook_ctx_init(&hc);
    hc.source_slot = src_slot;
    hc.target_slot = dst_slot;
    hc.credit_slot = src_slot;
    hc.unit_slot = dst_slot;
    hc.amount = amount;
    hc.mul = mul;
    hc.dmg_type = type;
    hc.def_ign_flat = def_ign_flat;
    hc.def_ign_pct = def_ign_pct;
    hc.res_ign_flat = res_ign_flat;
    hc.res_ign_pct = res_ign_pct;

    if (sh_hooks_has(b->hooks, SH_HOOK_DAMAGE_CALCULATE)) {
        sh_hooks_emit(b->hooks, b, SH_HOOK_DAMAGE_CALCULATE, &hc);
        if (!dst->alive || hc.cancel || hc.prevented) return 0.0;
    }
    if (sh_hooks_has(b->hooks, SH_HOOK_HIT)) {
        sh_hooks_emit(b->hooks, b, SH_HOOK_HIT, &hc);
        if (!dst->alive || hc.cancel || hc.prevented) return 0.0;
    }
    if (sh_hooks_has(b->hooks, SH_HOOK_HP_DAMAGE)) {
        sh_hooks_emit(b->hooks, b, SH_HOOK_HP_DAMAGE, &hc);
        if (!dst->alive || hc.cancel || hc.prevented) return 0.0;
    }

    if (sh_hooks_has(b->hooks, SH_HOOK_FATAL) && dst->alive && dst->hp > 0.0) {
        const ShUnitStats *ts = sh_unit_stats_fast(b, dst);
        const ShUnitStats *ss = (src_slot >= 0 && src_slot < b->unit_count) ? sh_unit_stats_fast(b, &b->units[src_slot]) : NULL;
        double est = sh_mitigate(hc.amount, hc.dmg_type, ts->def, ts->res,
                                 hc.def_ign_flat + (ss ? ss->def_ignore_flat : 0.0),
                                 hc.def_ign_pct + (ss ? ss->def_ignore_pct : 0.0),
                                 hc.res_ign_flat + (ss ? ss->res_ignore_flat : 0.0),
                                 hc.res_ign_pct + (ss ? ss->res_ignore_pct : 0.0), 0.0);
        double m = isfinite(hc.mul) ? hc.mul : 1.0;
        if (ss) m *= ss->dmg_dealt_mul;
        est *= m * (hc.dmg_type == SH_DMG_ELEMENTAL ? 1.0 : ts->dmg_taken_mul);
        double eff_hp = (dst->is_boss && b->cfg.has_shared_boss) ? b->shared_boss_hp : dst->hp;
        if (est >= eff_hp && !(ts->flags & SH_FLAG_INVULNERABLE)) {
            ShHookCtx fc;
            sh_hook_ctx_init(&fc);
            fc.unit_slot = dst_slot;
            fc.target_slot = dst_slot;
            fc.source_slot = src_slot;
            fc.amount = est;
            sh_hooks_emit(b->hooks, b, SH_HOOK_FATAL, &fc);
            if (fc.prevented) {
                double dealt = eff_hp > 1.0 ? (eff_hp - 1.0) : 0.0;
                if (dst->is_boss && b->cfg.has_shared_boss) {
                    b->shared_boss_hp = 1.0;
                    dst->hp = 1.0;
                } else if (dst->hp > 1.0) {
                    dst->hp = 1.0;
                }
                if (dealt > 0.0 && sh_hooks_has(b->hooks, SH_HOOK_DAMAGED)) {
                    ShHookCtx dc = hc;
                    dc.amount = dealt;
                    sh_hooks_emit(b->hooks, b, SH_HOOK_DAMAGED, &dc);
                }
                return dealt;
            }
        }
    }

    double dealt = sh_deal_damage(b, src_slot, dst_slot, hc.amount, hc.dmg_type, hc.mul,
                                  hc.def_ign_flat, hc.def_ign_pct, hc.res_ign_flat, hc.res_ign_pct, false);
    if (dealt > 0.0 && sh_hooks_has(b->hooks, SH_HOOK_DAMAGED)) {
        ShHookCtx dc;
        sh_hook_ctx_init(&dc);
        dc.source_slot = src_slot;
        dc.target_slot = dst_slot;
        dc.credit_slot = hc.credit_slot;
        dc.unit_slot = dst_slot;
        dc.amount = dealt;
        dc.dmg_type = hc.dmg_type;
        sh_hooks_emit(b->hooks, b, SH_HOOK_DAMAGED, &dc);
    }
    return dealt;
}

static void resolve_hit(ShBattle *b, int32_t src_slot, int32_t dst_slot, double hx, double hy,
                        ShDmgType type, double amount, double mul,
                        double def_ign_flat, double def_ign_pct,
                        double res_ign_flat, double res_ign_pct,
                        double splash_radius, double splash_mul,
                        int32_t elem_id, double elem_amount) {
    if (type == SH_DMG_HEAL) {
        double hamt = amount * mul;
        if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_HEAL)) {
            ShHookCtx hc;
            sh_hook_ctx_init(&hc);
            hc.source_slot = src_slot;
            hc.target_slot = dst_slot;
            hc.unit_slot = dst_slot;
            hc.amount = hamt;
            sh_hooks_emit(b->hooks, b, SH_HOOK_HEAL, &hc);
            if (hc.cancel || hc.prevented) return;
            hamt = hc.amount;
        }
        sh_heal_unit(b, src_slot, dst_slot, hamt, false);
        return;
    }
    if (dst_slot >= 0 && dst_slot < b->unit_count) {
        resolve_damage_hooked(b, src_slot, dst_slot, amount, type, mul,
                              def_ign_flat, def_ign_pct, res_ign_flat, res_ign_pct);
        if (elem_id >= 0 && elem_amount > 0.0) {
            double eamt = elem_amount;
            bool ok_elem = true;
            if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_ELEMENT_HIT)) {
                ShHookCtx ec;
                sh_hook_ctx_init(&ec);
                ec.source_slot = src_slot;
                ec.target_slot = dst_slot;
                ec.unit_slot = dst_slot;
                ec.elem_id = (ShElemId)elem_id;
                ec.amount = eamt;
                sh_hooks_emit(b->hooks, b, SH_HOOK_ELEMENT_HIT, &ec);
                if (ec.cancel || ec.prevented) ok_elem = false;
                eamt = ec.amount;
            }
            if (ok_elem && eamt > 0.0) {
                ShUnit *dtgt = &b->units[dst_slot];
                bool had_lock = (dtgt->alive && (sh_unit_stats_fast(b, dtgt)->flags & SH_FLAG_BURST_LOCK) != 0u);
                sh_apply_element(b, src_slot, dst_slot, (ShElemId)elem_id, eamt);
                if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_ELEMENT_BURST) &&
                    !had_lock && dtgt->alive && (sh_unit_stats_fast(b, dtgt)->flags & SH_FLAG_BURST_LOCK) != 0u) {
                    ShHookCtx bc;
                    sh_hook_ctx_init(&bc);
                    bc.source_slot = src_slot;
                    bc.target_slot = dst_slot;
                    bc.unit_slot = dst_slot;
                    bc.elem_id = (ShElemId)elem_id;
                    sh_hooks_emit(b->hooks, b, SH_HOOK_ELEMENT_BURST, &bc);
                }
            }
        }
    }
    if (splash_radius > 0.0) {
        ShUnit *src = (src_slot >= 0 && src_slot < b->unit_count) ? &b->units[src_slot] : NULL;
        if (src && src->side == SH_SIDE_ALLY) {
            for (int32_t i = 0; i < b->enemy_count; i++) {
                int32_t eslot = b->enemy_slots[i];
                if (eslot == dst_slot) continue;
                ShUnit *e = &b->units[eslot];
                if (!e->alive || !e->deployed || e->hidden) continue;
                if (sh_hypot_fast(e->x - hx, e->y - hy) <= splash_radius + 1e-9) {
                    resolve_damage_hooked(b, src_slot, eslot, amount, type, mul * splash_mul,
                                          def_ign_flat, def_ign_pct, res_ign_flat, res_ign_pct);
                }
            }
        }
    }
}

static void update_enemy(ShBattle *b, ShUnit *e, double dt) {
    e->moving = false;
    const ShUnitStats *es = sh_unit_stats_fast(b, e);
    uint64_t eflags = es->flags;
    if (e->atk_cd > 0.0 && !(eflags & SH_FLAG_STUN)) e->atk_cd = attack_countdown(e->atk_cd, dt);

    if (e->blocked_by >= 0 && (eflags & (SH_FLAG_UNBLOCKABLE | SH_FLAG_LEVITATE | SH_FLAG_FEAR | SH_FLAG_SLEEP))) {
        battle_unblock_enemy(b, e);
    }
    if (!e->alive) return;
    if (e->hidden) {
        /* Hidden enemy inside a portal DISAPPEAR->WAIT->APPEAR sequence still advances its legs */
        if (e->route_idx >= 0 && b->routes) {
            ShRoute *rt = &b->routes[e->route_idx];
            const ShRouteSpec *rs = battle_route_spec(b, rt->spawn_idx);
            if (rs && rt->leg_idx < rt->leg_count) {
                ShLegType lt = (ShLegType)rs->legs[rt->leg_idx].type;
                if (lt == SH_LEG_WAIT || lt == SH_LEG_APPEAR || lt == SH_LEG_DISAPPEAR) {
                    advance_route(b, e, es, dt);
                }
            }
        }
        return;
    }

    if (eflags & SH_FLAG_STUN) {
        e->swing_active = false;
        if (e->blocked_by >= 0 && (eflags & SH_FLAG_SLEEP)) battle_unblock_enemy(b, e);
        if (b->block_zone_dirty) rebuild_block_zone(b);
        check_block(b, e);
        return;
    }

    /* Fast path: unblocked melee enemy not winding & not held -> straight to route advance! */
    if (e->blocked_by < 0 && !e->is_ranged_enemy && !e->swing_active &&
        (e->move_hold_until <= 0.0 || b->time >= e->move_hold_until - 1e-9)) {
        if (e->last_block_gen != b->block_gen) {
            if (post_move_check_block(b, e, eflags)) return;
            e->last_block_gen = b->block_gen;
        }
        advance_route(b, e, es, dt);
        return;
    }

    bool unbalanced = (e->unbalance_until > 0.0 && b->time < e->unbalance_until - 1e-9);
    if (unbalanced || (eflags & (SH_FLAG_FEAR | SH_FLAG_DISARM))) e->swing_active = false;

    bool winding = false;
    const ShAttackProfile *ep = sh_unit_profile_ro(b, e);
    const ShUnitBase *eb = sh_unit_base_ro(b, e);
    if (!unbalanced && e->swing_active) {
        winding = true;
        if (b->time + 1e-9 >= e->swing_strike_at) {
            e->swing_active = false;
            winding = false;
            bool atk_cancelled = false;
            if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_BEFORE_ATTACK)) {
                ShHookCtx bac;
                sh_hook_ctx_init(&bac);
                bac.source_slot = e->slot;
                bac.unit_slot = e->slot;
                bac.target_slot = e->swing_target_count > 0 ? e->swing_targets[0] : -1;
                sh_hooks_emit(b->hooks, b, SH_HOOK_BEFORE_ATTACK, &bac);
                if (bac.cancel || bac.prevented || !e->alive) atk_cancelled = true;
            }
            if (!atk_cancelled) {
                es = sh_unit_stats_fast(b, e);
                double dmg_amt = es->atk * es->atk_scale_mul * ep->dmg_mul;
                ShDmgType dt_type = (ShDmgType)ep->dmg_type;
                for (int32_t i = 0; i < e->swing_target_count; i++) {
                    int32_t aslot = e->swing_targets[i];
                    if (aslot < 0 || aslot >= b->unit_count) continue;
                    ShUnit *a = &b->units[aslot];
                    if (!a->alive || !a->deployed) continue;
                    if (e->swing_ranged && ep->projectile_speed > 0.0) {
                        spawn_projectile(b, e->slot, aslot, ep->projectile_speed, dt_type, dmg_amt, 1.0,
                                         ep->def_ignore_flat, ep->def_ignore_pct,
                                         ep->res_ignore_flat, ep->res_ignore_pct, 0.0, 1.0, -1, 0.0);
                    } else {
                        resolve_hit(b, e->slot, aslot, a->x, a->y, dt_type, dmg_amt, 1.0,
                                    ep->def_ignore_flat, ep->def_ignore_pct,
                                    ep->res_ignore_flat, ep->res_ignore_pct, 0.0, 1.0, -1, 0.0);
                    }
                }
                e->last_attack_at = b->time;
                e->stat_attacks++;
                if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_ATTACK)) {
                    ShHookCtx ac;
                    sh_hook_ctx_init(&ac);
                    ac.source_slot = e->slot;
                    ac.unit_slot = e->slot;
                    ac.target_slot = e->swing_target_count > 0 ? e->swing_targets[0] : -1;
                    sh_hooks_emit(b->hooks, b, SH_HOOK_ATTACK, &ac);
                }
            }
        }
    } else if (!unbalanced && (e->blocked_by >= 0 || e->is_ranged_enemy) &&
               e->atk_cd <= 0.0 && es->atk > 0.0 && ep && !ep->no_attack && !(eflags & SH_FLAG_DISARM)) {
        bool ranged_enemy = e->is_ranged_enemy;
        if (!(e->blocked_by >= 0 && (eflags & SH_FLAG_TREMBLE))) {
            int32_t cands[SH_MAX_ALLIES];
            int32_t cn = 0;
            if (ranged_enemy) {
                double reach = (eb ? eb->range_radius : 0.0) + SH_ALLY_COLLIDER_RADIUS;
                for (int32_t i = 0; i < b->ally_count; i++) {
                    int32_t aslot = b->ally_slots[i];
                    ShUnit *a = &b->units[aslot];
                    if (!can_target_ally(b, e, a, true)) continue;
                    if (e->blocked_by == aslot || sh_hypot_fast(a->x - e->x, a->y - e->y) <= reach + 1e-9) cands[cn++] = aslot;
                }
            } else {
                ShUnit *bl = &b->units[e->blocked_by];
                if (can_target_ally(b, e, bl, false)) cands[cn++] = bl->slot;
            }
            if (cn > 0) {
                int32_t pidx = e->buff_count > 0 ? sh_unit_find_buff(b, e, 0x57A70000u + (uint32_t)SH_STATUS_PALSY) : -1;
                if (pidx >= 0) {
                    ShBuff *pb = &b->buff_pool[e->buff_ids[pidx]];
                    if (--pb->stacks <= 0) sh_unit_remove_buff_idx(b, e, pidx);
                    else e->dirty = true;
                    e->atk_cd = es->interval;
                    if (ranged_enemy && !ep->no_stop_move) {
                        e->atk_stand_until = b->time + SH_ATTACK_PAUSE;
                        if (e->atk_stand_until > e->move_hold_until) e->move_hold_until = e->atk_stand_until;
                    }
                    if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_PALSY_TRIGGER)) {
                        ShHookCtx pc;
                        sh_hook_ctx_init(&pc);
                        pc.unit_slot = e->slot;
                        pc.target_slot = e->slot;
                        pc.source_slot = e->slot;
                        sh_hooks_emit(b->hooks, b, SH_HOOK_PALSY_TRIGGER, &pc);
                    }
                } else {
                    if (cn > 1) {
                        int32_t bl_slot = ep->block_free ? -1 : e->blocked_by;
                        for (int32_t i = 1; i < cn; i++) {
                            int32_t key = cands[i];
                            int32_t j = i - 1;
                            while (j >= 0) {
                                int32_t ba = (cands[j] == bl_slot) ? 0 : 1;
                                int32_t bb = (key == bl_slot) ? 0 : 1;
                                int32_t cmp = (ba != bb) ? (ba - bb) : aggro_cmp(b, &b->units[cands[j]], &b->units[key]);
                                if (cmp <= 0) break;
                                cands[j + 1] = cands[j]; j--;
                            }
                            cands[j + 1] = key;
                        }
                    }
                    int32_t max_t = ep->max_targets > 0 ? ep->max_targets : 1;
                    if (max_t > cn) max_t = cn;
                    if (max_t > SH_MAX_BLOCKING) max_t = SH_MAX_BLOCKING;
                    double windup = (eb && eb->attack_windup > 0.0) ? eb->attack_windup : 0.0;
                    double stand = (eb && eb->attack_clip > 0.0) ? eb->attack_clip : SH_ATTACK_PAUSE;
                    if (ranged_enemy && !ep->no_stop_move && b->time + stand > e->atk_stand_until) {
                        e->atk_stand_until = b->time + stand;
                        if (e->atk_stand_until > e->move_hold_until) e->move_hold_until = e->atk_stand_until;
                    }
                    e->atk_cd = es->interval;
                    if (windup > 1e-9) {
                        e->swing_active = true;
                        e->swing_strike_at = b->time + windup;
                        e->swing_target_count = (int16_t)max_t;
                        e->swing_ranged = ranged_enemy;
                        for (int32_t i = 0; i < max_t; i++) e->swing_targets[i] = (int16_t)cands[i];
                        winding = true;
                    } else {
                        bool atk_cancelled = false;
                        if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_BEFORE_ATTACK)) {
                            ShHookCtx bac;
                            sh_hook_ctx_init(&bac);
                            bac.source_slot = e->slot;
                            bac.unit_slot = e->slot;
                            bac.target_slot = max_t > 0 ? cands[0] : -1;
                            sh_hooks_emit(b->hooks, b, SH_HOOK_BEFORE_ATTACK, &bac);
                            if (bac.cancel || bac.prevented || !e->alive) atk_cancelled = true;
                        }
                        if (!atk_cancelled) {
                            double dmg_amt = es->atk * es->atk_scale_mul * ep->dmg_mul;
                            ShDmgType dt_type = (ShDmgType)ep->dmg_type;
                            for (int32_t i = 0; i < max_t; i++) {
                                ShUnit *a = &b->units[cands[i]];
                                if (ranged_enemy && ep->projectile_speed > 0.0) {
                                    spawn_projectile(b, e->slot, a->slot, ep->projectile_speed, dt_type, dmg_amt, 1.0,
                                                     ep->def_ignore_flat, ep->def_ignore_pct,
                                                     ep->res_ignore_flat, ep->res_ignore_pct, 0.0, 1.0, -1, 0.0);
                                } else {
                                    resolve_hit(b, e->slot, a->slot, a->x, a->y, dt_type, dmg_amt, 1.0,
                                                ep->def_ignore_flat, ep->def_ignore_pct,
                                                ep->res_ignore_flat, ep->res_ignore_pct, 0.0, 1.0, -1, 0.0);
                                }
                            }
                            e->last_attack_at = b->time;
                            e->stat_attacks++;
                            if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_ATTACK)) {
                                ShHookCtx ac;
                                sh_hook_ctx_init(&ac);
                                ac.source_slot = e->slot;
                                ac.unit_slot = e->slot;
                                ac.target_slot = max_t > 0 ? cands[0] : -1;
                                sh_hooks_emit(b->hooks, b, SH_HOOK_ATTACK, &ac);
                            }
                        }
                    }
                }
            }
        }
    }

    if (!e->alive || e->blocked_by >= 0) return;

    /* Skip redundant pre-move check_block if blockers haven't changed since last post-move check! */
    if (e->last_block_gen != b->block_gen) {
        if (post_move_check_block(b, e, eflags)) return;
        e->last_block_gen = b->block_gen;
    }

    if (winding || unbalanced || b->time < e->atk_stand_until - 1e-9 || b->time < e->pause_until - 1e-9) return;
    advance_route(b, e, es, dt);
}

static inline const ShAttackProfile *effective_profile_ptr(const ShBattle *b, const ShUnit *u, ShAttackProfile *buf) {
    const ShAttackProfile *up = sh_unit_profile_ro(b, u);
    if (!u->has_skill || u->ally_idx < 0 || !b->ally_ranges) return up;
    const ShSkill *sk = &b->ally_ranges[u->ally_idx].skill;
    if (!sk->enabled || !sk->active) return up;
    *buf = *up;
    if (sk->dmg_mul_override > 0.0) buf->dmg_mul *= sk->dmg_mul_override;
    if (sk->dmg_type_override >= 0) buf->dmg_type = (uint8_t)sk->dmg_type_override;
    if (sk->max_targets_override > 0) buf->max_targets = sk->max_targets_override;
    if (sk->has_can_hit_fly_override) buf->can_hit_fly = sk->can_hit_fly_override;
    return buf;
}

typedef struct TargetKey {
    int32_t slot;
    int32_t blocked;
    double prio;
    double neg_taunt;
    double rem_dist;
    int32_t spawn_seq;
} TargetKey;

static double compute_priority_key(const ShBattle *b, ShUnit *attacker, ShUnit *e, ShPriority prio) {
    switch (prio) {
        case SH_PRIO_FLY:             return sh_unit_is_flying_fast(b, e) ? 0.0 : 1.0;
        case SH_PRIO_LOW_DEF:         return sh_unit_stats_fast(b, e)->def;
        case SH_PRIO_HIGH_DEF:        return -sh_unit_stats_fast(b, e)->def;
        case SH_PRIO_RANGED:          return e->is_ranged_enemy ? 0.0 : 1.0;
        case SH_PRIO_LOWEST_HP:       return e->hp;
        case SH_PRIO_HIGHEST_HP:      return -e->hp;
        case SH_PRIO_LOWEST_HP_RATIO: { double mh = sh_unit_stats_fast(b, e)->max_hp; return mh > 0.0 ? (e->hp / mh) : 0.0; }
        case SH_PRIO_HIGHEST_ATK:     return -sh_unit_stats_fast(b, e)->atk;
        case SH_PRIO_BOSS:            return e->is_boss ? 0.0 : 1.0;
        case SH_PRIO_ELITE:           { const ShUnitBase *eb = sh_unit_base_ro(b, e); return (e->is_boss || (eb && eb->rank != SH_RANK_NORMAL)) ? 0.0 : 1.0; }
        case SH_PRIO_NOT_BURST:       return (sh_unit_stats_fast(b, e)->flags & SH_FLAG_BURST_LOCK) ? 1.0 : 0.0;
        case SH_PRIO_GROUND:          return sh_unit_is_flying_fast(b, e) ? 1.0 : 0.0;
        case SH_PRIO_HEAVIEST:        return -sh_unit_stats_fast(b, e)->mass_level;
        case SH_PRIO_NEAREST:         return sh_body_dist(e, attacker->x, attacker->y);
        case SH_PRIO_FARTHEST:        return -sh_body_dist(e, attacker->x, attacker->y);
        default:                      return 0.0;
    }
}

static int32_t acquire_targets(ShBattle *b, ShTickWorkspace *ws, ShUnit *u, const ShAttackProfile *prof, int32_t *out, int32_t max_out) {
    const ShAllyRange *ar = (u->ally_idx >= 0 && b->ally_ranges) ? &b->ally_ranges[u->ally_idx] : NULL;
    if (prof->is_heal || prof->dmg_type == SH_DMG_HEAL) {
        if (!ar) return 0;
        int32_t cands[SH_MAX_ALLIES];
        double ratios[SH_MAX_ALLIES];
        int32_t cn = 0;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t aslot = b->ally_slots[i];
            ShUnit *a = &b->units[aslot];
            if (!a->alive || !a->deployed || a->hidden || a->kind == SH_KIND_DEVICE) continue;
            int32_t ak = a->tile_r * SH_COLS + a->tile_c;
            if (ak < 0 || ak >= SH_TILES || !(ar->range_key_bits[ak >> 6] & (UINT64_C(1) << (ak & 63)))) continue;
            const ShUnitStats *as = sh_unit_stats_fast(b, a);
            if ((as->flags & SH_FLAG_HEAL_FREE) || ((as->flags & SH_FLAG_NO_HEAL) && aslot != u->slot)) continue;
            if (a->hp >= as->max_hp - 1e-9) continue;
            cands[cn] = aslot;
            ratios[cn] = as->max_hp > 0.0 ? (a->hp / as->max_hp) : 1.0;
            cn++;
        }
        for (int32_t i = 1; i < cn; i++) {
            int32_t cs = cands[i]; double cr = ratios[i];
            int32_t j = i - 1;
            while (j >= 0 && ratios[j] > cr) { cands[j + 1] = cands[j]; ratios[j + 1] = ratios[j]; j--; }
            cands[j + 1] = cs; ratios[j + 1] = cr;
        }
        int32_t lim = prof->heal_all ? cn : (prof->max_targets + (int32_t)sh_unit_stats_fast(b, u)->max_targets);
        if (lim < 1) lim = 1;
        if (lim > cn) lim = cn;
        if (lim > max_out) lim = max_out;
        for (int32_t i = 0; i < lim; i++) out[i] = cands[i];
        return lim;
    }

    if (b->enemy_count <= 0) return 0;

    bool is_all = (prof->all_in_range || prof->range_aoe);
    int32_t lim = is_all ? SH_MAX_ENEMIES : (prof->max_targets + (int32_t)sh_unit_stats_fast(b, u)->max_targets);
    if (lim < 1) lim = 1;
    if (lim > max_out) lim = max_out;
    bool air_first = (prof->priority == SH_PRIO_FLY);

    uint32_t stamp = ++ws->query_stamp;
    if (stamp == 0) {
        memset(ws->unit_seen_stamp, 0, sizeof(ws->unit_seen_stamp));
        stamp = ++ws->query_stamp;
    }
    int32_t *cands = ws->scratch_cands;
    int32_t cn = 0;

    if (ar && u->blocking_count > 0) {
        const int16_t *blk = ar->blocking;
        for (int32_t i = 0; i < u->blocking_count; i++) {
            int32_t eslot = blk[i];
            ShUnit *e = &b->units[eslot];
            if (e->blocked_by == u->slot && can_target_enemy(b, u, e, prof)) {
                ws->unit_seen_stamp[eslot] = stamp;
                cands[cn++] = eslot;
            }
        }
    }

    /* Blocking-melee fast path: when !air_first && !is_all and blocked targets already fill lim,
     * NO unblocked enemy can outrank blocked targets -> skip build_enemy_index & range scan! */
    if (ar && (air_first || is_all || cn < lim)) {
        if (b->enemy_index_dirty || ws->owner != b || ws->owner_gen != b->ws_gen) {
            build_enemy_index(b, ws);
        }
        const uint16_t *rkeys = ar->range_keys;
        int32_t rkn = ar->range_key_count;
        for (int32_t i = 0; i < rkn; i++) {
            int32_t k = rkeys[i];
            uint8_t cnt = ws->tile_enemy_count[k];
            if (cnt == 0) continue;
            const int16_t *te = ws->tile_enemies[k];
            for (uint8_t j = 0; j < cnt; j++) {
                int32_t eslot = te[j];
                if (ws->unit_seen_stamp[eslot] == stamp) continue;
                ws->unit_seen_stamp[eslot] = stamp;
                ShUnit *e = &b->units[eslot];
                if (can_target_enemy(b, u, e, prof)) cands[cn++] = eslot;
            }
        }
    }

    if (cn == 0) return 0;
    if (cn == 1) { out[0] = cands[0]; return 1; }

    /* O(n) single-target argmin fast path (covers ~95% of operators): zero TargetKey array,
     * zero insertion sort, lazy enemy_remaining_distance only on (blocked, prio, taunt) ties! */
    if (lim == 1) {
        ShPriority pmode = (ShPriority)prof->priority;
        ShUnit *be = &b->units[cands[0]];
        int32_t best_slot = be->slot;
        int32_t best_blocked = (be->blocked_by == u->slot) ? 0 : 1;
        double best_prio = (pmode == SH_PRIO_NONE) ? 0.0 : compute_priority_key(b, u, be, pmode);
        double best_neg_taunt = -sh_unit_stats_fast(b, be)->taunt;
        int32_t best_spawn_seq = be->spawn_seq;
        double best_rem_dist = 0.0;
        bool best_rem_ready = false;

        for (int32_t i = 1; i < cn; i++) {
            ShUnit *e = &b->units[cands[i]];
            int32_t e_blocked = (e->blocked_by == u->slot) ? 0 : 1;
            double e_prio = (pmode == SH_PRIO_NONE) ? 0.0 : compute_priority_key(b, u, e, pmode);
            if (air_first) {
                if (e_prio != best_prio) {
                    if (e_prio < best_prio) goto take_e;
                    continue;
                }
                if (e_blocked != best_blocked) {
                    if (e_blocked < best_blocked) goto take_e;
                    continue;
                }
            } else {
                if (e_blocked != best_blocked) {
                    if (e_blocked < best_blocked) goto take_e;
                    continue;
                }
                if (e_prio != best_prio) {
                    if (e_prio < best_prio) goto take_e;
                    continue;
                }
            }
            double e_neg_taunt = -sh_unit_stats_fast(b, e)->taunt;
            if (e_neg_taunt != best_neg_taunt) {
                if (e_neg_taunt < best_neg_taunt) {
                    best_slot = e->slot; best_blocked = e_blocked; best_prio = e_prio;
                    best_neg_taunt = e_neg_taunt; best_spawn_seq = e->spawn_seq; best_rem_ready = false;
                }
                continue;
            }
            if (!best_rem_ready) {
                best_rem_dist = enemy_remaining_distance(b, &b->units[best_slot]);
                best_rem_ready = true;
            }
            double e_rem_dist = enemy_remaining_distance(b, e);
            if (e_rem_dist < best_rem_dist || (e_rem_dist == best_rem_dist && e->spawn_seq < best_spawn_seq)) {
                best_slot = e->slot; best_blocked = e_blocked; best_prio = e_prio;
                best_neg_taunt = e_neg_taunt; best_spawn_seq = e->spawn_seq;
                best_rem_dist = e_rem_dist; best_rem_ready = true;
            }
            continue;
        take_e:
            best_slot = e->slot; best_blocked = e_blocked; best_prio = e_prio;
            best_neg_taunt = -sh_unit_stats_fast(b, e)->taunt;
            best_spawn_seq = e->spawn_seq; best_rem_ready = false;
        }
        out[0] = best_slot;
        return 1;
    }

    if (cn > 1) {
        TargetKey small_keys[32];
        TargetKey *keys = cn <= 32 ? small_keys : (TargetKey *)malloc((size_t)cn * sizeof(TargetKey));
        for (int32_t i = 0; i < cn; i++) {
            ShUnit *e = &b->units[cands[i]];
            keys[i].slot = e->slot;
            keys[i].blocked = (e->blocked_by == u->slot) ? 0 : 1;
            keys[i].prio = compute_priority_key(b, u, e, (ShPriority)prof->priority);
            keys[i].neg_taunt = -sh_unit_stats_fast(b, e)->taunt;
            keys[i].rem_dist = enemy_remaining_distance(b, e);
            keys[i].spawn_seq = e->spawn_seq;
        }
        for (int32_t i = 1; i < cn; i++) {
            TargetKey cur = keys[i];
            int32_t j = i - 1;
            while (j >= 0) {
                const TargetKey *a = &keys[j];
                double d = 0.0;
                if (air_first && a->prio != cur.prio) d = a->prio - cur.prio;
                else if (a->blocked != cur.blocked) d = (double)(a->blocked - cur.blocked);
                else if (a->prio != cur.prio) d = a->prio - cur.prio;
                else if (a->neg_taunt != cur.neg_taunt) d = a->neg_taunt - cur.neg_taunt;
                else if (a->rem_dist != cur.rem_dist) d = a->rem_dist - cur.rem_dist;
                else d = (double)(a->spawn_seq - cur.spawn_seq);
                if (d <= 0.0) break;
                keys[j + 1] = keys[j]; j--;
            }
            keys[j + 1] = cur;
        }
        for (int32_t i = 0; i < cn; i++) cands[i] = keys[i].slot;
        if (keys != small_keys) free(keys);
    }

    if (lim > cn) lim = cn;
    for (int32_t i = 0; i < lim; i++) out[i] = cands[i];
    return lim;
}

static void tick_skill(ShBattle *b, ShUnit *u, double dt) {
    if (!u->has_skill || u->ally_idx < 0 || !b->ally_ranges) return;
    ShSkill *sk = &b->ally_ranges[u->ally_idx].skill;
    if (!sk->enabled) return;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    if (sk->active) {
        if (isfinite(sk->active_left)) {
            sk->active_left -= dt;
            if (sk->active_left <= 1e-9) {
                sk->active = false;
                sk->active_left = 0.0;
                sk->sp = 0.0;
                int32_t bidx = sh_unit_find_buff(b, u, 0x5B110001u);
                if (bidx >= 0) sh_unit_remove_buff_idx(b, u, bidx);
            }
        }
        return;
    }
    if (sk->sp_type == 0 && !(us->flags & SH_FLAG_NO_SP)) {
        double cost = sk->sp_cost + us->sp_cost_flat;
        if (cost < 1.0) cost = 1.0;
        sk->sp += us->sp_recovery * dt;
        if (sk->sp > cost) sk->sp = cost;
    }
}

static bool try_cast_skill(ShBattle *b, ShUnit *u) {
    if (!u->has_skill || u->ally_idx < 0 || !b->ally_ranges) return false;
    ShSkill *sk = &b->ally_ranges[u->ally_idx].skill;
    if (!sk->enabled || sk->active) return false;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    if (us->flags & SH_FLAG_STUN) return false;
    double cost = sk->sp_cost + us->sp_cost_flat;
    if (cost < 1.0) cost = 1.0;
    if (sk->sp + 1e-9 < cost) return false;
    if (!sk->auto_cast && b->time + 1e-9 < sk->op_ready_at) return false;

    sk->sp = 0.0;
    if (!sk->auto_cast) sk->op_ready_at = b->time + SH_AUTO_OP_COOLDOWN;

    if (sk->duration > 0.0) {
        sk->active = true;
        sk->active_left = sk->duration;
        if (sk->atk_pct_bonus != 0.0 || sk->def_pct_bonus != 0.0 || sk->aspd_bonus != 0.0 || sk->range_extend_bonus != 0) {
            ShBuff sb;
            memset(&sb, 0, sizeof(sb));
            sb.key_hash = 0x5B110001u;
            sb.source_uid = u->slot;
            sb.duration = sk->duration;
            sb.stacks = 1;
            sb.max_stacks = 1;
            sb.refresh = SH_REFRESH_REPLACE;
            if (sk->atk_pct_bonus != 0.0) { sb.add_mask |= (1u << SH_ADD_ATK_PCT); sb.add_vals[SH_ADD_ATK_PCT] = sk->atk_pct_bonus; }
            if (sk->def_pct_bonus != 0.0) { sb.add_mask |= (1u << SH_ADD_DEF_PCT); sb.add_vals[SH_ADD_DEF_PCT] = sk->def_pct_bonus; }
            if (sk->aspd_bonus != 0.0)    { sb.add_mask |= (1u << SH_ADD_ASPD);    sb.add_vals[SH_ADD_ASPD] = sk->aspd_bonus; }
            if (sk->range_extend_bonus != 0) { sb.add_mask |= (1u << SH_ADD_RANGE_EXTEND); sb.add_vals[SH_ADD_RANGE_EXTEND] = (double)sk->range_extend_bonus; }
            sh_unit_add_buff(b, u, &sb);
        }
    }
    return true;
}

static void note_attack_commit(ShBattle *b, ShTickWorkspace *ws, double dt) {
    if (b->enemy_count <= 0) return;
    double cd_lim = dt + 1e-9;
    for (int32_t i = 0; i < b->ally_count; i++) {
        ShUnit *u = &b->units[b->ally_slots[i]];
        if (u->commit_target_count) u->commit_target_count = 0;
        if (u->atk_cd > cd_lim || !u->alive || !u->deployed || u->hidden) continue;
        if (u->atk_cd <= 0.0 && !u->had_target) continue;
        const ShUnitStats *us = sh_unit_stats_fast(b, u);
        if (us->flags & (SH_FLAG_STUN | SH_FLAG_DISARM)) continue;
        ShAttackProfile prof_buf;
        const ShAttackProfile *prof = effective_profile_ptr(b, u, &prof_buf);
        bool sk_active = (u->ally_idx >= 0 && b->ally_ranges && b->ally_ranges[u->ally_idx].skill.active);
        if (prof->no_attack || (prof->no_attack_unless_skill && !sk_active) || prof->is_heal || prof->dmg_type == SH_DMG_HEAL || prof->all_in_range || prof->range_aoe) continue;
        int32_t tn = acquire_targets(b, ws, u, prof, ws->scratch_targets, SH_MAX_BLOCKING);
        u->commit_target_count = (int16_t)tn;
        if (tn > 0 && u->ally_idx >= 0 && b->ally_ranges) {
            int16_t *ct = b->ally_ranges[u->ally_idx].commit_targets;
            for (int32_t k = 0; k < tn; k++) ct[k] = (int16_t)ws->scratch_targets[k];
        }
    }
}

static void update_ally(ShBattle *b, ShTickWorkspace *ws, ShUnit *u, double dt) {
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    if (u->atk_cd > 0.0 && u->alive && u->deployed && !u->hidden && !(us->flags & SH_FLAG_STUN)) {
        u->atk_cd = attack_countdown(u->atk_cd, dt);
    }
    if (u->blocking_count > 0 && u->block_used > us->block_cnt) {
        enforce_block_capacity(b, u);
        us = sh_unit_stats_fast(b, u);
    }
    if (!u->alive || !u->deployed || u->hidden || (us->flags & SH_FLAG_STUN)) return;
    if (u->atk_cd > 0.0) return;

    if (u->ally_idx >= 0 && b->ally_ranges) {
        ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
        if (ar->cached_range_extend != us->range_extend || ar->cached_base_extend != us->base_range_extend) {
            sh_unit_refresh_range(b, u);
        }
    }

    ShAttackProfile prof_buf;
    const ShAttackProfile *prof = effective_profile_ptr(b, u, &prof_buf);
    bool sk_active = (u->ally_idx >= 0 && b->ally_ranges && b->ally_ranges[u->ally_idx].skill.active);
    if (prof->no_attack || (prof->no_attack_unless_skill && !sk_active) || (us->flags & SH_FLAG_DISARM)) return;

    int32_t *targets = ws->scratch_targets;
    int32_t tn = acquire_targets(b, ws, u, prof, targets, SH_MAX_ENEMIES);
    if (tn == 0 && u->commit_target_count > 0 && u->ally_idx >= 0 && b->ally_ranges) {
        const int16_t *ct = b->ally_ranges[u->ally_idx].commit_targets;
        for (int32_t i = 0; i < u->commit_target_count; i++) {
            ShUnit *e = &b->units[ct[i]];
            if (can_target_enemy(b, u, e, prof)) targets[tn++] = e->slot;
        }
    }
    if (tn == 0) { u->had_target = false; return; }
    u->had_target = true;

    if (u->has_skill && try_cast_skill(b, u)) {
        us = sh_unit_stats_fast(b, u);
        if (u->ally_idx >= 0 && b->ally_ranges && b->ally_ranges[u->ally_idx].cached_range_extend != us->range_extend) {
            sh_unit_refresh_range(b, u);
        }
        prof = effective_profile_ptr(b, u, &prof_buf);
        if (prof->no_attack || !u->alive) return;
        tn = acquire_targets(b, ws, u, prof, targets, SH_MAX_ENEMIES);
        if (tn == 0) return;
    }

    if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_BEFORE_ATTACK)) {
        bool sk_was_active = (u->ally_idx >= 0 && b->ally_ranges && b->ally_ranges[u->ally_idx].skill.active);
        ShHookCtx bac;
        sh_hook_ctx_init(&bac);
        bac.source_slot = u->slot;
        bac.unit_slot = u->slot;
        bac.target_slot = targets[0];
        sh_hooks_emit(b->hooks, b, SH_HOOK_BEFORE_ATTACK, &bac);
        if (bac.cancel || bac.prevented || !u->alive) {
            double iv_c = sh_unit_stats_fast(b, u)->interval;
            if (iv_c > u->atk_cd) u->atk_cd = iv_c;
            return;
        }
        us = sh_unit_stats_fast(b, u);
        if (u->ally_idx >= 0 && b->ally_ranges) {
            ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
            if (ar->cached_range_extend != us->range_extend || ar->cached_base_extend != us->base_range_extend) {
                sh_unit_refresh_range(b, u);
            }
        }
        prof = effective_profile_ptr(b, u, &prof_buf);
        if (prof->no_attack || (us->flags & SH_FLAG_DISARM) || !u->alive) return;
        bool sk_now_active = (u->ally_idx >= 0 && b->ally_ranges && b->ally_ranges[u->ally_idx].skill.active);
        if (sk_now_active && !sk_was_active) {
            tn = acquire_targets(b, ws, u, prof, targets, SH_MAX_ENEMIES);
            if (tn == 0) return;
        }
    }

    double amt = us->atk * us->atk_scale_mul * prof->dmg_mul;
    ShDmgType dtype = prof->is_heal ? SH_DMG_HEAL : (ShDmgType)prof->dmg_type;
    int32_t hits = prof->multi_hit > 0 ? prof->multi_hit : 1;
    double elem_amt = (prof->elem_id >= 0 && prof->elem_ratio > 0.0) ? (amt * prof->elem_ratio) : 0.0;

    for (int32_t i = 0; i < tn; i++) {
        int32_t tslot = targets[i];
        ShUnit *tgt = &b->units[tslot];
        for (int32_t h = 0; h < hits; h++) {
            if (prof->ranged && prof->projectile_speed > 0.0 && dtype != SH_DMG_HEAL) {
                spawn_projectile(b, u->slot, tslot, prof->projectile_speed, dtype, amt, 1.0,
                                 prof->def_ignore_flat, prof->def_ignore_pct,
                                 prof->res_ignore_flat, prof->res_ignore_pct,
                                 prof->splash_radius, prof->splash_mul, prof->elem_id, elem_amt);
            } else {
                resolve_hit(b, u->slot, tslot, tgt->x, tgt->y, dtype, amt, 1.0,
                            prof->def_ignore_flat, prof->def_ignore_pct,
                            prof->res_ignore_flat, prof->res_ignore_pct,
                            prof->splash_radius, prof->splash_mul, prof->elem_id, elem_amt);
            }
        }
    }

    u->last_attack_at = b->time;
    u->stat_attacks++;
    if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_ATTACK)) {
        ShHookCtx ac;
        sh_hook_ctx_init(&ac);
        ac.source_slot = u->slot;
        ac.unit_slot = u->slot;
        ac.target_slot = targets[0];
        sh_hooks_emit(b->hooks, b, SH_HOOK_ATTACK, &ac);
    }
    if (u->has_skill && u->ally_idx >= 0 && b->ally_ranges) {
        ShSkill *sk = &b->ally_ranges[u->ally_idx].skill;
        if (sk->enabled && sk->sp_type == 1 && !sk->active && !(us->flags & SH_FLAG_NO_SP)) {
            double cost = sk->sp_cost + us->sp_cost_flat;
            if (cost < 1.0) cost = 1.0;
            sk->sp += 1.0;
            if (sk->sp > cost) sk->sp = cost;
        }
    }

    double iv = sh_unit_stats_fast(b, u)->interval;
    if (iv > u->atk_cd) u->atk_cd = iv;
}

static void update_projectiles(ShBattle *b, ShTickWorkspace *ws, double dt) {
    if (b->projectile_count <= 0) return;
    ShProjectile *arrived = ws->scratch_arrived;
    int32_t an = 0, keep = 0;

    for (int32_t i = 0; i < b->projectile_count; i++) {
        ShProjectile p = b->projectiles[i];
        p.age += dt;
        if (p.target_slot >= 0 && p.target_slot < b->unit_count) {
            ShUnit *t = &b->units[p.target_slot];
            if (t->alive && !t->hidden && t->deploy_seq == p.target_deploy_seq) {
                p.tx = t->x; p.ty = t->y;
            } else if (!p.hit_dead) {
                continue;
            } else {
                p.target_slot = -1;
            }
        }
        double dx = p.tx - p.x, dy = p.ty - p.y;
        double d = sh_hypot_fast(dx, dy);
        double step = p.speed * dt;
        bool lands = (d <= step) || (p.age >= p.max_age);
        if (lands) { p.x = p.tx; p.y = p.ty; arrived[an++] = p; }
        else { step_diag_exact(&p.x, &p.y, dx, dy, d, step); b->projectiles[keep++] = p; }
    }
    b->projectile_count = keep;

    for (int32_t i = 0; i < an; i++) {
        const ShProjectile *p = &arrived[i];
        int32_t tslot = -1;
        if (p->target_slot >= 0 && p->target_slot < b->unit_count) {
            ShUnit *t = &b->units[p->target_slot];
            if (t->alive && t->deploy_seq == p->target_deploy_seq) tslot = p->target_slot;
        }
        resolve_hit(b, p->source_slot, tslot, p->x, p->y, (ShDmgType)p->dmg_type, p->amount, p->mul,
                    p->def_ignore_flat, p->def_ignore_pct, p->res_ignore_flat, p->res_ignore_pct,
                    p->splash_radius, p->splash_mul, p->elem_id, p->elem_amount);
    }
}

static void check_redeploys(ShBattle *b) {
    if (b->down_op_count <= 0) return;
    for (int32_t i = 0; i < b->ally_count; i++) {
        ShUnit *u = &b->units[b->ally_slots[i]];
        if (u->kind != SH_KIND_OP || u->alive || u->removed || !u->has_body) continue;
        if (b->time + 1e-9 < u->respawn_at) continue;
        if (u->player_idx < 0 || u->player_idx >= b->player_count) continue;
        ShPlayerState *ps = &b->players[u->player_idx];
        const ShUnitBase *ub = sh_unit_base_ro(b, u);
        double cost = (ub ? ub->cost : 0.0) * sh_unit_stats_fast(b, u)->cost_mul;
        if (u->persist_free_redeploys > 0) cost = 0.0;
        if (ps->dp + 1e-9 < cost) continue;
        if (!sh_grid_in_bounds(u->body_r, u->body_c)) continue;
        if (b->occ[u->body_r * SH_COLS + u->body_c] >= 0) continue;

        if (u->persist_free_redeploys > 0) u->persist_free_redeploys--;
        else ps->dp -= cost;
        u->tile_r = u->body_r; u->tile_c = u->body_c;
        deploy_unit(b, u, false);
    }
}

static inline bool any_enemy_alive(const ShBattle *b) {
    for (int32_t i = 0; i < b->enemy_count; i++) {
        const ShUnit *e = &b->units[b->enemy_slots[i]];
        if (e->alive && e->kind != SH_KIND_DEVICE) return true;
    }
    return false;
}

static void finish_battle(ShBattle *b, ShEndReason reason) {
    if (b->finished) return;
    b->finished = true;
    b->reason = (uint8_t)reason;
    b->projectile_count = 0;
    b->last_result = sh_battle_result(b);
    if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_BATTLE_END)) {
        ShHookCtx ectx;
        memset(&ectx, 0, sizeof(ectx));
        sh_hooks_emit(b->hooks, b, SH_HOOK_BATTLE_END, &ectx);
    }
}

static void timeout_battle(ShBattle *b) {
    for (int32_t i = 0; i < b->enemy_count; i++) {
        ShUnit *e = &b->units[b->enemy_slots[i]];
        if (!e->alive || e->is_boss || e->no_leak) continue;
        record_leak(b, e);
    }
    if (b->shared_wave) {
        const ShWaveTemplate *wt = b->shared_wave;
        for (int32_t i = b->spawn_cursor; i < wt->count; i++) {
            if (wt->entries[wt->order[i]].precounted) {
                b->unspawned_count++;
                b->total--;
            }
        }
        b->spawn_cursor = wt->count;
    } else {
        for (int32_t i = 0; i < b->spawn_count; i++) {
            if (!b->spawns[i].spawned && b->spawns[i].precounted) {
                b->unspawned_count++;
                b->total--;
            }
        }
    }
    b->pending_spawns = 0;
    finish_battle(b, SH_END_TIMEOUT);
}

static void check_end(ShBattle *b) {
    if (b->finished) return;
    if (b->cfg.has_shared_boss && b->shared_boss_hp <= 0.0) { finish_battle(b, SH_END_CLEARED); return; }
    bool pool_holds = b->cfg.has_shared_boss && (b->cfg.kind == SH_BATTLE_BOSS || b->cfg.kind == SH_BATTLE_HIDDEN);
    bool sched_holds = b->hooks && sh_sched_holds_battle(b->hooks);
    if (b->cfg.auto_finish && !pool_holds && !sched_holds && b->pending_spawns <= 0 && b->started && !any_enemy_alive(b)) {
        finish_battle(b, SH_END_CLEARED); return;
    }
    if (b->time >= b->cfg.time_limit - 1e-9 || b->time >= SH_MAX_BATTLE_TIME) timeout_battle(b);
}

/* =========================================================================
 * Bit-Exact IEEE-754 Vectorized Enemy Movement (AVX-512 8-wide / AVX2 4-wide)
 * Flush-on-side-effect batcher: packs non-contiguous fast-walk enemies even
 * when interleaved with blocked enemies (handling blocked atk_cd countdowns
 * inline without breaking SIMD batches!). Always preserves 100% exact
 * sequential side-effect order and strictly non-FMA IEEE-754 rounding.
 * ========================================================================= */
#if defined(__AVX512F__) && defined(__AVX512DQ__)
static inline void flush_walk_batch8(ShBattle *b, ShUnit *const u[8], uint32_t grid_ver, double dt) {
    double x_a[8], y_a[8], tx_a[8], ty_a[8], spd_a[8];
    for (int32_t k = 0; k < 8; k++) {
        ShUnit *e = u[k];
        x_a[k] = e->x; y_a[k] = e->y;
        tx_a[k] = e->cur_tx; ty_a[k] = e->cur_ty;
        spd_a[k] = e->s.move_speed;
    }
    __m512d vx = _mm512_loadu_pd(x_a);
    __m512d vy = _mm512_loadu_pd(y_a);
    __m512d vtx = _mm512_loadu_pd(tx_a);
    __m512d vty = _mm512_loadu_pd(ty_a);
    __m512d vspd = _mm512_loadu_pd(spd_a);
    __m512d vstep = _mm512_mul_pd(_mm512_mul_pd(vspd, _mm512_set1_pd(SH_MOVE_SCALE)), _mm512_set1_pd(dt));
    __m512d vdx = _mm512_sub_pd(vtx, vx);
    __m512d vdy = _mm512_sub_pd(vty, vy);
    __m512d vd2 = _mm512_add_pd(_mm512_mul_pd(vdx, vdx), _mm512_mul_pd(vdy, vdy));
    __m512d vd = _mm512_sqrt_pd(vd2);
    __m512d vlim = _mm512_add_pd(vstep, _mm512_set1_pd(1e-9));
    __mmask8 m_mid = _mm512_cmp_pd_mask(vd, vlim, _CMP_GT_OQ);

    __m512d vnx = _mm512_add_pd(vx, _mm512_mul_pd(_mm512_div_pd(vdx, vd), vstep));
    __m512d vny = _mm512_add_pd(vy, _mm512_mul_pd(_mm512_div_pd(vdy, vd), vstep));

    __m512d vhalf = _mm512_set1_pd(0.5);
    __m256i vr0 = _mm512_cvttpd_epi32(_mm512_roundscale_pd(_mm512_add_pd(vny, vhalf), _MM_FROUND_TO_NEG_INF | _MM_FROUND_NO_EXC));
    __m256i vc0 = _mm512_cvttpd_epi32(_mm512_roundscale_pd(_mm512_add_pd(vnx, vhalf), _MM_FROUND_TO_NEG_INF | _MM_FROUND_NO_EXC));
    int32_t r0_a[8], c0_a[8];
    _mm256_storeu_si256((__m256i *)r0_a, vr0);
    _mm256_storeu_si256((__m256i *)c0_a, vc0);

    int32_t accept = 0;
    for (; accept < 8; accept++) {
        if (!(m_mid & (1u << accept))) break;
        int32_t r0 = r0_a[accept], c0 = c0_a[accept];
        if ((uint32_t)r0 < (uint32_t)SH_ROWS && (uint32_t)c0 < (uint32_t)SH_COLS &&
            b->ground_block_mask[r0 * SH_COLS + c0] != 0u) {
            break;
        }
    }

    if (accept > 0) {
        if (b->clamp_grid_ver != grid_ver) refresh_clamp_bounds(b);
        vnx = _mm512_min_pd(_mm512_max_pd(vnx, _mm512_set1_pd(b->clamp_x0)), _mm512_set1_pd(b->clamp_x1));
        vny = _mm512_min_pd(_mm512_max_pd(vny, _mm512_set1_pd(b->clamp_y0)), _mm512_set1_pd(b->clamp_y1));
        __m256i vtr = _mm512_cvttpd_epi32(_mm512_roundscale_pd(vny, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC));
        __m256i vtc = _mm512_cvttpd_epi32(_mm512_roundscale_pd(vnx, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC));
        double nx_a[8], ny_a[8];
        int32_t tr_a[8], tc_a[8];
        _mm512_storeu_pd(nx_a, vnx);
        _mm512_storeu_pd(ny_a, vny);
        _mm256_storeu_si256((__m256i *)tr_a, vtr);
        _mm256_storeu_si256((__m256i *)tc_a, vtc);
        for (int32_t k = 0; k < accept; k++) {
            ShUnit *e = u[k];
            e->x = nx_a[k]; e->y = ny_a[k];
            e->tile_r = (int16_t)tr_a[k]; e->tile_c = (int16_t)tc_a[k];
            e->moving = true; e->rem_dist_valid = false;
        }
        mark_enemy_index_dirty(b);
    }
    for (int32_t k = accept; k < 8 && !b->end_req; k++) {
        ShUnit *e = u[k];
        update_enemy(b, e, dt);
        if (e->alive && e->moving) clamp_pos(b, e);
    }
}
#endif

#if defined(__AVX2__)
static inline void flush_walk_batch4(ShBattle *b, ShUnit *const u[4], uint32_t grid_ver, double dt) {
    double x_a[4], y_a[4], tx_a[4], ty_a[4], spd_a[4];
    for (int32_t k = 0; k < 4; k++) {
        ShUnit *e = u[k];
        x_a[k] = e->x; y_a[k] = e->y;
        tx_a[k] = e->cur_tx; ty_a[k] = e->cur_ty;
        spd_a[k] = e->s.move_speed;
    }
    __m256d vx = _mm256_loadu_pd(x_a);
    __m256d vy = _mm256_loadu_pd(y_a);
    __m256d vtx = _mm256_loadu_pd(tx_a);
    __m256d vty = _mm256_loadu_pd(ty_a);
    __m256d vspd = _mm256_loadu_pd(spd_a);
    __m256d vstep = _mm256_mul_pd(_mm256_mul_pd(vspd, _mm256_set1_pd(SH_MOVE_SCALE)), _mm256_set1_pd(dt));
    __m256d vdx = _mm256_sub_pd(vtx, vx);
    __m256d vdy = _mm256_sub_pd(vty, vy);
    __m256d vd2 = _mm256_add_pd(_mm256_mul_pd(vdx, vdx), _mm256_mul_pd(vdy, vdy));
    __m256d vd = _mm256_sqrt_pd(vd2);
    __m256d vlim = _mm256_add_pd(vstep, _mm256_set1_pd(1e-9));
    int32_t m_mid = _mm256_movemask_pd(_mm256_cmp_pd(vd, vlim, _CMP_GT_OQ));

    __m256d vnx = _mm256_add_pd(vx, _mm256_mul_pd(_mm256_div_pd(vdx, vd), vstep));
    __m256d vny = _mm256_add_pd(vy, _mm256_mul_pd(_mm256_div_pd(vdy, vd), vstep));

    __m256d vhalf = _mm256_set1_pd(0.5);
    __m128i vr0 = _mm256_cvttpd_epi32(_mm256_floor_pd(_mm256_add_pd(vny, vhalf)));
    __m128i vc0 = _mm256_cvttpd_epi32(_mm256_floor_pd(_mm256_add_pd(vnx, vhalf)));
    int32_t r0_a[4], c0_a[4];
    _mm_storeu_si128((__m128i *)r0_a, vr0);
    _mm_storeu_si128((__m128i *)c0_a, vc0);

    int32_t accept = 0;
    for (; accept < 4; accept++) {
        if (!(m_mid & (1 << accept))) break;
        int32_t r0 = r0_a[accept], c0 = c0_a[accept];
        if ((uint32_t)r0 < (uint32_t)SH_ROWS && (uint32_t)c0 < (uint32_t)SH_COLS &&
            b->ground_block_mask[r0 * SH_COLS + c0] != 0u) {
            break;
        }
    }

    if (accept > 0) {
        if (b->clamp_grid_ver != grid_ver) refresh_clamp_bounds(b);
        vnx = _mm256_min_pd(_mm256_max_pd(vnx, _mm256_set1_pd(b->clamp_x0)), _mm256_set1_pd(b->clamp_x1));
        vny = _mm256_min_pd(_mm256_max_pd(vny, _mm256_set1_pd(b->clamp_y0)), _mm256_set1_pd(b->clamp_y1));
        __m128i vtr = _mm256_cvttpd_epi32(_mm256_round_pd(vny, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC));
        __m128i vtc = _mm256_cvttpd_epi32(_mm256_round_pd(vnx, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC));
        double nx_a[4], ny_a[4];
        int32_t tr_a[4], tc_a[4];
        _mm256_storeu_pd(nx_a, vnx);
        _mm256_storeu_pd(ny_a, vny);
        _mm_storeu_si128((__m128i *)tr_a, vtr);
        _mm_storeu_si128((__m128i *)tc_a, vtc);
        for (int32_t k = 0; k < accept; k++) {
            ShUnit *e = u[k];
            e->x = nx_a[k]; e->y = ny_a[k];
            e->tile_r = (int16_t)tr_a[k]; e->tile_c = (int16_t)tc_a[k];
            e->moving = true; e->rem_dist_valid = false;
        }
        mark_enemy_index_dirty(b);
    }
    for (int32_t k = accept; k < 4 && !b->end_req; k++) {
        ShUnit *e = u[k];
        update_enemy(b, e, dt);
        if (e->alive && e->moving) clamp_pos(b, e);
    }
}
#endif

static inline void flush_walk_tail(ShBattle *b, ShUnit *const *u, int32_t cnt, uint32_t grid_ver, double dt) {
    int32_t k = 0;
#if defined(__AVX2__)
    if (cnt >= 4 && !b->block_zone_dirty) {
        flush_walk_batch4(b, u, grid_ver, dt);
        k = 4;
    }
#else
    (void)grid_ver;
#endif
    for (; k < cnt && !b->end_req; k++) {
        ShUnit *e = u[k];
        update_enemy(b, e, dt);
        if (e->alive && e->moving) clamp_pos(b, e);
    }
}

static inline void battle_step_inner(ShBattle *b, ShTickWorkspace *ws) {
    b->stepping = true;
    const double dt = b->dt;

    if (b->hooks && !b->finished && !b->end_req) sh_sched_run(b->hooks, b, b->time);
    if (b->pending_spawns > 0 && !b->finished && !b->end_req) process_spawns(b);
    if (!b->finished && !b->end_req) {
        double gain = b->cfg.dp_per_sec * dt, dp_max = b->cfg.dp_max;
        for (int32_t i = 0; i < b->player_count; i++) {
            double next = b->players[i].dp + gain;
            b->players[i].dp = next < dp_max ? next : dp_max;
        }
    }
    if ((b->active_buff_units > 0 || b->active_regen_units > 0) && !b->finished && !b->end_req) tick_buffs(b, dt);
    if (b->block_zone_dirty) rebuild_block_zone(b);
    if (!b->finished && !b->end_req) note_attack_commit(b, ws, dt);
    if (b->enemy_count > 0 && !b->finished && !b->end_req) {
        int32_t n = b->enemy_count;
#if defined(__AVX512F__) && defined(__AVX512DQ__)
        const uint64_t BAD_WALK_FLAGS = SH_FLAG_STUN | SH_FLAG_NO_MOVE | SH_FLAG_UNBLOCKABLE |
                                        SH_FLAG_LEVITATE | SH_FLAG_FEAR | SH_FLAG_SLEEP | SH_FLAG_FLOAT;
        const uint64_t BAD_BLK_FLAGS = SH_FLAG_STUN | SH_FLAG_UNBLOCKABLE | SH_FLAG_LEVITATE |
                                       SH_FLAG_FEAR | SH_FLAG_SLEEP;
        const uint32_t gver = battle_grid_ro_inline(b)->version;
        if (b->clamp_grid_ver != gver) refresh_clamp_bounds(b);
        const uint32_t bgen = b->block_gen;
        const double now = b->time;
        const double cd_lim = dt + 1e-9;
        ShUnit *wbuf[8];
        int32_t wn = 0;
        for (int32_t i = 0; i < n && !b->end_req; i++) {
            ShUnit *e = &b->units[b->enemy_slots[i]];
            if (!e->alive || e->kind == SH_KIND_DEVICE) continue;
            /* Fast zero-side-effect blocked enemy countdown: skip without breaking SIMD walk batch! */
            if (e->blocked_by >= 0 && !e->hidden && !e->swing_active && e->atk_cd > cd_lim &&
                !e->dirty && e->has_stats && !(e->s.flags & BAD_BLK_FLAGS)) {
                e->moving = false;
                e->atk_cd = attack_countdown(e->atk_cd, dt);
                continue;
            }
            if (!b->block_zone_dirty && e->blocked_by < 0 && !e->hidden && e->fast_walk_ready &&
                !e->swing_active && e->atk_cd <= 0.0 && e->last_block_gen == bgen && e->plan_grid_ver == gver &&
                (e->move_hold_until <= 0.0 || now >= e->move_hold_until - 1e-9) &&
                !e->dirty && e->has_stats && !(e->s.flags & BAD_WALK_FLAGS) && e->s.move_speed > 0.0) {
                wbuf[wn++] = e;
                if (wn == 8) {
                    flush_walk_batch8(b, wbuf, gver, dt);
                    wn = 0;
                }
                continue;
            }
            if (wn > 0) { flush_walk_tail(b, wbuf, wn, gver, dt); wn = 0; if (b->end_req) break; }
            update_enemy(b, e, dt);
            if (e->alive && e->moving) clamp_pos(b, e);
        }
        if (wn > 0 && !b->end_req) flush_walk_tail(b, wbuf, wn, gver, dt);
#elif defined(__AVX2__)
        const uint64_t BAD_WALK_FLAGS = SH_FLAG_STUN | SH_FLAG_NO_MOVE | SH_FLAG_UNBLOCKABLE |
                                        SH_FLAG_LEVITATE | SH_FLAG_FEAR | SH_FLAG_SLEEP | SH_FLAG_FLOAT;
        const uint64_t BAD_BLK_FLAGS = SH_FLAG_STUN | SH_FLAG_UNBLOCKABLE | SH_FLAG_LEVITATE |
                                       SH_FLAG_FEAR | SH_FLAG_SLEEP;
        const uint32_t gver = battle_grid_ro_inline(b)->version;
        if (b->clamp_grid_ver != gver) refresh_clamp_bounds(b);
        const uint32_t bgen = b->block_gen;
        const double now = b->time;
        const double cd_lim = dt + 1e-9;
        ShUnit *wbuf[4];
        int32_t wn = 0;
        for (int32_t i = 0; i < n && !b->end_req; i++) {
            ShUnit *e = &b->units[b->enemy_slots[i]];
            if (!e->alive || e->kind == SH_KIND_DEVICE) continue;
            if (e->blocked_by >= 0 && !e->hidden && !e->swing_active && e->atk_cd > cd_lim &&
                !e->dirty && e->has_stats && !(e->s.flags & BAD_BLK_FLAGS)) {
                e->moving = false;
                e->atk_cd = attack_countdown(e->atk_cd, dt);
                continue;
            }
            if (!b->block_zone_dirty && e->blocked_by < 0 && !e->hidden && e->fast_walk_ready &&
                !e->swing_active && e->atk_cd <= 0.0 && e->last_block_gen == bgen && e->plan_grid_ver == gver &&
                (e->move_hold_until <= 0.0 || now >= e->move_hold_until - 1e-9) &&
                !e->dirty && e->has_stats && !(e->s.flags & BAD_WALK_FLAGS) && e->s.move_speed > 0.0) {
                wbuf[wn++] = e;
                if (wn == 4) {
                    flush_walk_batch4(b, wbuf, gver, dt);
                    wn = 0;
                }
                continue;
            }
            if (wn > 0) { flush_walk_tail(b, wbuf, wn, gver, dt); wn = 0; if (b->end_req) break; }
            update_enemy(b, e, dt);
            if (e->alive && e->moving) clamp_pos(b, e);
        }
        if (wn > 0 && !b->end_req) flush_walk_tail(b, wbuf, wn, gver, dt);
#else
        for (int32_t i = 0; i < n && !b->end_req; i++) {
            ShUnit *e = &b->units[b->enemy_slots[i]];
            if (!e->alive || e->kind == SH_KIND_DEVICE) continue;
            update_enemy(b, e, dt);
            if (e->alive && e->moving) clamp_pos(b, e);
        }
#endif
    }
    if (b->enemies_dirty) compact_enemies(b);
    /* Spatial enemy index is built lazily inside acquire_targets() only when an ally actually queries range tiles */
    if (!b->finished && !b->end_req) {
        const bool any_skill = (b->active_skill_allies > 0);
        for (int32_t i = 0; i < b->ally_count && !b->end_req; i++) {
            ShUnit *u = &b->units[b->ally_slots[i]];
            if (!u->alive || !u->deployed) continue;
            if (any_skill && u->has_skill) tick_skill(b, u, dt);
            if (u->alive && u->kind != SH_KIND_DEVICE) update_ally(b, ws, u, dt);
        }
    }
    if (b->projectile_count > 0 && !b->finished && !b->end_req) update_projectiles(b, ws, dt);
    if (b->down_op_count > 0 && !b->finished && !b->end_req) check_redeploys(b);
    if (b->terrains_enabled && !b->finished && !b->end_req) sh_terrains_tick(b, dt);
    if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_TICK) && !b->finished && !b->end_req) {
        ShHookCtx tctx;
        memset(&tctx, 0, sizeof(tctx));
        tctx.dt = dt;
        sh_hooks_emit(b->hooks, b, SH_HOOK_TICK, &tctx);
    }
    if (b->enemies_dirty) compact_enemies(b);
    if (!b->end_req && !b->finished) {
        b->tick_count++;
        b->time = (double)b->tick_count * dt;
        check_end(b);
    }

    b->stepping = false;
    if (b->end_req && !b->finished) {
        ShEndReason r = (ShEndReason)b->end_req;
        b->end_req = SH_END_NONE;
        finish_battle(b, r);
    }
}

void sh_battle_step(ShBattle *b) {
    if (!b || b->finished || b->stepping) return;
    if (!b->started && !b->end_req) sh_battle_start(b);
    battle_step_inner(b, &g_tick_ws);
}

int32_t sh_battle_advance(ShBattle *b, int32_t max_ticks) {
    if (!b || max_ticks <= 0 || b->finished || b->stepping) return 0;
    if (!b->started && !b->end_req) sh_battle_start(b);
    ShTickWorkspace *ws = &g_tick_ws;
    int32_t ran = 0;
    while (ran < max_ticks && !b->finished) { battle_step_inner(b, ws); ran++; }
    return ran;
}

ShBattleResult sh_battle_run_to_end(ShBattle *b, double max_seconds) {
    if (!b) return sh_battle_result(NULL);
    if (max_seconds <= 0.0) max_seconds = SH_MAX_BATTLE_TIME;
    double limit = b->time + max_seconds;
    if (!b->finished && !b->stepping && !b->started && !b->end_req) sh_battle_start(b);
    ShTickWorkspace *ws = &g_tick_ws;
    while (!b->finished && !b->stepping && b->time < limit) battle_step_inner(b, ws);
    return sh_battle_result(b);
}

ShBattleResult sh_battle_result(const ShBattle *b) {
    ShBattleResult res;
    memset(&res, 0, sizeof(res));
    if (!b) return res;
    res.time = b->time;
    res.tick_count = b->tick_count;
    res.reason = b->reason;
    res.killed = b->killed;
    res.total = b->total;
    res.leaked_count = b->leaked_count;
    res.unspawned_count = b->unspawned_count;
    res.state_hash = sh_state_hash(b);
    res.rng_state = b->rng.state;
    res.shared_boss_hp = b->shared_boss_hp;
    for (int32_t i = 0; i < b->ally_count; i++) {
        const ShUnit *u = &b->units[b->ally_slots[i]];
        res.total_ally_dmg += u->stat_dmg;
        res.total_ally_heal += u->stat_heal;
    }
    return res;
}
