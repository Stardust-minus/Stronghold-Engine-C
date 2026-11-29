/* src/core/fear.c — Exact Fear & Attract Movement Controllers
 * (exact port of server/sim/fear.js and server/sim/ai.js moveAttracted) */

#include "stronghold/sh_mechanics.h"
#include <math.h>
#include <string.h>

static inline const ShRouteSpec *route_spec_of(const ShBattle *b, int32_t sidx) {
    if (!b || sidx < 0) return NULL;
    if (b->shared_wave && sidx < b->shared_wave->count) {
        return &b->shared_wave->entries[sidx].route;
    }
    if (b->spawns && sidx < b->spawn_count) {
        return &b->spawns[sidx].route;
    }
    return NULL;
}

static bool fear_passable(const ShGrid *g, bool fly, int32_t r, int32_t c) {
    return fly ? sh_grid_fly_passable(g, r, c) : sh_grid_walkable(g, r, c, true);
}

static bool fear_open_tile(const ShGrid *g, bool fly, int32_t k) {
    int32_t r = k / SH_COLS;
    int32_t c = k - r * SH_COLS;
    return fear_passable(g, fly, r, c) && (fly || g->obstacle[k] == 0u);
}

static void here_of(const ShGrid *g, const ShUnit *e, int32_t *out_r, int32_t *out_c, int32_t *out_k) {
    int32_t r = sh_js_round_i32(e->y);
    int32_t c = sh_js_round_i32(e->x);
    if (r < g->rect.r0) r = g->rect.r0;
    else if (r > g->rect.r1) r = g->rect.r1;
    if (c < g->rect.c0) c = g->rect.c0;
    else if (c > g->rect.c1) c = g->rect.c1;
    *out_r = r;
    *out_c = c;
    *out_k = r * SH_COLS + c;
}

static void clamp_enemy_pos(const ShGrid *g, ShUnit *e) {
    const ShRect *R = &g->rect;
    double x0 = (double)R->c0 - 0.5 + SH_FIELD_EDGE_INSET;
    double x1 = (double)R->c1 + 0.5 - SH_FIELD_EDGE_INSET;
    double y0 = (double)R->r0 - 0.5 + SH_FIELD_EDGE_INSET;
    double y1 = (double)R->r1 + 0.5 - SH_FIELD_EDGE_INSET;
    if (e->x < x0) e->x = x0;
    else if (e->x > x1) e->x = x1;
    if (e->y < y0) e->y = y0;
    else if (e->y > y1) e->y = y1;
    e->tile_r = (int16_t)sh_round_half_even_i32(e->y);
    e->tile_c = (int16_t)sh_round_half_even_i32(e->x);
}

static void invalidate_enemy_route(ShBattle *b, ShUnit *e) {
    if (e->route_idx >= 0 && b->routes) {
        b->routes[e->route_idx].plan_valid = false;
    }
    e->fast_walk_ready = false;
    e->rem_dist_valid = false;
}

static bool enemy_goal_tile(const ShBattle *b, const ShUnit *e, int32_t *out_r, int32_t *out_c, bool *out_diag) {
    if (!b || !e) return false;
    int32_t sidx = e->spawn_idx;
    int32_t lcnt = 0;
    bool diag = true;
    if (e->route_idx >= 0 && b->routes) {
        const ShRoute *rt = &b->routes[e->route_idx];
        sidx = rt->spawn_idx;
        lcnt = rt->leg_count;
        diag = rt->allow_diagonal;
    }
    const ShRouteSpec *rs = route_spec_of(b, sidx);
    if (!rs) return false;
    if (lcnt <= 0 || lcnt > rs->leg_count) lcnt = rs->leg_count;
    for (int32_t i = lcnt - 1; i >= 0; i--) {
        if (rs->legs[i].type == SH_LEG_MOVE) {
            *out_r = rs->legs[i].r;
            *out_c = rs->legs[i].c;
            *out_diag = diag;
            return true;
        }
    }
    return false;
}

void sh_fear_state_init(ShFearState *fs) {
    if (!fs) return;
    memset(fs, 0, sizeof(*fs));
    fs->target_k = -1;
}

void sh_fear_stamp(ShBattle *b, ShUnit *e, ShFearState *fs,
                   double src_x, double src_y, bool self_fear) {
    if (!e || !fs) return;
    (void)b;
    fs->active = true;
    fs->self_fear = self_fear;
    fs->hit_x = e->x;
    fs->hit_y = e->y;
    fs->src_x = self_fear ? e->x : (isfinite(src_x) ? src_x : e->x);
    fs->src_y = self_fear ? e->y : (isfinite(src_y) ? src_y : e->y);
    fs->seq++;
    if (fs->seq == 0u) fs->seq = 1u;
    fs->has_target = false;
    fs->plan_len = 0;
    fs->plan_idx = 0;
    fs->attract_plan_valid = false;
}

void sh_fear_stamp_unit(ShBattle *b, ShUnit *e, ShFearState *fs, const ShUnit *src) {
    if (!e || !fs) return;
    bool self_fear = (!src || src == e);
    sh_fear_stamp(b, e, fs, self_fear ? e->x : src->x, self_fear ? e->y : src->y, self_fear);
}

void sh_fear_end(ShBattle *b, ShUnit *e, ShFearState *fs) {
    if (fs) {
        fs->active = false;
        fs->has_target = false;
        fs->target_k = -1;
        fs->plan_len = 0;
        fs->plan_idx = 0;
        fs->reach_count = 0;
    }
    if (b && e) {
        invalidate_enemy_route(b, e);
    }
}

int32_t sh_fear_reachable_tiles(ShBattle *b, const ShUnit *e, const ShFearState *fs,
                                int16_t *out_keys, int32_t max_keys) {
    if (!b || !e || !fs || !out_keys || max_keys <= 0) return 0;
    if (fs->self_fear) return 0;

    double dx = fs->hit_x - fs->src_x;
    double dy = fs->hit_y - fs->src_y;
    double d = sh_hypot(dx, dy);
    if (!(d > 1e-9)) return 0;

    double ux = dx / d;
    double uy = dy / d;

    const ShGrid *gro = sh_battle_grid_ro(b);
    if (!gro) return 0;
    bool fly = (e->motion == SH_MOTION_FLY);

    const ShFlowField *field = NULL;
    const ShFlowField *field2 = NULL;
    int32_t goal_r = 0, goal_c = 0;
    bool allow_diag = true;
    if (!fly && enemy_goal_tile(b, e, &goal_r, &goal_c, &allow_diag)) {
        field = sh_grid_flow_field_ro(gro, goal_r, goal_c, allow_diag, false);
        field2 = sh_grid_flow_field_ro(gro, goal_r, goal_c, allow_diag, true);
        if (!field || !field2) {
            ShGrid *gm = sh_battle_grid_mut(b);
            if (gm) {
                gro = gm;
                field = sh_grid_flow_field(gm, goal_r, goal_c, allow_diag, false);
                field2 = sh_grid_flow_field(gm, goal_r, goal_c, allow_diag, true);
            }
        }
    }

    const ShRect *R = &gro->rect;
    int32_t count = 0;
    for (int32_t r = R->r0; r <= R->r1; r++) {
        for (int32_t c = R->c0; c <= R->c1; c++) {
            double vx = (double)c - fs->hit_x;
            double vy = (double)r - fs->hit_y;
            double L = sh_hypot(vx, vy);
            if (L > SH_FEAR_RADIUS + 1e-9) continue;
            if (L > 1e-9 && (vx * ux + vy * uy) < SH_FEAR_HALF_COS * L - 1e-9) continue;
            if (!fear_passable(gro, fly, r, c)) continue;
            int32_t k = r * SH_COLS + c;
            if (gro->tiles[k].special == SH_SPECIAL_END) continue;
            if (field && field2 && field->dist[k] < 0 && field2->dist[k] < 0) continue;
            if (count < max_keys) {
                out_keys[count++] = (int16_t)k;
            }
        }
    }
    return count;
}

int32_t sh_fear_steps_between(const ShGrid *g, ShMotion motion,
                              int32_t from_k, int32_t to_k, int32_t limit) {
    if (!g || from_k < 0 || from_k >= SH_TILES || to_k < 0 || to_k >= SH_TILES) return -1;
    if (from_k == to_k) return 0;
    if (limit <= 0) return -1;

    bool fly = (motion == SH_MOTION_FLY);
    if (!fear_open_tile(g, fly, to_k)) return -1;

    static const int32_t DIRS[4][2] = { { 1, 0 }, { 0, 1 }, { -1, 0 }, { 0, -1 } };
    uint8_t seen[SH_TILES];
    memset(seen, 0, sizeof(seen));
    int16_t q0[SH_TILES], q1[SH_TILES];
    int32_t q0_n = 0;

    q0[q0_n++] = (int16_t)from_k;
    seen[from_k] = 1u;

    for (int32_t d = 1; d <= limit && q0_n > 0; d++) {
        int32_t q1_n = 0;
        for (int32_t i = 0; i < q0_n; i++) {
            int32_t k = q0[i];
            int32_t r = k / SH_COLS;
            int32_t c = k - r * SH_COLS;
            for (int32_t dir = 0; dir < 4; dir++) {
                int32_t rr = r + DIRS[dir][0];
                int32_t cc = c + DIRS[dir][1];
                if (!sh_grid_in_rect(g, rr, cc)) continue;
                int32_t kk = rr * SH_COLS + cc;
                if (seen[kk]) continue;
                if (kk == to_k) return d;
                seen[kk] = 1u;
                if (fear_open_tile(g, fly, kk)) {
                    q1[q1_n++] = (int16_t)kk;
                }
            }
        }
        memcpy(q0, q1, (size_t)q1_n * sizeof(q0[0]));
        q0_n = q1_n;
    }
    return -1;
}

static bool fear_plan_path(ShBattle *b, const ShUnit *e, ShFearState *fs) {
    const ShGrid *gro = sh_battle_grid_ro(b);
    if (!gro) return false;

    int32_t hr = 0, hc = 0, hk = 0;
    here_of(gro, e, &hr, &hc, &hk);

    int32_t len = 0;
    if (e->motion != SH_MOTION_FLY && fs->target_k != hk) {
        if (!fear_open_tile(gro, false, fs->target_k)) return false;
        int32_t tr = fs->target_k / SH_COLS;
        int32_t tc = fs->target_k - tr * SH_COLS;

        int32_t wp[SH_MAX_ROUTE_PTS * 2];
        bool hit = false;
        int32_t wn = sh_grid_waypoints_ro(gro, hr, hc, tr, tc, true, false, wp, SH_MAX_ROUTE_PTS, &hit);
        if (!hit) {
            ShGrid *gm = sh_battle_grid_mut(b);
            if (!gm) return false;
            gro = gm;
            wn = sh_grid_waypoints(gm, hr, hc, tr, tc, true, false, wp, SH_MAX_ROUTE_PTS);
        }
        if (wn <= 0) return false;

        for (int32_t j = 1; j < wn - 1 && len < 31; j++) {
            fs->plan_r[len] = (int16_t)wp[j * 2];
            fs->plan_c[len] = (int16_t)wp[j * 2 + 1];
            len++;
        }

        int32_t first_r = (len > 0) ? fs->plan_r[0] : tr;
        int32_t first_c = (len > 0) ? fs->plan_c[0] : tc;
        if ((e->x != (double)hc || e->y != (double)hr) &&
            !sh_grid_straight_clear(gro, e->x, e->y, first_r, first_c)) {
            int32_t shift = len < 31 ? len : 31;
            if (shift > 0) {
                memmove(&fs->plan_r[1], &fs->plan_r[0], (size_t)shift * sizeof(fs->plan_r[0]));
                memmove(&fs->plan_c[1], &fs->plan_c[0], (size_t)shift * sizeof(fs->plan_c[0]));
            }
            fs->plan_r[0] = (int16_t)hr;
            fs->plan_c[0] = (int16_t)hc;
            len = shift + 1;
        }
    }

    fs->plan_len = (int16_t)len;
    fs->plan_idx = 0;
    fs->fear_grid_ver = gro->version;
    fs->has_target = true;
    fs->attract_plan_valid = false;
    return true;
}

static void fear_pick_checkpoint(ShBattle *b, const ShUnit *e, ShFearState *fs) {
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g) return;

    int32_t hr = 0, hc = 0, here_k = 0;
    here_of(g, e, &hr, &hc, &here_k);

    int32_t pick_k = here_k;
    if (fs->reach_count > 0) {
        int32_t idx = (int32_t)floor(sh_rng_next(&b->rng) * (double)fs->reach_count);
        if (idx >= fs->reach_count) idx = fs->reach_count - 1;
        int32_t cand = fs->reach_tiles[idx];
        int32_t steps = sh_fear_steps_between(g, (ShMotion)e->motion, here_k, cand, SH_FEAR_REACH);
        if (steps >= 0 && steps <= SH_FEAR_REACH) {
            pick_k = cand;
        } else {
            /* Permanently splice unreachable/far tile out in order */
            if (idx < fs->reach_count - 1) {
                memmove(&fs->reach_tiles[idx], &fs->reach_tiles[idx + 1],
                        (size_t)(fs->reach_count - 1 - idx) * sizeof(fs->reach_tiles[0]));
            }
            fs->reach_count--;
        }
    }

    double ox = (sh_rng_next(&b->rng) - 0.5) * SH_FEAR_JITTER;
    double oy = (sh_rng_next(&b->rng) - 0.5) * SH_FEAR_JITTER;

    int32_t kr = pick_k / SH_COLS;
    int32_t kc = pick_k - kr * SH_COLS;
    fs->target_k = (int16_t)pick_k;
    fs->target_x = (double)kc + ox;
    fs->target_y = (double)kr + oy;
    if (!fear_plan_path(b, e, fs)) {
        fs->target_k = (int16_t)here_k;
        fs->target_x = (double)hc + ox;
        fs->target_y = (double)hr + oy;
        fear_plan_path(b, e, fs);
    }
}

void sh_fear_step(ShBattle *b, ShUnit *e, ShFearState *fs, double dt) {
    if (!b || !e || !e->alive || !fs) return;
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g) return;

    /* Build reachable tile fan on first tick or fresh fear stamp */
    if (!fs->active || fs->built_seq != fs->seq) {
        fs->active = true;
        fs->built_seq = fs->seq;
        fs->reach_count = (int16_t)sh_fear_reachable_tiles(b, e, fs, fs->reach_tiles, SH_FEAR_MAX_REACHABLE);
        fs->has_target = false;
        fs->plan_len = 0;
        fs->plan_idx = 0;
    }

    /* Re-plan if obstacles changed or unit was displaced externally */
    if (fs->has_target &&
        (fs->fear_grid_ver != g->version || e->x != fs->fear_px || e->y != fs->fear_py)) {
        if (!fear_plan_path(b, e, fs)) {
            fs->has_target = false;
        }
    }

    /* Waiting route checkpoint keeps counting down while feared */
    if (e->route_idx >= 0 && b->routes) {
        ShRoute *rt = &b->routes[e->route_idx];
        const ShRouteSpec *rs = route_spec_of(b, rt->spawn_idx);
        if (rs && rt->leg_idx < rt->leg_count && rs->legs[rt->leg_idx].type == SH_LEG_WAIT) {
            if (rt->wait_left <= 0.0) rt->wait_left = rs->legs[rt->leg_idx].wait_time;
            rt->wait_left -= dt;
            if (rt->wait_left <= 1e-9) {
                rt->wait_left = 0.0;
                rt->leg_idx++;
                if (rt->leg_idx < rt->leg_count) {
                    rt->cur_leg_type = rs->legs[rt->leg_idx].type;
                }
            }
        }
        rt->plan_valid = false;
        e->fast_walk_ready = false;
        e->rem_dist_valid = false;
    }

    double speed = sh_unit_stats_fast(b, e)->move_speed * SH_MOVE_SCALE;
    bool moved = false;
    if (speed > 0.0) {
        double dist = speed * dt;
        for (int32_t guard = 8; dist > 1e-9 && guard > 0; guard--) {
            if (!fs->has_target || fs->plan_idx > fs->plan_len) {
                fear_pick_checkpoint(b, e, fs);
                if (!fs->has_target) break;
            }
            double px, py;
            if (fs->plan_idx < fs->plan_len) {
                px = (double)fs->plan_c[fs->plan_idx];
                py = (double)fs->plan_r[fs->plan_idx];
            } else {
                px = fs->target_x;
                py = fs->target_y;
            }
            double dx = px - e->x;
            double dy = py - e->y;
            double d = sh_hypot(dx, dy);
            if (d <= dist) {
                e->x = px;
                e->y = py;
                dist -= d;
                fs->plan_idx++;
            } else {
                e->x += (dx / d) * dist;
                e->y += (dy / d) * dist;
                dist = 0.0;
            }
            if (d > 1e-9) moved = true;
        }
    }

    if (moved) {
        g = sh_battle_grid_ro(b);
        if (g) clamp_enemy_pos(g, e);
        e->last_block_gen = 0u;
        b->enemy_index_dirty = true;
        b->ws_gen++;
    }
    fs->fear_px = e->x;
    fs->fear_py = e->y;
    fs->attract_plan_valid = false;
    e->moving = moved;
}

void sh_attract_set(ShFearState *fs, int32_t r, int32_t c) {
    if (!fs) return;
    fs->has_attract = true;
    fs->attract_r = (int16_t)r;
    fs->attract_c = (int16_t)c;
    fs->attract_plan_valid = false;
}

void sh_attract_end(ShBattle *b, ShUnit *e, ShFearState *fs) {
    if (fs) {
        fs->has_attract = false;
        fs->attract_plan_valid = false;
        fs->plan_len = 0;
        fs->plan_idx = 0;
    }
    if (b && e) {
        invalidate_enemy_route(b, e);
    }
}

void sh_attract_step(ShBattle *b, ShUnit *e, ShFearState *fs, double dt) {
    if (!b || !e || !e->alive || !fs || !fs->has_attract) {
        if (e) e->moving = false;
        return;
    }

    const ShGrid *gro = sh_battle_grid_ro(b);
    if (!gro) {
        e->moving = false;
        return;
    }

    if (!fs->attract_plan_valid ||
        fs->attract_grid_ver != gro->version ||
        e->x != fs->attract_px || e->y != fs->attract_py) {
        int32_t sr = sh_js_round_i32(e->y);
        int32_t sc = sh_js_round_i32(e->x);
        int32_t len = 0;
        bool got_path = false;

        if (e->motion != SH_MOTION_FLY) {
            int32_t wp[SH_MAX_ROUTE_PTS * 2];
            bool hit = false;
            int32_t wn = sh_grid_waypoints_ro(gro, sr, sc, fs->attract_r, fs->attract_c,
                                              true, false, wp, SH_MAX_ROUTE_PTS, &hit);
            if (!hit) {
                ShGrid *gm = sh_battle_grid_mut(b);
                if (gm) {
                    gro = gm;
                    wn = sh_grid_waypoints(gm, sr, sc, fs->attract_r, fs->attract_c,
                                           true, false, wp, SH_MAX_ROUTE_PTS);
                }
            }
            if (wn <= 0) {
                bool hit2 = false;
                wn = sh_grid_waypoints_ro(gro, sr, sc, fs->attract_r, fs->attract_c,
                                          true, true, wp, SH_MAX_ROUTE_PTS, &hit2);
                if (!hit2) {
                    ShGrid *gm = sh_battle_grid_mut(b);
                    if (gm) {
                        gro = gm;
                        wn = sh_grid_waypoints(gm, sr, sc, fs->attract_r, fs->attract_c,
                                               true, true, wp, SH_MAX_ROUTE_PTS);
                    }
                }
            }
            if (wn > 0) {
                got_path = true;
                for (int32_t i = 0; i < wn && len < 32; i++) {
                    int32_t pr = wp[i * 2];
                    int32_t pc = wp[i * 2 + 1];
                    if (i == 0 && fabs(e->x - (double)pc) < 1e-6 && fabs(e->y - (double)pr) < 1e-6) {
                        continue;
                    }
                    fs->plan_r[len] = (int16_t)pr;
                    fs->plan_c[len] = (int16_t)pc;
                    len++;
                }
            }
        }

        if (!got_path) {
            fs->plan_r[0] = fs->attract_r;
            fs->plan_c[0] = fs->attract_c;
            len = 1;
        }

        fs->plan_len = (int16_t)len;
        fs->plan_idx = 0;
        fs->attract_grid_ver = gro->version;
        fs->attract_plan_valid = true;
        fs->has_target = false;
    }

    double dist = sh_unit_stats_fast(b, e)->move_speed * SH_MOVE_SCALE * dt;
    bool moved = false;
    while (dist > 1e-9 && fs->plan_idx < fs->plan_len) {
        double px = (double)fs->plan_c[fs->plan_idx];
        double py = (double)fs->plan_r[fs->plan_idx];
        double dx = px - e->x;
        double dy = py - e->y;
        double d = sh_hypot(dx, dy);
        if (d <= dist) {
            e->x = px;
            e->y = py;
            dist -= d;
            fs->plan_idx++;
        } else {
            e->x += (dx / d) * dist;
            e->y += (dy / d) * dist;
            dist = 0.0;
        }
        moved = true;
    }

    if (moved) {
        clamp_enemy_pos(gro, e);
        invalidate_enemy_route(b, e);
        e->last_block_gen = 0u;
        b->enemy_index_dirty = true;
        b->ws_gen++;
    }
    fs->attract_px = e->x;
    fs->attract_py = e->y;
    e->moving = moved;
}
