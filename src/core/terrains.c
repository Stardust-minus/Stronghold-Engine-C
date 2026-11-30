/* src/core/terrains.c — Portal Teleport Pickup, 6 Stage Tile Terrains & Destructible Crates
 * (exact port of server/sim/ai.js portalPickup & server/sim/content/devices.js) */

#include "stronghold/sh_mechanics.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

extern void sh_battle_kill_unit(ShBattle *b, int32_t unit_slot, int32_t killer_slot);

/* =========================================================================
 * 1. Portal Teleport Pickup (ai.js portalPickup)
 * ========================================================================= */

static bool materialize_spawns_cow(ShBattle *b) {
    if (!b) return false;
    if (!b->shared_wave) return b->spawns != NULL;
    const ShWaveTemplate *wt = b->shared_wave;
    int32_t cap = wt->count > 8 ? wt->count : 8;
    if (cap > SH_MAX_SPAWNS) cap = SH_MAX_SPAWNS;
    ShSpawnEntry *ns = (ShSpawnEntry *)malloc((size_t)cap * sizeof(ShSpawnEntry));
    int32_t *no = (int32_t *)malloc((size_t)cap * sizeof(int32_t));
    double *nt = (double *)malloc((size_t)cap * sizeof(double));
    if (!ns || !no || !nt) {
        free(ns); free(no); free(nt);
        return false;
    }
    if (wt->count > 0) {
        memcpy(ns, wt->entries, (size_t)wt->count * sizeof(ShSpawnEntry));
        memcpy(no, wt->order, (size_t)wt->count * sizeof(int32_t));
        memcpy(nt, wt->times, (size_t)wt->count * sizeof(double));
        for (int32_t i = 0; i < b->spawn_cursor && i < wt->count; i++) {
            ns[wt->order[i]].spawned = true;
        }
    }
    b->spawns = ns;
    b->spawn_order = no;
    b->spawn_times = nt;
    b->spawn_cap = cap;
    b->spawn_count = wt->count;
    b->shared_wave = NULL;
    b->spawns_sorted = true;
    return true;
}

static bool clone_spawn_if_shared(ShBattle *b, ShUnit *e, ShRoute *rt) {
    int32_t sidx = rt->spawn_idx;
    if (sidx < 0 || sidx >= b->spawn_count) return false;

    bool shared = false;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        ShUnit *o = &b->units[b->enemy_slots[i]];
        if (o == e || !o->alive || o->route_idx < 0) continue;
        if (b->routes[o->route_idx].spawn_idx == sidx) {
            shared = true;
            break;
        }
    }
    if (!shared) return true;
    if (b->spawn_count >= SH_MAX_SPAWNS) return false;

    if (b->spawn_count >= b->spawn_cap) {
        int32_t ncap = b->spawn_cap ? b->spawn_cap * 2 : 8;
        if (ncap > SH_MAX_SPAWNS) ncap = SH_MAX_SPAWNS;
        ShSpawnEntry *ns = (ShSpawnEntry *)realloc(b->spawns, (size_t)ncap * sizeof(ShSpawnEntry));
        int32_t *no = (int32_t *)realloc(b->spawn_order, (size_t)ncap * sizeof(int32_t));
        double *nt = (double *)realloc(b->spawn_times, (size_t)ncap * sizeof(double));
        if (!ns || !no || !nt) return false;
        b->spawns = ns;
        b->spawn_order = no;
        b->spawn_times = nt;
        b->spawn_cap = ncap;
    }

    int32_t nidx = b->spawn_count++;
    b->spawns[nidx] = b->spawns[sidx];
    b->spawns[nidx].spawned = true;
    b->spawns[nidx].precounted = false;
    rt->spawn_idx = (int16_t)nidx;
    e->spawn_idx = (int16_t)nidx;
    return true;
}

bool sh_portal_pickup(ShBattle *b, ShUnit *e) {
    if (!b || !e || !e->alive || e->side != SH_SIDE_ENEMY || e->route_idx < 0 || !b->routes) {
        return false;
    }
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g) return false;

    int32_t r = sh_js_round_i32(e->y);
    int32_t c = sh_js_round_i32(e->x);
    if (!sh_grid_in_bounds(r, c) || g->tiles[r * SH_COLS + c].special != SH_SPECIAL_TELIN) {
        return false;
    }

    /* Scan field rect in row-major order: exact match to Grid.specialTiles + Array.reduce */
    const ShRect *R = &g->rect;
    bool has_out = false;
    int32_t out_r = 0, out_c = 0;
    double best_out_d = -1.0;

    bool has_end = false;
    int32_t end_r = 0, end_c = 0;
    double best_end_d = INFINITY;

    for (int32_t tr = R->r0; tr <= R->r1; tr++) {
        for (int32_t tc = R->c0; tc <= R->c1; tc++) {
            uint8_t sp = g->tiles[tr * SH_COLS + tc].special;
            if (sp == SH_SPECIAL_TELOUT) {
                double d = sh_hypot((double)(tr - r), (double)(tc - c));
                if (!has_out || d > best_out_d) {
                    has_out = true;
                    best_out_d = d;
                    out_r = tr;
                    out_c = tc;
                }
            } else if (sp == SH_SPECIAL_END) {
                double d = sh_hypot((double)(tr - r), (double)(tc - c));
                if (!has_end || d < best_end_d) {
                    has_end = true;
                    best_end_d = d;
                    end_r = tr;
                    end_c = tc;
                }
            }
        }
    }
    if (!has_out) return false;

    if (!materialize_spawns_cow(b)) return false;
    ShRoute *rt = &b->routes[e->route_idx];
    if (!clone_spawn_if_shared(b, e, rt)) return false;
    ShRouteSpec *rs = &b->spawns[rt->spawn_idx].route;

    /* Idempotency: only pick up on route end (or final move leg) if not already spliced */
    if (rt->leg_idx < rt->leg_count) {
        if (rt->leg_idx + 1 < rt->leg_count && rs->legs[rt->leg_idx + 1].type == SH_LEG_DISAPPEAR) {
            return false;
        }
        if (rs->legs[rt->leg_idx].type != SH_LEG_MOVE) {
            return false;
        }
        if (rt->leg_idx != rt->leg_count - 1) {
            return false;
        }
    }

    int32_t old_count = rt->leg_count;
    int32_t add_n = has_end ? 4 : 3;
    if (old_count + add_n > SH_MAX_ROUTE_LEGS) return false;

    int32_t insert_at = (rt->leg_idx < old_count) ? (rt->leg_idx + 1) : old_count;
    if (insert_at < old_count) {
        memmove(&rs->legs[insert_at + 3], &rs->legs[insert_at],
                (size_t)(old_count - insert_at) * sizeof(ShRouteLeg));
    }

    memset(&rs->legs[insert_at], 0, 3u * sizeof(ShRouteLeg));
    rs->legs[insert_at + 0].type = SH_LEG_DISAPPEAR;
    rs->legs[insert_at + 1].type = SH_LEG_WAIT;
    rs->legs[insert_at + 1].wait_time = SH_PORTAL_WAIT;
    rs->legs[insert_at + 2].type = SH_LEG_APPEAR;
    rs->legs[insert_at + 2].r = (int16_t)out_r;
    rs->legs[insert_at + 2].c = (int16_t)out_c;

    int32_t new_count = old_count + 3;
    if (has_end) {
        memset(&rs->legs[new_count], 0, sizeof(ShRouteLeg));
        rs->legs[new_count].type = SH_LEG_MOVE;
        rs->legs[new_count].r = (int16_t)end_r;
        rs->legs[new_count].c = (int16_t)end_c;
        new_count++;
    }

    rs->leg_count = new_count;
    rt->leg_count = (int16_t)new_count;
    rt->plan_valid = false;
    rt->tail_version = 0u;
    e->fast_walk_ready = false;
    e->rem_dist_valid = false;

    if (rt->leg_idx >= old_count) {
        rt->finished = false;
        rt->cur_leg_type = rs->legs[rt->leg_idx].type;
    }
    return true;
}

void sh_portal_tick(ShBattle *b, double dt) {
    if (!b || b->finished || b->enemy_count <= 0 || !b->routes) return;

    for (int32_t i = 0; i < b->enemy_count; i++) {
        ShUnit *e = &b->units[b->enemy_slots[i]];
        if (!e->alive || e->route_idx < 0) continue;
        ShRoute *rt = &b->routes[e->route_idx];

        if (!e->hidden) {
            if (rt->leg_idx >= rt->leg_count - 1) {
                sh_portal_pickup(b, e);
            }
            continue;
        }

        /* Advance hidden enemy's WAIT / APPEAR legs (battle.c update_enemy returns early when hidden) */
        const ShRouteSpec *rs = b->shared_wave
            ? ((rt->spawn_idx >= 0 && rt->spawn_idx < b->shared_wave->count) ? &b->shared_wave->entries[rt->spawn_idx].route : NULL)
            : ((b->spawns && rt->spawn_idx >= 0 && rt->spawn_idx < b->spawn_count) ? &b->spawns[rt->spawn_idx].route : NULL);
        if (!rs || rt->leg_idx >= rt->leg_count) continue;

        double budget = dt;
        for (int32_t guard = 0; guard < 8 && e->alive && rt->leg_idx < rt->leg_count; guard++) {
            const ShRouteLeg *leg = &rs->legs[rt->leg_idx];
            rt->cur_leg_type = leg->type;
            if (leg->type == SH_LEG_WAIT) {
                if (rt->wait_left <= 0.0) rt->wait_left = leg->wait_time;
                double use = budget < rt->wait_left ? budget : rt->wait_left;
                rt->wait_left -= use;
                budget -= use;
                e->moving = false;
                if (rt->wait_left <= 1e-9) {
                    rt->wait_left = 0.0;
                    rt->leg_idx++;
                    rt->plan_valid = false;
                    if (rt->leg_idx < rt->leg_count) rt->cur_leg_type = rs->legs[rt->leg_idx].type;
                    continue;
                }
                break;
            }
            if (leg->type == SH_LEG_APPEAR) {
                e->x = (double)leg->c;
                e->y = (double)leg->r;
                e->tile_r = leg->r;
                e->tile_c = leg->c;
                e->hidden = false;
                e->unbalance_until = -INFINITY;
                e->move_hold_until = (e->pause_until > 0.0) ? e->pause_until : 0.0;
                e->fast_walk_ready = false;
                e->rem_dist_valid = false;
                e->last_block_gen = 0u;
                b->enemy_index_dirty = true;
                b->ws_gen++;
                rt->leg_idx++;
                rt->plan_valid = false;
                if (rt->leg_idx < rt->leg_count) rt->cur_leg_type = rs->legs[rt->leg_idx].type;
                break;
            }
            break;
        }
    }
}

/* =========================================================================
 * 2. Official Stage Tile Terrains (content/devices.js)
 * ========================================================================= */

#define SH_TERRAIN_CACHE_SLOTS 8

typedef struct ShTerrainCacheEntry {
    const ShBattle *battle;
    uint32_t seed;
    uint64_t lru;
    ShTerrainState state;
} ShTerrainCacheEntry;

static _Thread_local ShTerrainCacheEntry g_terrain_cache[SH_TERRAIN_CACHE_SLOTS];
static _Thread_local uint64_t g_terrain_lru_seq = 0;

static uint32_t g_k_mire = 0;
static uint32_t g_k_smog = 0;
static uint32_t g_k_deepsea = 0;
static uint32_t g_k_infection = 0;
static uint32_t g_k_speedup = 0;
static uint32_t g_k_duel_grass = 0;
static bool g_keys_init = false;

static void ensure_terrain_keys(void) {
    if (g_keys_init) return;
    g_k_mire       = sh_key_hash("terrain:mire");
    g_k_smog       = sh_key_hash("terrain:smog");
    g_k_deepsea    = sh_key_hash("terrain:deepsea");
    g_k_infection  = sh_key_hash("terrain:infection");
    g_k_speedup    = sh_key_hash("terrain:speedup");
    g_k_duel_grass = sh_key_hash("terrain:duelGrass");
    g_keys_init = true;
}

static uint32_t terrain_buff_key(uint8_t code) {
    switch (code) {
        case SH_TERRAIN_MIRE:       return g_k_mire;
        case SH_TERRAIN_SMOG:       return g_k_smog;
        case SH_TERRAIN_DEEPSEA:    return g_k_deepsea;
        case SH_TERRAIN_INFECTION:  return g_k_infection;
        case SH_TERRAIN_SPEEDUP:    return g_k_speedup;
        case SH_TERRAIN_DUEL_GRASS: return g_k_duel_grass;
        default:                    return 0u;
    }
}

void sh_terrain_config_default(ShTerrainConfig *cfg) {
    if (!cfg) return;
    /* Exact Research 05 / content/devices.js official defaults */
    cfg->mire_interval = 1.0;
    cfg->mire_aspd_per_stack = -5.0;       /* aspdOf(-0.05) = -5 ASPD per stack */
    cfg->mire_move_mul_per_stack = -0.05;  /* -5% move speed per stack */
    cfg->mire_max_stacks = 10;
    cfg->mire_heavy_weight = 3.0;          /* weight >= 3 gains 2 layers/trigger */

    cfg->deepsea_damage = 40.0;            /* 40 true dmg/s */
    cfg->deepsea_aspd = -60.0;             /* aspdOf(-0.6) = -60 ASPD */
    cfg->deepsea_move_mul = 0.6;           /* 0.6x move speed */

    cfg->infection_damage = 70.0;          /* 70 true dmg/s */
    cfg->infection_atk = 0.2;              /* +20% ATK */
    cfg->infection_aspd = 20.0;            /* +20 ASPD */
    cfg->infection_duration = 300.0;       /* 300s from last contact */

    cfg->speedup_aspd = 25.0;              /* +25 ASPD for ground allies */
    cfg->speedup_move_mul = 1.5;           /* 1.5x move speed for ground enemies */

    cfg->duel_grass_restore_sec = 0.0;     /* Immediate stealth restore on release */
}

void sh_terrain_state_init(ShTerrainState *ts, const ShTerrainConfig *cfg) {
    if (!ts) return;
    memset(ts, 0, sizeof(*ts));
    if (cfg) ts->cfg = *cfg;
    else sh_terrain_config_default(&ts->cfg);
    ts->last_time = -1.0;
}

static uint8_t terrain_for_unit(const ShBattle *b, const ShGrid *g, ShUnit *u) {
    if (u->hidden || sh_unit_is_flying_fast(b, u)) return SH_TERRAIN_NONE;
    int32_t r, c;
    if (u->side == SH_SIDE_ALLY) {
        r = u->tile_r;
        c = u->tile_c;
    } else {
        r = sh_js_round_i32(u->y);
        c = sh_js_round_i32(u->x);
    }
    if (!sh_grid_in_bounds(r, c)) return SH_TERRAIN_NONE;
    uint8_t code = g->tiles[r * SH_COLS + c].terrain;
    if (code == SH_TERRAIN_SMOG && u->side != SH_SIDE_ALLY) code = SH_TERRAIN_NONE;
    if (code == SH_TERRAIN_DEEPSEA && u->side == SH_SIDE_ALLY) code = SH_TERRAIN_NONE;
    return code;
}

static void remove_terrain_buff(ShBattle *b, ShUnit *u, uint32_t key_hash) {
    if (!key_hash) return;
    int32_t idx = sh_unit_find_buff(b, u, key_hash);
    if (idx >= 0) sh_unit_remove_buff_idx(b, u, idx);
}

static void grant_speedup(ShBattle *b, const ShTerrainConfig *cfg, ShUnit *u) {
    if (sh_unit_find_buff(b, u, g_k_speedup) >= 0) return;
    ShBuff bf;
    memset(&bf, 0, sizeof(bf));
    bf.key_hash = g_k_speedup;
    bf.source_uid = -1;
    bf.duration = INFINITY;
    bf.stacks = 1;
    bf.max_stacks = 1;
    bf.refresh = SH_REFRESH_KEEP;
    if (u->side == SH_SIDE_ENEMY) {
        bf.mul_mask |= (1u << SH_MUL_MOVE);
        bf.mul_vals[SH_MUL_MOVE] = cfg->speedup_move_mul;
        sh_unit_add_buff(b, u, &bf);
    } else if (u->kind == SH_KIND_OP || u->kind == SH_KIND_TOKEN) {
        bf.add_mask |= (1u << SH_ADD_ASPD);
        bf.add_vals[SH_ADD_ASPD] = cfg->speedup_aspd;
        sh_unit_add_buff(b, u, &bf);
    }
}

static void enter_terrain(ShBattle *b, const ShTerrainConfig *cfg, ShUnit *u, ShUnitTerrainState *ut, uint8_t code) {
    if (ut->terrain == code) {
        if (code == SH_TERRAIN_SPEEDUP) grant_speedup(b, cfg, u);
        return;
    }

    /* Leaving a tile ends its effect except infection (timed) and speedup (permanent child) */
    if (ut->terrain != SH_TERRAIN_NONE &&
        ut->terrain != SH_TERRAIN_INFECTION &&
        ut->terrain != SH_TERRAIN_SPEEDUP) {
        remove_terrain_buff(b, u, terrain_buff_key(ut->terrain));
    }

    ut->terrain = code;
    ut->terrain_since = b->time;
    ut->mire_stacks = 0;
    ut->mire_triggers = 0;
    ut->deepsea_acc = 0.0;
    ut->was_blocked = false;
    ut->stealth_restore_left = 0.0;

    if (code == SH_TERRAIN_NONE) return;

    if (code == SH_TERRAIN_SMOG) {
        ShBuff bf;
        memset(&bf, 0, sizeof(bf));
        bf.key_hash = g_k_smog;
        bf.source_uid = -1;
        bf.duration = INFINITY;
        bf.stacks = 1;
        bf.max_stacks = 1;
        bf.refresh = SH_REFRESH_REPLACE;
        bf.flags = SH_FLAG_STEALTH;
        sh_unit_add_buff(b, u, &bf);
    } else if (code == SH_TERRAIN_DUEL_GRASS) {
        ShBuff bf;
        memset(&bf, 0, sizeof(bf));
        bf.key_hash = g_k_duel_grass;
        bf.source_uid = -1;
        bf.duration = INFINITY;
        bf.stacks = 1;
        bf.max_stacks = 1;
        bf.refresh = SH_REFRESH_REPLACE;
        bf.flags = SH_FLAG_STEALTH;
        bf.stealth_restore = cfg->duel_grass_restore_sec;
        sh_unit_add_buff(b, u, &bf);
    } else if (code == SH_TERRAIN_DEEPSEA) {
        ShBuff bf;
        memset(&bf, 0, sizeof(bf));
        bf.key_hash = g_k_deepsea;
        bf.source_uid = -1;
        bf.duration = INFINITY;
        bf.stacks = 1;
        bf.max_stacks = 1;
        bf.refresh = SH_REFRESH_REPLACE;
        bf.add_mask |= (1u << SH_ADD_ASPD);
        bf.add_vals[SH_ADD_ASPD] = cfg->deepsea_aspd;
        bf.mul_mask |= (1u << SH_MUL_MOVE);
        bf.mul_vals[SH_MUL_MOVE] = cfg->deepsea_move_mul;
        sh_unit_add_buff(b, u, &bf);
    } else if (code == SH_TERRAIN_SPEEDUP) {
        grant_speedup(b, cfg, u);
    }
}

static void tick_mire(ShBattle *b, const ShTerrainConfig *cfg, ShUnit *u, ShUnitTerrainState *ut) {
    double iv = cfg->mire_interval > 0.0 ? cfg->mire_interval : 1.0;
    int32_t due = 1 + (int32_t)floor((b->time - ut->terrain_since + 1e-9) / iv);
    if (due <= ut->mire_triggers) return;

    bool is_enemy = (u->side == SH_SIDE_ENEMY);
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    int32_t per = (is_enemy && us->mass_level >= cfg->mire_heavy_weight) ? 2 : 1;
    int32_t n = ut->mire_stacks + per * (due - ut->mire_triggers);
    if (n > cfg->mire_max_stacks) n = cfg->mire_max_stacks;
    ut->mire_triggers = due;
    if (n == ut->mire_stacks) return;
    ut->mire_stacks = n;

    ShBuff bf;
    memset(&bf, 0, sizeof(bf));
    bf.key_hash = g_k_mire;
    bf.source_uid = -1;
    bf.duration = INFINITY;
    bf.stacks = 1;
    bf.max_stacks = 1;
    bf.refresh = SH_REFRESH_REPLACE;
    bf.add_mask |= (1u << SH_ADD_ASPD);
    bf.add_vals[SH_ADD_ASPD] = cfg->mire_aspd_per_stack * (double)n;
    if (is_enemy) {
        double mm = 1.0 + cfg->mire_move_mul_per_stack * (double)n;
        if (mm < 0.0) mm = 0.0;
        bf.mul_mask |= (1u << SH_MUL_MOVE);
        bf.mul_vals[SH_MUL_MOVE] = mm;
    }
    sh_unit_add_buff(b, u, &bf);
}

static void touch_infection(ShBattle *b, const ShTerrainConfig *cfg, ShUnit *u, ShUnitTerrainState *ut) {
    int32_t idx = sh_unit_find_buff(b, u, g_k_infection);
    if (idx >= 0) {
        ShBuff *eb = &b->buff_pool[u->buff_ids[idx]];
        if (eb->time_left < cfg->infection_duration) eb->time_left = cfg->infection_duration;
        return;
    }
    ShBuff bf;
    memset(&bf, 0, sizeof(bf));
    bf.key_hash = g_k_infection;
    bf.source_uid = -1;
    bf.duration = cfg->infection_duration;
    bf.stacks = 1;
    bf.max_stacks = 1;
    bf.refresh = SH_REFRESH_REPLACE;
    bf.add_mask |= (1u << SH_ADD_ATK_PCT) | (1u << SH_ADD_ASPD);
    bf.add_vals[SH_ADD_ATK_PCT] = cfg->infection_atk;
    bf.add_vals[SH_ADD_ASPD] = cfg->infection_aspd;
    sh_unit_add_buff(b, u, &bf);
    ut->infection_acc = 0.0;
}

static void tick_unit_terrain(ShBattle *b, const ShGrid *g, ShTerrainState *ts, ShUnit *u, double dt) {
    if (!u || !u->alive || !u->deployed || u->kind == SH_KIND_DEVICE) return;
    if (u->slot < 0 || u->slot >= SH_MAX_UNITS) return;

    ShUnitTerrainState *ut = &ts->units[u->slot];
    if (ut->unit_id != u->id || ut->deploy_seq != u->deploy_seq) {
        memset(ut, 0, sizeof(*ut));
        ut->unit_id = u->id;
        ut->deploy_seq = u->deploy_seq;
    }

    uint8_t code = terrain_for_unit(b, g, u);
    enter_terrain(b, &ts->cfg, u, ut, code);

    if (ut->terrain == SH_TERRAIN_MIRE) {
        tick_mire(b, &ts->cfg, u, ut);
    } else if (ut->terrain == SH_TERRAIN_INFECTION) {
        touch_infection(b, &ts->cfg, u, ut);
    } else if (ut->terrain == SH_TERRAIN_DEEPSEA && dt > 0.0) {
        ut->deepsea_acc += dt;
        while (ut->deepsea_acc + 1e-9 >= 1.0 && u->alive) {
            ut->deepsea_acc -= 1.0;
            if (ts->cfg.deepsea_damage > 0.0) {
                sh_deal_damage(b, -1, u->slot, ts->cfg.deepsea_damage, SH_DMG_TRUE,
                               1.0, 0.0, 0.0, 0.0, 0.0, true);
            }
        }
    } else if (ut->terrain == SH_TERRAIN_DUEL_GRASS && u->side == SH_SIDE_ENEMY &&
               ts->cfg.duel_grass_restore_sec > 0.0) {
        int32_t bidx = sh_unit_find_buff(b, u, g_k_duel_grass);
        if (bidx >= 0) {
            ShBuff *bf = &b->buff_pool[u->buff_ids[bidx]];
            if (u->blocked_by >= 0) {
                ut->was_blocked = true;
                ut->stealth_restore_left = ts->cfg.duel_grass_restore_sec;
                if (bf->flags & SH_FLAG_STEALTH) {
                    bf->flags &= ~SH_FLAG_STEALTH;
                    u->dirty = true;
                }
            } else if (ut->was_blocked) {
                ut->stealth_restore_left -= dt;
                if (ut->stealth_restore_left <= 1e-9) {
                    ut->was_blocked = false;
                    ut->stealth_restore_left = 0.0;
                    if (!(bf->flags & SH_FLAG_STEALTH)) {
                        bf->flags |= SH_FLAG_STEALTH;
                        u->dirty = true;
                    }
                }
            }
        }
    }

    /* Active originium DoT persists even after walking off the tile while the buff lasts */
    if (u->alive && dt > 0.0 && sh_unit_find_buff(b, u, g_k_infection) >= 0) {
        ut->infection_acc += dt;
        while (ut->infection_acc + 1e-9 >= 1.0 && u->alive) {
            ut->infection_acc -= 1.0;
            if (ts->cfg.infection_damage > 0.0) {
                sh_deal_damage(b, -1, u->slot, ts->cfg.infection_damage, SH_DMG_TRUE,
                               1.0, 0.0, 0.0, 0.0, 0.0, true);
            }
        }
    }

    /* Enemy blocked by a destructible crate breaks it after clamp(interval, 0.1, 10.0) s */
    if (u->alive && u->side == SH_SIDE_ENEMY && dt > 0.0) {
        if (u->blocked_by >= 0 && u->blocked_by < b->unit_count) {
            ShUnit *bl = &b->units[u->blocked_by];
            if (bl->alive && bl->kind == SH_KIND_DEVICE &&
                sh_grid_in_bounds(bl->tile_r, bl->tile_c) &&
                (g->obstacle[bl->tile_r * SH_COLS + bl->tile_c] & SH_OB_CRATE)) {
                double delay = sh_unit_stats_fast(b, u)->interval;
                if (!isfinite(delay) || delay < 0.1) delay = 0.1;
                if (delay > 10.0) delay = 10.0;
                ut->crate_block_acc += dt;
                if (ut->crate_block_acc + 1e-9 >= delay) {
                    ut->crate_block_acc = 0.0;
                    sh_crate_damage_blocked(b, bl->slot, u->slot, bl->hp);
                }
            } else {
                ut->crate_block_acc = 0.0;
            }
        } else {
            ut->crate_block_acc = 0.0;
        }
    }
}

void sh_terrains_tick_ex(ShBattle *b, ShTerrainState *ts, double dt) {
    if (!b || !ts || b->finished) return;
    ensure_terrain_keys();
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g) return;

    if (b->time < ts->last_time - 1e-9) {
        memset(ts->units, 0, sizeof(ts->units));
    }
    ts->last_time = b->time;

    for (int32_t i = 0; i < b->ally_count; i++) {
        ShUnit *u = &b->units[b->ally_slots[i]];
        tick_unit_terrain(b, g, ts, u, dt);
    }
    for (int32_t i = 0; i < b->enemy_count; i++) {
        ShUnit *e = &b->units[b->enemy_slots[i]];
        tick_unit_terrain(b, g, ts, e, dt);
    }
}

void sh_terrains_tick(ShBattle *b, double dt) {
    if (!b || b->finished) return;

    int32_t slot = -1;
    int32_t victim = 0;
    uint64_t oldest = UINT64_MAX;
    for (int32_t i = 0; i < SH_TERRAIN_CACHE_SLOTS; i++) {
        if (g_terrain_cache[i].battle == b) {
            slot = i;
            break;
        }
        if (g_terrain_cache[i].lru < oldest) {
            oldest = g_terrain_cache[i].lru;
            victim = i;
        }
    }

    if (slot < 0) {
        slot = victim;
        g_terrain_cache[slot].battle = b;
        g_terrain_cache[slot].seed = b->cfg.seed;
        sh_terrain_state_init(&g_terrain_cache[slot].state, NULL);
    } else if (g_terrain_cache[slot].seed != b->cfg.seed ||
               (b->tick_count == 0 && b->time < g_terrain_cache[slot].state.last_time)) {
        g_terrain_cache[slot].seed = b->cfg.seed;
        sh_terrain_state_init(&g_terrain_cache[slot].state, NULL);
    }

    g_terrain_cache[slot].lru = ++g_terrain_lru_seq;
    sh_terrains_tick_ex(b, &g_terrain_cache[slot].state, dt);
}

/* =========================================================================
 * 3. Destructible Crate Obstacles
 * ========================================================================= */

int32_t sh_crate_spawn(ShBattle *b, int32_t player_idx, int32_t r, int32_t c, double hp) {
    if (!b || !sh_grid_in_bounds(r, c)) return -1;
    if (b->occ[r * SH_COLS + c] >= 0) return -1;
    ShGrid *g = sh_battle_grid_mut(b);
    if (!g) return -1;

    ShUnitBase ub;
    memset(&ub, 0, sizeof(ub));
    ub.max_hp = (hp > 0.0 && isfinite(hp)) ? hp : 100.0;
    ub.block_cnt = 100.0;
    ub.aspd = 100.0;
    ub.bat = 1.0;
    ub.sp_recovery = 0.0;

    ShAttackProfile prof;
    memset(&prof, 0, sizeof(prof));
    prof.no_attack = true;
    prof.dmg_type = SH_DMG_PHYS;
    prof.max_targets = 1;
    prof.multi_hit = 1;
    prof.dmg_mul = 1.0;
    prof.splash_mul = 1.0;
    prof.elem_id = -1;

    int32_t slot = sh_battle_add_ally(b, player_idx, SH_KIND_DEVICE, r, c, SH_DIR_RIGHT, true,
                                      &ub, &prof, NULL, NULL, 0);
    if (slot < 0) return -1;

    ShUnit *u = &b->units[slot];
    u->tile_r = (int16_t)r;
    u->tile_c = (int16_t)c;
    u->home_r = (int16_t)r;
    u->home_c = (int16_t)c;
    u->x = (double)c;
    u->y = (double)r;
    u->alive = true;
    u->deployed = true;
    u->removed = false;
    u->hidden = false;
    u->deployed_at = b->time;
    u->deploy_seq = ++b->deploy_seq;
    u->aggro_seq = u->deploy_seq;
    u->hp = ub.max_hp;
    sh_unit_stats(b, u);

    b->occ[r * SH_COLS + c] = (int16_t)slot;
    b->block_zone_dirty = true;
    b->block_gen++;

    sh_grid_set_obstacle(g, r, c, true, true);
    return slot;
}

bool sh_crate_damage_blocked(ShBattle *b, int32_t crate_slot, int32_t enemy_slot, double damage) {
    if (!b || crate_slot < 0 || crate_slot >= b->unit_count) return false;
    ShUnit *crate = &b->units[crate_slot];
    if (crate->kind != SH_KIND_DEVICE) return false;

    int32_t cr = crate->tile_r;
    int32_t cc = crate->tile_c;

    if (!crate->alive) {
        ShGrid *g = sh_battle_grid_mut(b);
        if (g) sh_grid_set_obstacle(g, cr, cc, false, true);
        return true;
    }

    double amt = damage;
    ShDmgType dtype = SH_DMG_TRUE;
    if (!(amt > 0.0) || !isfinite(amt)) {
        if (enemy_slot >= 0 && enemy_slot < b->unit_count) {
            ShUnit *e = &b->units[enemy_slot];
            double eatk = sh_unit_stats_fast(b, e)->atk;
            const ShAttackProfile *ep = sh_unit_profile_ro(b, e);
            if (eatk > 0.0 && ep && !ep->no_attack) {
                amt = eatk;
                dtype = (ShDmgType)ep->dmg_type;
            } else {
                /* Harmless walker breaks crate cleanly */
                amt = crate->hp;
                dtype = SH_DMG_TRUE;
            }
        } else {
            return false;
        }
    }

    sh_deal_damage(b, enemy_slot, crate_slot, amt, dtype, 1.0, 0.0, 0.0, 0.0, 0.0, true);

    if (!crate->alive || crate->hp <= 0.0) {
        if (crate->alive) {
            sh_battle_kill_unit(b, crate_slot, enemy_slot);
        }
        ShGrid *g = sh_battle_grid_mut(b);
        if (g) {
            sh_grid_set_obstacle(g, cr, cc, false, true);
        }
        return true;
    }
    return false;
}
