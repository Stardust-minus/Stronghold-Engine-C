/* src/core/battle.c — Cache-hot, deterministic C11 Battle simulation engine
 * Exact tick-phase ordering and mechanics matching Stronghold-Protocol (c6f76bcd4) */

#include "stronghold/sh_sim.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static inline double attack_countdown(double cd, double dt) {
    double left = cd - dt;
    return left > 1e-9 ? left : 0.0;
}

static void battle_unblock_enemy(ShBattle *b, ShUnit *e);
static void battle_release_all_blocked(ShBattle *b, ShUnit *u);
static double enemy_remaining_distance(ShBattle *b, ShUnit *e);

static bool ensure_unit_cap(ShBattle *b, int32_t needed) {
    if (needed <= b->unit_cap) return true;
    int32_t ncap = b->unit_cap ? b->unit_cap * 2 : 64;
    while (ncap < needed) ncap *= 2;
    if (ncap > SH_MAX_UNITS) ncap = SH_MAX_UNITS;
    if (needed > ncap) return false;
    ShUnit *nu = (ShUnit *)realloc(b->units, (size_t)ncap * sizeof(ShUnit));
    if (!nu) return false;
    b->units = nu;
    b->unit_cap = ncap;
    return true;
}

static bool ensure_spawn_cap(ShBattle *b, int32_t needed) {
    if (needed <= b->spawn_cap) return true;
    int32_t ncap = b->spawn_cap ? b->spawn_cap * 2 : 64;
    while (ncap < needed) ncap *= 2;
    if (ncap > SH_MAX_SPAWNS) ncap = SH_MAX_SPAWNS;
    if (needed > ncap) return false;
    ShSpawnEntry *ns = (ShSpawnEntry *)realloc(b->spawns, (size_t)ncap * sizeof(ShSpawnEntry));
    if (!ns) return false;
    b->spawns = ns;
    b->spawn_cap = ncap;
    return true;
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
    /* Initialize only active headers & small fixed tables — NEVER memset large pools */
    if (cfg) b->cfg = *cfg;
    else sh_battle_config_default(&b->cfg);
    sh_grid_init(&b->grid, b->cfg.rect);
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
    b->enemy_count = 0;
    b->enemies_dirty = false;
    b->dirty_tile_count = 0;
    b->query_stamp = 0;
    b->projectile_count = 0;
    b->spawns = NULL;
    b->spawn_cap = 0;
    b->spawn_count = 0;
    b->pending_spawns = 0;
    memset(&b->last_result, 0, sizeof(b->last_result));
    for (int32_t i = 0; i < SH_TILES; i++) b->occ[i] = -1;
    memset(b->tile_enemy_count, 0, sizeof(b->tile_enemy_count));
    memset(b->unit_seen_stamp, 0, sizeof(b->unit_seen_stamp));
}

void sh_battle_free_pools(ShBattle *b) {
    if (!b) return;
    sh_grid_free(&b->grid);
    free(b->units);
    free(b->buff_pool);
    free(b->spawns);
    b->units = NULL;
    b->buff_pool = NULL;
    b->spawns = NULL;
    b->unit_cap = b->buff_pool_cap = b->spawn_cap = 0;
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

    int32_t slot = b->unit_count++;
    ShUnit *u = &b->units[slot];
    sh_unit_init_defaults(u);
    u->id = ++b->next_unit_id;
    u->slot = slot;
    u->side = SH_SIDE_ALLY;
    u->kind = (uint8_t)kind;
    u->player_idx = player_idx;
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
    u->tile_r = fr;
    u->tile_c = fc;
    u->home_r = fr;
    u->home_c = fc;
    u->x = (double)fc;
    u->y = (double)fr;
    u->dir = (uint8_t)fdir;

    if (base) u->base = *base;
    if (profile) u->profile = *profile;
    if (skill) u->skill = *skill;
    if (rel_range_rc && rel_range_count > 0) {
        int32_t cnt = rel_range_count < SH_MAX_RANGE_CELLS ? rel_range_count : SH_MAX_RANGE_CELLS;
        memcpy(u->rel_range_rc, rel_range_rc, (size_t)(cnt * 2) * sizeof(int32_t));
        u->rel_range_count = cnt;
    }

    u->hp = u->base.max_hp;
    b->ally_slots[b->ally_count++] = slot;
    return slot;
}

int32_t sh_battle_add_spawn(ShBattle *b, const ShSpawnEntry *entry) {
    if (!b || !entry || !ensure_spawn_cap(b, b->spawn_count + 1)) return -1;
    int32_t idx = b->spawn_count++;
    b->spawns[idx] = *entry;
    b->spawns[idx].spawned = false;
    b->pending_spawns++;
    if (entry->precounted) b->total++;
    return idx;
}

static void deploy_unit(ShBattle *b, ShUnit *u, bool initial) {
    u->alive = true;
    u->deployed = true;
    u->removed = false;
    u->hidden = false;
    u->has_body = false;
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
    if (u->skill.enabled) {
        u->skill.sp = u->skill.init_sp;
        u->skill.active = false;
        u->skill.active_left = 0.0;
        if (initial) u->skill.op_ready_at = b->time + b->cfg.start_op_cooldown;
    }
    if (u->side == SH_SIDE_ALLY && sh_grid_in_bounds(u->tile_r, u->tile_c)) {
        b->occ[u->tile_r * SH_COLS + u->tile_c] = (int16_t)u->slot;
    }
    sh_unit_refresh_range(b, u);
}

static void battle_unblock_enemy(ShBattle *b, ShUnit *e) {
    if (!e || e->blocked_by < 0) return;
    ShUnit *bl = &b->units[e->blocked_by];
    for (int32_t i = 0; i < bl->blocking_count; i++) {
        if (bl->blocking[i] == e->slot) {
            for (int32_t j = i; j < bl->blocking_count - 1; j++) bl->blocking[j] = bl->blocking[j + 1];
            bl->blocking_count--;
            break;
        }
    }
    e->blocked_by = -1;
}

static void battle_release_all_blocked(ShBattle *b, ShUnit *u) {
    while (u->blocking_count > 0) {
        int32_t eslot = u->blocking[--u->blocking_count];
        if (eslot >= 0 && eslot < b->unit_count && b->units[eslot].blocked_by == u->slot) {
            b->units[eslot].blocked_by = -1;
        }
    }
}

void sh_battle_kill_unit(ShBattle *b, int32_t unit_slot, int32_t killer_slot) {
    if (!b || unit_slot < 0 || unit_slot >= b->unit_count) return;
    ShUnit *u = &b->units[unit_slot];
    if (!u->alive) return;

    u->alive = false;
    u->deployed = false;
    u->hp = 0.0;
    u->death_at = b->time;
    u->moving = false;
    u->swing_active = false;

    if (u->side == SH_SIDE_ENEMY) {
        battle_unblock_enemy(b, u);
        u->removed = true;
        b->enemies_dirty = true;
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
        if (u->kind == SH_KIND_OP) {
            u->has_body = true;
            u->body_r = u->down_at_home ? u->home_r : u->tile_r;
            u->body_c = u->down_at_home ? u->home_c : u->tile_c;
            const ShUnitStats *s = sh_unit_stats(b, u);
            double rt = u->base.respawn_time * u->persist_redeploy_mul * s->redeploy_mul;
            if (rt < 0.0) rt = 0.0;
            u->respawn_at = b->time + rt;
            int32_t w = 0;
            if (b->buff_pool) {
                for (int32_t i = 0; i < u->buff_count; i++) {
                    if (b->buff_pool[u->buff_ids[i]].persist) u->buff_ids[w++] = u->buff_ids[i];
                }
            }
            u->buff_count = w;
            u->dirty = true;
        } else {
            u->removed = true;
        }
    }
}

static void record_leak(ShBattle *b, ShUnit *e) {
    if (!e || !e->alive) return;
    battle_unblock_enemy(b, e);
    e->alive = false;
    e->deployed = false;
    e->removed = true;
    e->moving = false;
    b->enemies_dirty = true;
    if (!e->no_leak && !e->counted) {
        e->counted = true;
        b->leaked_count++;
        if (e->player_idx >= 0 && e->player_idx < b->player_count) {
            b->players[e->player_idx].leaked++;
            b->players[e->player_idx].leak_lpr += e->lpr;
        }
    }
}

void sh_battle_start(ShBattle *b) {
    if (!b || b->started) return;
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
}

static void process_spawns(ShBattle *b) {
    if (b->pending_spawns <= 0) return;
    for (int32_t i = 0; i < b->spawn_count; i++) {
        ShSpawnEntry *sp = &b->spawns[i];
        if (sp->spawned || sp->time > b->time + 1e-9) continue;
        sp->spawned = true;
        b->pending_spawns--;
        if (b->enemy_count >= SH_MAX_ENEMIES || !ensure_unit_cap(b, b->unit_count + 1)) continue;

        int32_t slot = b->unit_count++;
        ShUnit *e = &b->units[slot];
        sh_unit_init_defaults(e);
        e->id = ++b->next_unit_id;
        e->slot = slot;
        e->side = SH_SIDE_ENEMY;
        e->kind = SH_KIND_ENEMY;
        e->player_idx = sp->player_idx;
        e->def_id = sp->def_id;
        e->motion = sp->motion;
        e->is_boss = sp->is_boss;
        e->in_total = sp->precounted;
        e->block_weight = sp->block_weight > 0 ? sp->block_weight : 1;
        e->lpr = sp->lpr > 0 ? sp->lpr : 1;
        e->x = sp->x;
        e->y = sp->y;
        e->tile_r = sh_js_round_i32(sp->y);
        e->tile_c = sh_js_round_i32(sp->x);
        e->home_r = e->tile_r;
        e->home_c = e->tile_c;
        e->base = sp->base;
        e->profile = sp->profile;
        e->hit_area = sp->hit_area;
        e->route = sp->route;
        e->route.leg_idx = 0;
        e->route.plan_valid = false;
        e->route.finished = false;
        e->alive = true;
        e->deployed = true;
        e->deployed_at = b->time;
        e->deploy_seq = ++b->deploy_seq;
        e->aggro_seq = e->deploy_seq;
        e->spawn_seq = ++b->spawn_seq;

        const ShUnitStats *s = sh_unit_stats(b, e);
        e->hp = (e->is_boss && b->cfg.has_shared_boss) ? b->shared_boss_hp : s->max_hp;
        b->enemy_slots[b->enemy_count++] = slot;
    }
}

static void tick_buffs(ShBattle *b, double dt) {
    /* Fast path: iterate active allies and alive enemies only */
    for (int32_t pass = 0; pass < 2; pass++) {
        const int32_t *slots = pass == 0 ? b->ally_slots : b->enemy_slots;
        int32_t n = pass == 0 ? b->ally_count : b->enemy_count;
        for (int32_t i = 0; i < n; i++) {
            ShUnit *u = &b->units[slots[i]];
            if (!u->alive || !u->deployed) continue;

            if (u->buff_count > 0 && b->buff_pool) {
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

            const ShUnitStats *s = sh_unit_stats(b, u);
            if (s->hp_regen > 0.0 && u->hp < s->max_hp && !(s->flags & SH_FLAG_HEAL_FREE)) {
                double nh = u->hp + s->hp_regen * dt;
                u->hp = nh < s->max_hp ? nh : s->max_hp;
            }
        }
    }
}

static void compact_enemies(ShBattle *b) {
    int32_t w = 0;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t slot = b->enemy_slots[i];
        if (b->units[slot].alive) b->enemy_slots[w++] = slot;
    }
    b->enemy_count = w;
    b->enemies_dirty = false;
}

static void build_enemy_index(ShBattle *b) {
    for (int32_t i = 0; i < b->dirty_tile_count; i++) {
        b->tile_enemy_count[b->dirty_tiles[i]] = 0;
    }
    b->dirty_tile_count = 0;
    if (b->enemy_count <= 0) return;

    int32_t keys[32];
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t slot = b->enemy_slots[i];
        ShUnit *e = &b->units[slot];
        if (!e->alive || !e->deployed || e->hidden) {
            b->enemy_eb_multi[slot] = 0;
            continue;
        }
        int32_t kn = sh_collider_keys(e, keys, 32);
        b->enemy_eb_multi[slot] = (kn > 1) ? 1u : 0u;
        for (int32_t j = 0; j < kn; j++) {
            int32_t k = keys[j];
            if (k >= 0 && k < SH_TILES) {
                uint16_t cnt = b->tile_enemy_count[k];
                if (cnt == 0) b->dirty_tiles[b->dirty_tile_count++] = (uint16_t)k;
                if (cnt < SH_MAX_TILE_ENEMIES) {
                    b->tile_enemies[k][cnt] = (int16_t)slot;
                    b->tile_enemy_count[k] = (uint16_t)(cnt + 1);
                }
            }
        }
    }
}

static bool blocker_for(ShBattle *b, ShUnit *u, ShUnit *e, int32_t w, bool fly) {
    (void)e;
    if (!u->alive || !u->deployed || u->hidden) return false;
    const ShUnitStats *us = sh_unit_stats(b, u);
    if (us->flags & (SH_FLAG_NO_BLOCK | SH_FLAG_SLEEP | SH_FLAG_NO_NEW_BLOCK)) return false;
    if (fly && !(us->flags & SH_FLAG_BLOCK_FLY)) return false;
    if (!fly) {
        if (!u->ground || (us->flags & SH_FLAG_LIFTOFF)) return false;
        if (!sh_grid_in_bounds(u->tile_r, u->tile_c)) return false;
        if (b->grid.tiles[u->tile_r * SH_COLS + u->tile_c].pass != SH_PASS_ALL) return false;
    }
    int32_t cap = us->block_cnt;
    if (cap <= 0) return false;
    int32_t used = 0;
    for (int32_t i = 0; i < u->blocking_count; i++) used += b->units[u->blocking[i]].block_weight;
    return used + w <= cap;
}

static bool check_block(ShBattle *b, ShUnit *e) {
    if (e->blocked_by >= 0 || e->hidden || !e->alive) return e->blocked_by >= 0;
    const ShUnitStats *es = sh_unit_stats(b, e);
    if (es->flags & (SH_FLAG_UNBLOCKABLE | SH_FLAG_LEVITATE | SH_FLAG_FEAR | SH_FLAG_SLEEP)) return false;

    double ex = e->x, ey = e->y;
    int32_t r0 = sh_js_round_i32(ey), c0 = sh_js_round_i32(ex);
    int32_t w = e->block_weight;
    bool fly = sh_unit_is_flying(b, e);
    int32_t best_slot = -1;
    double bd = INFINITY;

    if (!fly) {
        static const int32_t OFF[5][2] = { { -1, 0 }, { 0, -1 }, { 0, 0 }, { 0, 1 }, { 1, 0 } };
        for (int32_t i = 0; i < 5; i++) {
            int32_t r = r0 + OFF[i][0], c = c0 + OFF[i][1];
            if (r < 0 || r >= SH_ROWS || c < 0 || c >= SH_COLS) continue;
            int32_t oslot = b->occ[r * SH_COLS + c];
            if (oslot < 0) continue;
            ShUnit *o = &b->units[oslot];
            double dx = ex - (double)c, dy = ey - (double)r;
            double d2 = dx * dx + dy * dy;
            double r2 = (o->kind == SH_KIND_DEVICE) ? SH_BLOCK_RADIUS_SQ_DEVICE : SH_BLOCK_RADIUS_SQ_GROUND;
            if (d2 < r2 && d2 < bd && blocker_for(b, o, e, w, false)) {
                best_slot = oslot;
                bd = d2;
            }
        }
    } else {
        for (int32_t r = r0 - 1; r <= r0 + 1; r++) {
            if (r < 0 || r >= SH_ROWS) continue;
            for (int32_t c = c0 - 1; c <= c0 + 1; c++) {
                if (c < 0 || c >= SH_COLS) continue;
                int32_t oslot = b->occ[r * SH_COLS + c];
                if (oslot < 0) continue;
                ShUnit *o = &b->units[oslot];
                if (!blocker_for(b, o, e, w, true)) continue;
                double dx = ex - (double)c, dy = ey - (double)r;
                double d2 = dx * dx + dy * dy;
                double k = 1.0 + sh_unit_stats(b, o)->block_radius_scale;
                double r2 = (o->kind == SH_KIND_DEVICE) ? SH_BLOCK_RADIUS_SQ_DEVICE : (SH_BLOCK_RADIUS_SQ_FLY * k * k);
                if (d2 < r2 && d2 < bd) {
                    best_slot = oslot;
                    bd = d2;
                }
            }
        }
    }

    if (best_slot < 0) return false;
    ShUnit *u = &b->units[best_slot];
    if (u->blocking_count >= SH_MAX_BLOCKING) return false;
    e->blocked_by = best_slot;
    u->blocking[u->blocking_count++] = e->slot;
    e->moving = false;
    return true;
}

static void enforce_block_capacity(ShBattle *b, ShUnit *u) {
    int32_t cap = (u->alive && u->deployed) ? sh_unit_stats(b, u)->block_cnt : 0;
    int32_t used = 0;
    for (int32_t i = 0; i < u->blocking_count; i++) used += b->units[u->blocking[i]].block_weight;
    while (used > cap && u->blocking_count > 0) {
        int32_t eslot = u->blocking[--u->blocking_count];
        ShUnit *e = &b->units[eslot];
        if (e->blocked_by == u->slot) e->blocked_by = -1;
        used -= e->block_weight;
    }
}

static void clamp_pos(ShBattle *b, ShUnit *e) {
    const ShRect *R = &b->grid.rect;
    double x0 = (double)R->c0 - 0.5 + SH_FIELD_EDGE_INSET;
    double x1 = (double)R->c1 + 0.5 - SH_FIELD_EDGE_INSET;
    double y0 = (double)R->r0 - 0.5 + SH_FIELD_EDGE_INSET;
    double y1 = (double)R->r1 + 0.5 - SH_FIELD_EDGE_INSET;
    if (e->x < x0) e->x = x0;
    if (e->x > x1) e->x = x1;
    if (e->y < y0) e->y = y0;
    if (e->y > y1) e->y = y1;
    e->tile_r = (int32_t)sh_round_half_even(e->y);
    e->tile_c = (int32_t)sh_round_half_even(e->x);
}

static void plan_walk_leg(ShBattle *b, ShUnit *e, const ShRouteLeg *leg) {
    ShRoute *rt = &e->route;
    int32_t sr = sh_js_round_i32(e->y), sc = sh_js_round_i32(e->x);
    int32_t er = leg->r, ec = leg->c;
    int32_t dest = er * SH_COLS + ec;

    rt->plan_version = b->grid.version;
    rt->plan_dest = dest;
    rt->plan_valid = true;
    rt->pt_count = 0;
    rt->pt_idx = 0;

    int32_t wp[SH_MAX_ROUTE_PTS * 2];
    int32_t wn = sh_grid_waypoints(&b->grid, sr, sc, er, ec, rt->allow_diagonal, false, wp, SH_MAX_ROUTE_PTS);
    if (wn <= 0) wn = sh_grid_waypoints(&b->grid, sr, sc, er, ec, rt->allow_diagonal, true, wp, SH_MAX_ROUTE_PTS);
    if (wn <= 0) {
        rt->pts_x[0] = (double)ec + leg->reach_offset_x;
        rt->pts_y[0] = (double)er + leg->reach_offset_y;
        rt->pts_suffix[0] = 0.0;
        rt->pt_count = 1;
        return;
    }

    int32_t start_i = 0;
    if (wn >= 2 && sh_grid_straight_clear(&b->grid, e->x, e->y, wp[2], wp[3])) start_i = 1;
    for (int32_t i = start_i; i < wn && rt->pt_count < SH_MAX_ROUTE_PTS; i++) {
        double px = (double)wp[i * 2 + 1];
        double py = (double)wp[i * 2];
        if (i == wn - 1) { px += leg->reach_offset_x; py += leg->reach_offset_y; }
        rt->pts_x[rt->pt_count] = px;
        rt->pts_y[rt->pt_count] = py;
        rt->pt_count++;
    }
    /* Precompute exact polyline suffix lengths (matching server/sim/ai.js planLeg) */
    if (rt->pt_count > 0) {
        rt->pts_suffix[rt->pt_count - 1] = 0.0;
        for (int32_t i = rt->pt_count - 2; i >= 0; i--) {
            rt->pts_suffix[i] = rt->pts_suffix[i + 1] + sh_hypot(rt->pts_x[i + 1] - rt->pts_x[i], rt->pts_y[i + 1] - rt->pts_y[i]);
        }
    }
}

static double route_tail_length(ShBattle *b, ShUnit *e, int32_t idx) {
    ShRoute *rt = &e->route;
    if (idx >= rt->leg_count) return 0.0;
    if (rt->tail_version != b->grid.version) {
        rt->leg_tail[rt->leg_count] = 0.0;
        int32_t pr = e->home_r, pc = e->home_c;
        int32_t start_r[SH_MAX_ROUTE_LEGS], start_c[SH_MAX_ROUTE_LEGS];
        for (int32_t i = 0; i < rt->leg_count; i++) {
            start_r[i] = pr; start_c[i] = pc;
            if (rt->legs[i].type == SH_LEG_MOVE || rt->legs[i].type == SH_LEG_APPEAR) {
                pr = rt->legs[i].r; pc = rt->legs[i].c;
            }
        }
        for (int32_t i = rt->leg_count - 1; i >= 0; i--) {
            const ShRouteLeg *L = &rt->legs[i];
            double len = 0.0;
            if (L->type == SH_LEG_MOVE) {
                len = sh_hypot((double)(L->r - start_r[i]), (double)(L->c - start_c[i]));
                if (e->motion != SH_MOTION_FLY && sh_grid_in_bounds(start_r[i], start_c[i]) && sh_grid_in_bounds(L->r, L->c)) {
                    ShFlowField *f = sh_grid_flow_field(&b->grid, L->r, L->c, rt->allow_diagonal, false);
                    double fl = sh_grid_field_length(f, start_r[i] * SH_COLS + start_c[i]);
                    if (isfinite(fl)) len = fl;
                }
            }
            rt->leg_tail[i] = rt->leg_tail[i + 1] + len;
        }
        rt->tail_version = b->grid.version;
    }
    return rt->leg_tail[idx];
}

static double enemy_remaining_distance(ShBattle *b, ShUnit *e) {
    ShRoute *rt = &e->route;
    if (rt->finished || rt->leg_idx >= rt->leg_count) return 0.0;
    double d = route_tail_length(b, e, rt->leg_idx + 1);
    const ShRouteLeg *leg = &rt->legs[rt->leg_idx];
    if (leg->type == SH_LEG_MOVE && rt->plan_valid && rt->pt_idx < rt->pt_count) {
        d += sh_hypot(rt->pts_x[rt->pt_idx] - e->x, rt->pts_y[rt->pt_idx] - e->y) + rt->pts_suffix[rt->pt_idx];
    } else if (leg->type == SH_LEG_MOVE) {
        d += sh_hypot((double)leg->c + leg->reach_offset_x - e->x, (double)leg->r + leg->reach_offset_y - e->y);
    }
    return d;
}

static void advance_route(ShBattle *b, ShUnit *e, double dt) {
    ShRoute *rt = &e->route;
    const ShUnitStats *es = sh_unit_stats(b, e);
    if (rt->finished || rt->leg_idx >= rt->leg_count) { record_leak(b, e); return; }
    if (es->flags & SH_FLAG_NO_MOVE) return;

    double step_left = es->move_speed * SH_MOVE_SCALE * dt;
    if (step_left <= 0.0) return;

    for (int32_t guard = 0; guard < 16 && e->alive && rt->leg_idx < rt->leg_count; guard++) {
        const ShRouteLeg *leg = &rt->legs[rt->leg_idx];
        if (leg->type == SH_LEG_WAIT) {
            if (rt->wait_left <= 0.0) rt->wait_left = leg->wait_time;
            rt->wait_left -= dt;
            if (rt->wait_left <= 1e-9) { rt->wait_left = 0.0; rt->leg_idx++; rt->plan_valid = false; }
            return;
        }
        if (leg->type == SH_LEG_DISAPPEAR) {
            e->hidden = true;
            battle_unblock_enemy(b, e);
            rt->leg_idx++; rt->plan_valid = false;
            continue;
        }
        if (leg->type == SH_LEG_APPEAR) {
            e->hidden = false;
            e->x = (double)leg->c; e->y = (double)leg->r;
            rt->leg_idx++; rt->plan_valid = false;
            continue;
        }

        if (e->motion == SH_MOTION_FLY) {
            double tx = (double)leg->c + leg->reach_offset_x;
            double ty = (double)leg->r + leg->reach_offset_y;
            double dx = tx - e->x, dy = ty - e->y;
            double d = sh_hypot(dx, dy);
            if (d <= step_left + 1e-9) {
                e->x = tx; e->y = ty;
                e->moving = true;
                step_left -= d;
                rt->leg_idx++; rt->plan_valid = false;
                if (check_block(b, e)) return;
                if (step_left <= 1e-9) break;
            } else {
                e->x += (dx / d) * step_left;
                e->y += (dy / d) * step_left;
                e->moving = true;
                if (check_block(b, e)) return;
                break;
            }
        } else {
            int32_t dest = leg->r * SH_COLS + leg->c;
            if (!rt->plan_valid || rt->plan_version != b->grid.version || rt->plan_dest != dest) {
                plan_walk_leg(b, e, leg);
            }
            while (rt->pt_idx < rt->pt_count && step_left > 1e-9) {
                double tx = rt->pts_x[rt->pt_idx], ty = rt->pts_y[rt->pt_idx];
                double dx = tx - e->x, dy = ty - e->y;
                double d = sh_hypot(dx, dy);
                if (d <= step_left + 1e-9) {
                    e->x = tx; e->y = ty;
                    e->moving = true;
                    step_left -= d;
                    rt->pt_idx++;
                } else {
                    e->x += (dx / d) * step_left;
                    e->y += (dy / d) * step_left;
                    e->moving = true;
                    step_left = 0.0;
                }
                if (check_block(b, e)) return;
            }
            if (rt->pt_idx >= rt->pt_count) { rt->leg_idx++; rt->plan_valid = false; }
            if (step_left <= 1e-9) break;
        }
    }

    if (e->alive && rt->leg_idx >= rt->leg_count) {
        rt->finished = true;
        record_leak(b, e);
    }
}

static bool can_target_enemy(const ShBattle *b, ShUnit *attacker, ShUnit *e, const ShAttackProfile *prof) {
    if (!e->alive || e->hidden || !e->deployed) return false;
    const ShUnitStats *es = sh_unit_stats(b, e);
    if (es->flags & SH_FLAG_UNTARGETABLE) return false;
    if ((es->flags & SH_FLAG_SLEEP) && !prof->hit_sleep) return false;
    if ((es->flags & SH_FLAG_STEALTH) && !(es->flags & SH_FLAG_REVEAL) && e->blocked_by < 0) return false;
    bool fly = sh_unit_is_flying(b, e);
    if (fly && !prof->can_hit_fly) return false;
    if (prof->ground_only && fly) return false;
    (void)attacker;
    return true;
}

static bool can_target_ally(const ShBattle *b, ShUnit *e, ShUnit *a, bool ranged) {
    if (!a->alive || !a->deployed || a->hidden || a->kind == SH_KIND_DEVICE) return false;
    const ShUnitStats *as = sh_unit_stats(b, a);
    if (as->flags & (SH_FLAG_UNTARGETABLE | SH_FLAG_SLEEP)) return false;
    if (ranged && (as->flags & (SH_FLAG_STEALTH | SH_FLAG_CAMOU)) && (e->blocked_by != a->slot || e->profile.block_free)) {
        return false;
    }
    if ((as->flags & SH_FLAG_LIFTOFF) && !sh_unit_is_flying(b, e)) return false;
    return true;
}

static int32_t aggro_cmp(const ShBattle *b, ShUnit *a, ShUnit *c) {
    double ta = sh_unit_stats(b, a)->taunt, tb = sh_unit_stats(b, c)->taunt;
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
    if (b->projectile_count >= SH_MAX_PROJECTILES) return;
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

static void resolve_hit(ShBattle *b, int32_t src_slot, int32_t dst_slot, double hx, double hy,
                        ShDmgType type, double amount, double mul,
                        double def_ign_flat, double def_ign_pct,
                        double res_ign_flat, double res_ign_pct,
                        double splash_radius, double splash_mul,
                        int32_t elem_id, double elem_amount) {
    if (type == SH_DMG_HEAL) { sh_heal_unit(b, src_slot, dst_slot, amount * mul, false); return; }
    if (dst_slot >= 0 && dst_slot < b->unit_count) {
        sh_deal_damage(b, src_slot, dst_slot, amount, type, mul,
                       def_ign_flat, def_ign_pct, res_ign_flat, res_ign_pct, false);
        if (elem_id >= 0 && elem_amount > 0.0) sh_apply_element(b, src_slot, dst_slot, (ShElemId)elem_id, elem_amount);
    }
    if (splash_radius > 0.0) {
        ShUnit *src = (src_slot >= 0 && src_slot < b->unit_count) ? &b->units[src_slot] : NULL;
        if (src && src->side == SH_SIDE_ALLY) {
            for (int32_t i = 0; i < b->enemy_count; i++) {
                int32_t eslot = b->enemy_slots[i];
                if (eslot == dst_slot) continue;
                ShUnit *e = &b->units[eslot];
                if (!e->alive || !e->deployed || e->hidden) continue;
                if (sh_hypot(e->x - hx, e->y - hy) <= splash_radius + 1e-9) {
                    sh_deal_damage(b, src_slot, eslot, amount, type, mul * splash_mul,
                                   def_ign_flat, def_ign_pct, res_ign_flat, res_ign_pct, false);
                }
            }
        }
    }
}

static void update_enemy(ShBattle *b, ShUnit *e, double dt) {
    e->moving = false;
    const ShUnitStats *es = sh_unit_stats(b, e);
    if (e->atk_cd > 0.0 && !(es->flags & SH_FLAG_STUN)) e->atk_cd = attack_countdown(e->atk_cd, dt);

    if (e->blocked_by >= 0 && (es->flags & (SH_FLAG_UNBLOCKABLE | SH_FLAG_LEVITATE | SH_FLAG_FEAR | SH_FLAG_SLEEP))) {
        battle_unblock_enemy(b, e);
    }
    if (e->hidden || !e->alive) return;

    if (es->flags & SH_FLAG_STUN) {
        e->swing_active = false;
        if (e->blocked_by >= 0 && (es->flags & SH_FLAG_SLEEP)) battle_unblock_enemy(b, e);
        check_block(b, e);
        return;
    }
    bool unbalanced = (b->time < e->unbalance_until - 1e-9);
    if (unbalanced) e->swing_active = false;

    bool winding = false;
    if (!unbalanced && e->swing_active) {
        winding = true;
        if (b->time + 1e-9 >= e->swing_strike_at) {
            e->swing_active = false;
            winding = false;
            double dmg_amt = es->atk * es->atk_scale_mul * e->profile.dmg_mul;
            ShDmgType dt_type = (ShDmgType)e->profile.dmg_type;
            for (int32_t i = 0; i < e->swing_target_count; i++) {
                int32_t aslot = e->swing_targets[i];
                if (aslot < 0 || aslot >= b->unit_count) continue;
                ShUnit *a = &b->units[aslot];
                if (!a->alive || !a->deployed) continue;
                if (e->swing_ranged && e->profile.projectile_speed > 0.0) {
                    spawn_projectile(b, e->slot, aslot, e->profile.projectile_speed, dt_type, dmg_amt, 1.0,
                                     e->profile.def_ignore_flat, e->profile.def_ignore_pct,
                                     e->profile.res_ignore_flat, e->profile.res_ignore_pct, 0.0, 1.0, -1, 0.0);
                } else {
                    resolve_hit(b, e->slot, aslot, a->x, a->y, dt_type, dmg_amt, 1.0,
                                e->profile.def_ignore_flat, e->profile.def_ignore_pct,
                                e->profile.res_ignore_flat, e->profile.res_ignore_pct, 0.0, 1.0, -1, 0.0);
                }
            }
            e->last_attack_at = b->time;
            e->stat_attacks++;
        }
    } else if (!unbalanced) {
        bool can_attack = !e->profile.no_attack && !(es->flags & SH_FLAG_DISARM) &&
                          !(e->blocked_by >= 0 && (es->flags & SH_FLAG_TREMBLE)) &&
                          e->atk_cd <= 0.0 && es->atk > 0.0;
        if (can_attack) {
            bool ranged_enemy = (e->base.range_radius > 0.0 && !e->base.melee_apply);
            int32_t cands[SH_MAX_ALLIES];
            int32_t cn = 0;
            if (ranged_enemy) {
                double reach = e->base.range_radius + SH_ALLY_COLLIDER_RADIUS;
                for (int32_t i = 0; i < b->ally_count; i++) {
                    int32_t aslot = b->ally_slots[i];
                    ShUnit *a = &b->units[aslot];
                    if (!can_target_ally(b, e, a, true)) continue;
                    if (e->blocked_by == aslot || sh_hypot(a->x - e->x, a->y - e->y) <= reach + 1e-9) cands[cn++] = aslot;
                }
            } else if (e->blocked_by >= 0) {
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
                    if (ranged_enemy && !e->profile.no_stop_move) e->atk_stand_until = b->time + SH_ATTACK_PAUSE;
                } else {
                    if (cn > 1) {
                        int32_t bl_slot = e->profile.block_free ? -1 : e->blocked_by;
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
                    int32_t max_t = e->profile.max_targets > 0 ? e->profile.max_targets : 1;
                    if (max_t > cn) max_t = cn;
                    if (max_t > SH_MAX_BLOCKING) max_t = SH_MAX_BLOCKING;
                    double windup = e->base.attack_windup > 0.0 ? e->base.attack_windup : 0.0;
                    double stand = e->base.attack_clip > 0.0 ? e->base.attack_clip : SH_ATTACK_PAUSE;
                    if (ranged_enemy && !e->profile.no_stop_move && b->time + stand > e->atk_stand_until) {
                        e->atk_stand_until = b->time + stand;
                    }
                    e->atk_cd = es->interval;
                    if (windup > 1e-9) {
                        e->swing_active = true;
                        e->swing_strike_at = b->time + windup;
                        e->swing_target_count = max_t;
                        e->swing_ranged = ranged_enemy;
                        for (int32_t i = 0; i < max_t; i++) e->swing_targets[i] = cands[i];
                        winding = true;
                    } else {
                        double dmg_amt = es->atk * es->atk_scale_mul * e->profile.dmg_mul;
                        ShDmgType dt_type = (ShDmgType)e->profile.dmg_type;
                        for (int32_t i = 0; i < max_t; i++) {
                            ShUnit *a = &b->units[cands[i]];
                            if (ranged_enemy && e->profile.projectile_speed > 0.0) {
                                spawn_projectile(b, e->slot, a->slot, e->profile.projectile_speed, dt_type, dmg_amt, 1.0,
                                                 e->profile.def_ignore_flat, e->profile.def_ignore_pct,
                                                 e->profile.res_ignore_flat, e->profile.res_ignore_pct, 0.0, 1.0, -1, 0.0);
                            } else {
                                resolve_hit(b, e->slot, a->slot, a->x, a->y, dt_type, dmg_amt, 1.0,
                                            e->profile.def_ignore_flat, e->profile.def_ignore_pct,
                                            e->profile.res_ignore_flat, e->profile.res_ignore_pct, 0.0, 1.0, -1, 0.0);
                            }
                        }
                        e->last_attack_at = b->time;
                        e->stat_attacks++;
                    }
                }
            }
        }
    }

    if (!e->alive) return;
    if (e->blocked_by >= 0) return;
    if (check_block(b, e)) return;
    if (winding || unbalanced || b->time < e->atk_stand_until - 1e-9 || b->time < e->pause_until - 1e-9) return;
    advance_route(b, e, dt);
}

static ShAttackProfile effective_profile(const ShUnit *u) {
    ShAttackProfile p = u->profile;
    if (!u->skill.enabled || !u->skill.active) return p;
    if (u->skill.dmg_mul_override > 0.0) p.dmg_mul *= u->skill.dmg_mul_override;
    if (u->skill.dmg_type_override >= 0) p.dmg_type = (uint8_t)u->skill.dmg_type_override;
    if (u->skill.max_targets_override > 0) p.max_targets = u->skill.max_targets_override;
    if (u->skill.has_can_hit_fly_override) p.can_hit_fly = u->skill.can_hit_fly_override;
    return p;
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
        case SH_PRIO_FLY:             return sh_unit_is_flying(b, e) ? 0.0 : 1.0;
        case SH_PRIO_LOW_DEF:         return sh_unit_stats(b, e)->def;
        case SH_PRIO_HIGH_DEF:        return -sh_unit_stats(b, e)->def;
        case SH_PRIO_RANGED:          return (e->base.range_radius > 0.0 && !e->base.melee_apply) ? 0.0 : 1.0;
        case SH_PRIO_LOWEST_HP:       return e->hp;
        case SH_PRIO_HIGHEST_HP:      return -e->hp;
        case SH_PRIO_LOWEST_HP_RATIO: { double mh = sh_unit_stats(b, e)->max_hp; return mh > 0.0 ? (e->hp / mh) : 0.0; }
        case SH_PRIO_HIGHEST_ATK:     return -sh_unit_stats(b, e)->atk;
        case SH_PRIO_BOSS:            return e->is_boss ? 0.0 : 1.0;
        case SH_PRIO_ELITE:           return (e->is_boss || e->base.rank != SH_RANK_NORMAL) ? 0.0 : 1.0;
        case SH_PRIO_NOT_BURST:       return (sh_unit_stats(b, e)->flags & SH_FLAG_BURST_LOCK) ? 1.0 : 0.0;
        case SH_PRIO_GROUND:          return sh_unit_is_flying(b, e) ? 1.0 : 0.0;
        case SH_PRIO_HEAVIEST:        return -sh_unit_stats(b, e)->mass_level;
        case SH_PRIO_NEAREST:         return sh_body_dist(e, attacker->x, attacker->y);
        case SH_PRIO_FARTHEST:        return -sh_body_dist(e, attacker->x, attacker->y);
        default:                      return 0.0;
    }
}

static int32_t acquire_targets(ShBattle *b, ShUnit *u, const ShAttackProfile *prof, int32_t *out, int32_t max_out) {
    if (prof->is_heal || prof->dmg_type == SH_DMG_HEAL) {
        int32_t cands[SH_MAX_ALLIES];
        double ratios[SH_MAX_ALLIES];
        int32_t cn = 0;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t aslot = b->ally_slots[i];
            ShUnit *a = &b->units[aslot];
            if (!a->alive || !a->deployed || a->hidden || a->kind == SH_KIND_DEVICE) continue;
            int32_t ak = a->tile_r * SH_COLS + a->tile_c;
            if (ak < 0 || ak >= SH_TILES || !u->range_key_bitmap[ak]) continue;
            const ShUnitStats *as = sh_unit_stats(b, a);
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
        int32_t lim = prof->heal_all ? cn : (prof->max_targets + (int32_t)sh_unit_stats(b, u)->max_targets);
        if (lim < 1) lim = 1;
        if (lim > cn) lim = cn;
        if (lim > max_out) lim = max_out;
        for (int32_t i = 0; i < lim; i++) out[i] = cands[i];
        return lim;
    }

    uint32_t stamp = ++b->query_stamp;
    int32_t *cands = b->scratch_cands;
    int32_t cn = 0;

    for (int32_t i = 0; i < u->blocking_count; i++) {
        int32_t eslot = u->blocking[i];
        ShUnit *e = &b->units[eslot];
        if (e->blocked_by == u->slot && can_target_enemy(b, u, e, prof)) {
            b->unit_seen_stamp[eslot] = stamp;
            cands[cn++] = eslot;
        }
    }

    for (int32_t i = 0; i < u->range_key_count; i++) {
        int32_t k = u->range_keys[i];
        uint16_t cnt = b->tile_enemy_count[k];
        for (uint16_t j = 0; j < cnt; j++) {
            int32_t eslot = b->tile_enemies[k][j];
            if (b->unit_seen_stamp[eslot] == stamp) continue;
            b->unit_seen_stamp[eslot] = stamp;
            ShUnit *e = &b->units[eslot];
            if (can_target_enemy(b, u, e, prof)) cands[cn++] = eslot;
        }
    }

    if (cn == 0) return 0;

    if (cn > 1) {
        bool air_first = (prof->priority == SH_PRIO_FLY);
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

    int32_t lim = (prof->all_in_range || prof->range_aoe) ? cn : (prof->max_targets + (int32_t)sh_unit_stats_fast(b, u)->max_targets);
    if (lim < 1) lim = 1;
    if (lim > cn) lim = cn;
    if (lim > max_out) lim = max_out;
    for (int32_t i = 0; i < lim; i++) out[i] = cands[i];
    return lim;
}

static void tick_skill(ShBattle *b, ShUnit *u, double dt) {
    ShSkill *sk = &u->skill;
    if (!sk->enabled) return;
    const ShUnitStats *us = sh_unit_stats(b, u);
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
    ShSkill *sk = &u->skill;
    if (!sk->enabled || sk->active) return false;
    const ShUnitStats *us = sh_unit_stats(b, u);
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

static void note_attack_commit(ShBattle *b, double dt) {
    if (b->enemy_count <= 0) return;
    double cd_lim = dt + 1e-9;
    for (int32_t i = 0; i < b->ally_count; i++) {
        ShUnit *u = &b->units[b->ally_slots[i]];
        u->commit_target_count = 0;
        if (u->atk_cd > cd_lim || !u->alive || !u->deployed || u->hidden) continue;
        if (u->atk_cd <= 0.0 && !u->had_target) continue;
        const ShUnitStats *us = sh_unit_stats(b, u);
        if (us->flags & (SH_FLAG_STUN | SH_FLAG_DISARM)) continue;
        ShAttackProfile prof = effective_profile(u);
        if (prof.no_attack || prof.is_heal || prof.dmg_type == SH_DMG_HEAL || prof.all_in_range || prof.range_aoe) continue;
        u->commit_target_count = acquire_targets(b, u, &prof, u->commit_targets, SH_MAX_BLOCKING);
    }
}

static void update_ally(ShBattle *b, ShUnit *u, double dt) {
    const ShUnitStats *us = sh_unit_stats(b, u);
    if (u->atk_cd > 0.0 && u->alive && u->deployed && !u->hidden && !(us->flags & SH_FLAG_STUN)) {
        u->atk_cd = attack_countdown(u->atk_cd, dt);
    }
    if (u->blocking_count > 0) {
        enforce_block_capacity(b, u);
        us = sh_unit_stats(b, u);
    }
    if (!u->alive || !u->deployed || u->hidden || (us->flags & SH_FLAG_STUN)) return;
    if (u->cached_range_extend != us->range_extend || u->cached_base_extend != us->base_range_extend) {
        sh_unit_refresh_range(b, u);
    }
    if (u->atk_cd > 0.0) return;

    ShAttackProfile prof = effective_profile(u);
    if (prof.no_attack || (prof.no_attack_unless_skill && !u->skill.active) || (us->flags & SH_FLAG_DISARM)) return;

    int32_t *targets = b->scratch_targets;
    int32_t tn = acquire_targets(b, u, &prof, targets, SH_MAX_ENEMIES);
    if (tn == 0 && u->commit_target_count > 0) {
        for (int32_t i = 0; i < u->commit_target_count; i++) {
            ShUnit *e = &b->units[u->commit_targets[i]];
            if (can_target_enemy(b, u, e, &prof)) targets[tn++] = e->slot;
        }
    }
    if (tn == 0) { u->had_target = false; return; }
    u->had_target = true;

    if (try_cast_skill(b, u)) {
        us = sh_unit_stats(b, u);
        if (u->cached_range_extend != us->range_extend) sh_unit_refresh_range(b, u);
        prof = effective_profile(u);
        if (prof.no_attack || !u->alive) return;
        tn = acquire_targets(b, u, &prof, targets, SH_MAX_ENEMIES);
        if (tn == 0) return;
    }

    double amt = us->atk * us->atk_scale_mul * prof.dmg_mul;
    ShDmgType dtype = prof.is_heal ? SH_DMG_HEAL : (ShDmgType)prof.dmg_type;
    int32_t hits = prof.multi_hit > 0 ? prof.multi_hit : 1;
    double elem_amt = (prof.elem_id >= 0 && prof.elem_ratio > 0.0) ? (amt * prof.elem_ratio) : 0.0;

    for (int32_t i = 0; i < tn; i++) {
        int32_t tslot = targets[i];
        ShUnit *tgt = &b->units[tslot];
        for (int32_t h = 0; h < hits; h++) {
            if (prof.ranged && prof.projectile_speed > 0.0 && dtype != SH_DMG_HEAL) {
                spawn_projectile(b, u->slot, tslot, prof.projectile_speed, dtype, amt, 1.0,
                                 prof.def_ignore_flat, prof.def_ignore_pct,
                                 prof.res_ignore_flat, prof.res_ignore_pct,
                                 prof.splash_radius, prof.splash_mul, prof.elem_id, elem_amt);
            } else {
                resolve_hit(b, u->slot, tslot, tgt->x, tgt->y, dtype, amt, 1.0,
                            prof.def_ignore_flat, prof.def_ignore_pct,
                            prof.res_ignore_flat, prof.res_ignore_pct,
                            prof.splash_radius, prof.splash_mul, prof.elem_id, elem_amt);
            }
        }
    }

    u->last_attack_at = b->time;
    u->stat_attacks++;
    if (u->skill.enabled && u->skill.sp_type == 1 && !u->skill.active && !(us->flags & SH_FLAG_NO_SP)) {
        double cost = u->skill.sp_cost + us->sp_cost_flat;
        if (cost < 1.0) cost = 1.0;
        u->skill.sp += 1.0;
        if (u->skill.sp > cost) u->skill.sp = cost;
    }

    double iv = sh_unit_stats(b, u)->interval;
    if (iv > u->atk_cd) u->atk_cd = iv;
}

static void update_projectiles(ShBattle *b, double dt) {
    if (b->projectile_count <= 0) return;
    ShProjectile *arrived = b->scratch_arrived;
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
        double d = sh_hypot(dx, dy);
        double step = p.speed * dt;
        bool lands = (d <= step) || (p.age >= p.max_age);
        if (lands) { p.x = p.tx; p.y = p.ty; arrived[an++] = p; }
        else { p.x += (dx / d) * step; p.y += (dy / d) * step; b->projectiles[keep++] = p; }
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
    for (int32_t i = 0; i < b->ally_count; i++) {
        ShUnit *u = &b->units[b->ally_slots[i]];
        if (u->kind != SH_KIND_OP || u->alive || u->removed || !u->has_body) continue;
        if (b->time + 1e-9 < u->respawn_at) continue;
        if (u->player_idx < 0 || u->player_idx >= b->player_count) continue;
        ShPlayerState *ps = &b->players[u->player_idx];
        double cost = u->base.cost * sh_unit_stats(b, u)->cost_mul;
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

static bool any_enemy_alive(const ShBattle *b) {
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
}

static void timeout_battle(ShBattle *b) {
    for (int32_t i = 0; i < b->enemy_count; i++) {
        ShUnit *e = &b->units[b->enemy_slots[i]];
        if (!e->alive || e->is_boss || e->no_leak) continue;
        record_leak(b, e);
    }
    for (int32_t i = 0; i < b->spawn_count; i++) {
        if (!b->spawns[i].spawned && b->spawns[i].precounted) {
            b->unspawned_count++;
            b->total--;
        }
    }
    b->pending_spawns = 0;
    finish_battle(b, SH_END_TIMEOUT);
}

static void check_end(ShBattle *b) {
    if (b->finished) return;
    if (b->cfg.has_shared_boss && b->shared_boss_hp <= 0.0) { finish_battle(b, SH_END_CLEARED); return; }
    bool pool_holds = b->cfg.has_shared_boss && (b->cfg.kind == SH_BATTLE_BOSS || b->cfg.kind == SH_BATTLE_HIDDEN);
    if (b->cfg.auto_finish && !pool_holds && b->pending_spawns <= 0 && b->started && !any_enemy_alive(b)) {
        finish_battle(b, SH_END_CLEARED); return;
    }
    if (b->time >= b->cfg.time_limit - 1e-9 || b->time >= SH_MAX_BATTLE_TIME) timeout_battle(b);
}

void sh_battle_step(ShBattle *b) {
    if (!b || b->finished || b->stepping) return;
    b->stepping = true;
    const double dt = b->dt;

    if (!b->started && !b->finished && !b->end_req) sh_battle_start(b);
    if (b->pending_spawns > 0 && !b->finished && !b->end_req) process_spawns(b);
    if (!b->finished && !b->end_req) {
        double gain = b->cfg.dp_per_sec * dt, dp_max = b->cfg.dp_max;
        for (int32_t i = 0; i < b->player_count; i++) {
            double next = b->players[i].dp + gain;
            b->players[i].dp = next < dp_max ? next : dp_max;
        }
    }
    if (!b->finished && !b->end_req) tick_buffs(b, dt);
    if (!b->finished && !b->end_req) note_attack_commit(b, dt);
    if (b->enemy_count > 0 && !b->finished && !b->end_req) {
        int32_t n = b->enemy_count;
        for (int32_t i = 0; i < n && !b->end_req; i++) {
            ShUnit *e = &b->units[b->enemy_slots[i]];
            if (!e->alive || e->kind == SH_KIND_DEVICE) continue;
            update_enemy(b, e, dt);
            if (e->alive) clamp_pos(b, e);
        }
    }
    if (b->enemies_dirty) compact_enemies(b);
    if (!b->finished && !b->end_req) build_enemy_index(b);
    if (!b->finished && !b->end_req) {
        for (int32_t i = 0; i < b->ally_count && !b->end_req; i++) {
            ShUnit *u = &b->units[b->ally_slots[i]];
            if (!u->alive || !u->deployed) continue;
            tick_skill(b, u, dt);
            if (u->alive && u->kind != SH_KIND_DEVICE) update_ally(b, u, dt);
        }
    }
    if (b->projectile_count > 0 && !b->finished && !b->end_req) update_projectiles(b, dt);
    if (!b->finished && !b->end_req) check_redeploys(b);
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

int32_t sh_battle_advance(ShBattle *b, int32_t max_ticks) {
    if (!b || max_ticks <= 0) return 0;
    int32_t ran = 0;
    while (ran < max_ticks && !b->finished) { sh_battle_step(b); ran++; }
    return ran;
}

ShBattleResult sh_battle_run_to_end(ShBattle *b, double max_seconds) {
    if (max_seconds <= 0.0) max_seconds = SH_MAX_BATTLE_TIME;
    double limit = b->time + max_seconds;
    while (!b->finished && b->time < limit) sh_battle_step(b);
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
