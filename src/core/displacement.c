/* src/core/displacement.c — Bit-exact Push / Pull / Shift displacement engine
 * (exact port of server/sim/battle/displacement.js & server/sim/constants.js) */

#include "stronghold/sh_mechanics.h"
#include <math.h>
#include <string.h>

static const double PUSH_TILES[6] = {
    0.12,   /* level -2 */
    0.44,   /* level -1 */
    1.7,    /* level  0 */
    2.14,   /* level  1 */
    2.96,   /* level  2 */
    3.53    /* level >= 3 */
};

static const double PUSH_TILES_EFFECT[6] = {
    0.085,  /* level -2 */
    0.374,  /* level -1 */
    1.562,  /* level  0 */
    1.987,  /* level  1 */
    2.773,  /* level  2 */
    3.331   /* level >= 3 */
};

static const double PUSH_UNBALANCE[6] = {
    0.2,          /* level -2 (6 frames) */
    0.4,          /* level -1 (12 frames) */
    0.8,          /* level  0 (24 frames) */
    0.9,          /* level  1 (27 frames) */
    32.0 / 30.0,  /* level  2 (32 frames) */
    35.0 / 30.0   /* level >= 3 (35 frames) */
};

static inline double fin_d(double v, double fallback) {
    return isfinite(v) ? v : fallback;
}

int32_t sh_force_level(int32_t strength, double mass) {
    double m = fin_d(mass, 0.0);
    return sh_js_round_i32((double)strength - m);
}

double sh_push_tiles(int32_t level, bool effect) {
    if (level <= -3) return 0.0;
    int32_t clamped = level > 3 ? 3 : level;
    int32_t idx = clamped + 2;
    return effect ? PUSH_TILES_EFFECT[idx] : PUSH_TILES[idx];
}

double sh_push_unbalance(int32_t level) {
    if (level <= -3) return 0.0;
    int32_t clamped = level > 3 ? 3 : level;
    return PUSH_UNBALANCE[clamped + 2];
}

double sh_pull_unbalance(int32_t level) {
    if (level <= -3) return 0.0;
    return level < -1 ? SH_PULL_UNBALANCE_WEAK : SH_PULL_UNBALANCE;
}

bool sh_grid_can_pass(const ShGrid *g, int32_t r, int32_t c, ShMotion motion) {
    if (!g) return false;
    return (motion == SH_MOTION_FLY)
        ? sh_grid_in_rect(g, r, c)
        : sh_grid_ground_passable(g, r, c, false);
}

static void recompute_move_hold(ShUnit *e) {
    double m = 0.0;
    if (e->unbalance_until > m) m = e->unbalance_until;
    if (e->atk_stand_until > m) m = e->atk_stand_until;
    if (e->pause_until > m) m = e->pause_until;
    e->move_hold_until = m;
}

static void unblock_enemy(ShBattle *b, ShUnit *e) {
    if (!b || !e || e->blocked_by < 0 || e->blocked_by >= b->unit_count) return;
    ShUnit *bl = &b->units[e->blocked_by];
    if (bl->ally_idx >= 0 && b->ally_ranges) {
        int16_t *blk = b->ally_ranges[bl->ally_idx].blocking;
        for (int32_t i = 0; i < bl->blocking_count; i++) {
            if (blk[i] == e->slot) {
                for (int32_t j = i; j < bl->blocking_count - 1; j++) {
                    blk[j] = blk[j + 1];
                }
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
}

static void apply_unbalance(ShBattle *b, ShUnit *e, double dur) {
    if (!(dur > 0.0) || !b || !e || !e->alive) return;
    double until = b->time + dur;
    if (!(e->unbalance_until >= until)) e->unbalance_until = until;
    e->atk_stand_until = -INFINITY;
    e->swing_active = false;
    e->swing_target_count = 0;
    recompute_move_hold(e);
}

static double displace_raw(ShBattle *b, ShUnit *e, double dir_x, double dir_y, double distance) {
    double dxv = fin_d(dir_x, 0.0);
    double dyv = fin_d(dir_y, 0.0);
    double len = sh_hypot(dxv, dyv);
    if (!(len > 0.0)) return 0.0;

    double eff = fin_d(distance, 0.0);
    double max_dist = (double)(2 * SH_COLS);
    if (eff > max_dist) eff = max_dist;
    if (!(eff > 0.0)) return 0.0;

    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g) return 0.0;

    double ux = dxv / len;
    double uy = dyv / len;
    double moved = 0.0;
    const double step_len = 0.1;

    while (moved + 1e-9 < eff) {
        double rem = eff - moved;
        double s = step_len < rem ? step_len : rem;
        double nx = e->x + ux * s;
        double ny = e->y + uy * s;
        int32_t r = sh_js_round_i32(ny);
        int32_t c = sh_js_round_i32(nx);
        if (!sh_grid_can_pass(g, r, c, (ShMotion)e->motion)) break;
        e->x = nx;
        e->y = ny;
        moved += s;
    }

    if (moved > 0.0) {
        /* Clamp strictly inside field rect (matching Battle._clampPos) */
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

        /* Unblock enemy */
        unblock_enemy(b, e);

        /* Cut attack stand & active swing */
        e->atk_stand_until = -INFINITY;
        e->swing_active = false;
        e->swing_target_count = 0;
        recompute_move_hold(e);

        /* Invalidate cached route, block-check gen & spatial index */
        if (e->route_idx >= 0 && b->routes) {
            b->routes[e->route_idx].plan_valid = false;
        }
        e->fast_walk_ready = false;
        e->rem_dist_valid = false;
        e->last_block_gen = 0u;
        b->enemy_index_dirty = true;
        b->ws_gen++;
    }
    return moved;
}

static bool is_unit_immune_base(const ShUnit *e, const ShUnitStats *es, const ShUnitBase *ub, ShDisplaceMode mode) {
    if (!e || !e->alive || e->side != SH_SIDE_ENEMY || e->is_boss) return true;
    if (es->flags & (SH_FLAG_NO_DISPLACE | SH_FLAG_UNSTOPPABLE)) return true;
    if (ub) {
        if (ub->immunities & SH_IMMUNE_DISPLACE) return true;
        if (mode == SH_DISPLACE_PUSH && (ub->immunities & SH_IMMUNE_PUSH)) return true;
        if (mode == SH_DISPLACE_PULL && (ub->immunities & SH_IMMUNE_PULL)) return true;
    }
    return false;
}

static bool is_static_body(const ShUnitStats *es, const ShUnitBase *ub, const ShDisplaceOpts *opts) {
    if (opts && opts->static_body) return true;
    if (es && (es->flags & SH_FLAG_STATIC_BODY)) return true;
    if (ub && (ub->immunities & SH_IMMUNE_STATIC_BODY)) return true;
    return false;
}

double sh_push_distance(const ShBattle *b, int32_t dst_slot, int32_t strength, bool effect) {
    if (!b || dst_slot < 0 || dst_slot >= b->unit_count) return 0.0;
    ShUnit *dst = &b->units[dst_slot];
    const ShUnitStats *es = sh_unit_stats(b, dst);
    const ShUnitBase *ub = sh_unit_base_ro(b, dst);
    if (is_unit_immune_base(dst, es, ub, SH_DISPLACE_PUSH)) return 0.0;
    if (is_static_body(es, ub, NULL)) return 0.0;
    return sh_push_tiles(sh_force_level(strength, es->mass_level), effect);
}

double sh_displace_unit(ShBattle *b, int32_t src_slot, int32_t dst_slot, const ShDisplaceOpts *opts) {
    if (!b || !opts || dst_slot < 0 || dst_slot >= b->unit_count) return 0.0;
    ShUnit *dst = &b->units[dst_slot];
    const ShUnit *src = (src_slot >= 0 && src_slot < b->unit_count) ? &b->units[src_slot] : NULL;

    /* Pull guard: enemy already blocked by puller stays in contact (no pull, no unblock) */
    if (opts->mode == SH_DISPLACE_PULL && opts->use_src_as_center &&
        src && src->side == SH_SIDE_ALLY && dst->blocked_by == src_slot) {
        return 0.0;
    }

    const ShUnitStats *es = sh_unit_stats(b, dst);
    const ShUnitBase *ub = sh_unit_base_ro(b, dst);
    if (is_unit_immune_base(dst, es, ub, opts->mode)) return 0.0;

    if (is_static_body(es, ub, opts)) {
        if (opts->mode == SH_DISPLACE_RAW) return 0.0;
        int32_t level = sh_force_level(opts->strength, es->mass_level);
        if (level >= -2) {
            if (opts->mode == SH_DISPLACE_PULL) {
                double hold = sh_pull_unbalance(level);
                if (hold < SH_UNBALANCE_MIN) hold = SH_UNBALANCE_MIN;
                apply_unbalance(b, dst, hold);
            } else {
                apply_unbalance(b, dst, SH_UNBALANCE_MIN);
            }
        }
        return 0.0;
    }

    if (opts->mode == SH_DISPLACE_RAW) {
        double moved = displace_raw(b, dst, opts->dir_x, opts->dir_y, opts->raw_distance);
        if (opts->raw_dur > 0.0) {
            apply_unbalance(b, dst, moved > 0.0 ? opts->raw_dur : SH_UNBALANCE_MIN);
        }
        return moved;
    }

    if (opts->mode == SH_DISPLACE_PUSH) {
        int32_t level = sh_force_level(opts->strength, es->mass_level);
        bool has_from = opts->has_from || (src != NULL);
        double fx0 = opts->has_from ? fin_d(opts->from_x, dst->x)
                   : (src ? fin_d(src->x, dst->x) : dst->x);
        double fy0 = opts->has_from ? fin_d(opts->from_y, dst->y)
                   : (src ? fin_d(src->y, dst->y) : dst->y);

        double vx = dst->x - fx0;
        double vy = dst->y - fy0;
        double d = sh_hypot(vx, vy);

        double ux = 0.0, uy = 0.0;
        double dir_x = opts->has_dir ? fin_d(opts->dir_x, 0.0) : 0.0;
        double dir_y = opts->has_dir ? fin_d(opts->dir_y, 0.0) : 0.0;
        double dl = sh_hypot(dir_x, dir_y);

        if (dl > 0.0) {
            ux = dir_x / dl;
            uy = dir_y / dl;
            if (has_from && !opts->fixed &&
                (d < SH_PUSH_DIRECTIONAL_MIN_DIST ||
                 (!opts->fixed_angle && (vx * ux + vy * uy) < d * SH_SQRT1_2))) {
                level -= 2;
                if (d > 1e-6) {
                    ux = vx / d;
                    uy = vy / d;
                }
            }
        } else if (d > 1e-6) {
            ux = vx / d;
            uy = vy / d;
        } else if (!opts->inward && src) {
            int32_t fdr = 0, fdc = 1;
            sh_dir_vec((ShDir)src->dir, &fdr, &fdc);
            ux = (double)fdc;
            uy = (double)fdr;
        } else {
            return 0.0;
        }

        double dist = sh_push_tiles(level, opts->effect);
        if (opts->inward && !(dl > 0.0)) {
            ux = -ux;
            uy = -uy;
            double cap = d - SH_PULL_STOP_RADIUS;
            if (cap < 0.0) cap = 0.0;
            if (dist > cap) dist = cap;
        }

        double hold = sh_push_unbalance(level);
        double moved = displace_raw(b, dst, ux, uy, dist);
        if (hold > 0.0) {
            apply_unbalance(b, dst, moved > 0.0 ? hold : SH_UNBALANCE_MIN);
        }
        return moved;
    }

    /* SH_DISPLACE_PULL */
    if (!opts->has_to && !src) return 0.0;
    int32_t level = sh_force_level(opts->strength, es->mass_level);
    double hold = sh_pull_unbalance(level);
    if (!(hold > 0.0)) return 0.0;

    double tx = opts->has_to ? fin_d(opts->to_x, dst->x) : fin_d(src->x, dst->x);
    double ty = opts->has_to ? fin_d(opts->to_y, dst->y) : fin_d(src->y, dst->y);
    double dx = tx - dst->x;
    double dy = ty - dst->y;
    double d0 = sh_hypot(dx, dy);
    if (!(d0 > 1e-6)) {
        apply_unbalance(b, dst, hold);
        return 0.0;
    }

    double ux = dx / d0;
    double uy = dy / d0;
    double full = d0;

    double cx = opts->has_center ? fin_d(opts->center_x, tx)
              : (opts->use_src_as_center && src ? fin_d(src->x, tx) : tx);
    double cy = opts->has_center ? fin_d(opts->center_y, ty)
              : (opts->use_src_as_center && src ? fin_d(src->y, ty) : ty);
    double r = opts->has_stop_radius ? fin_d(opts->stop_radius, 0.0) : SH_PULL_STOP_RADIUS;
    if (r < 0.0) r = 0.0;

    double wx = dst->x - cx;
    double wy = dst->y - cy;
    double wu = wx * ux + wy * uy;
    double w2 = wx * wx + wy * wy;
    if (w2 <= r * r) {
        full = 0.0;
    } else {
        double disc = wu * wu - w2 + r * r;
        if (disc >= 0.0) {
            double t = -wu - sqrt(disc);
            if (t >= 0.0 && t < full) full = t;
        }
    }

    double dist;
    if (level >= 0) {
        dist = full;
    } else if (level == -1) {
        double weak = SH_PULL_WEAK_SHARE * d0;
        dist = full < weak ? full : weak;
    } else {
        dist = full < SH_PULL_CRAWL ? full : SH_PULL_CRAWL;
    }

    double moved = (dist > 1e-6) ? displace_raw(b, dst, ux, uy, dist) : 0.0;
    apply_unbalance(b, dst, hold);
    return moved;
}

double sh_push_unit(ShBattle *b, int32_t src_slot, int32_t dst_slot,
                    int32_t strength, bool directional, bool effect) {
    ShDisplaceOpts opts;
    memset(&opts, 0, sizeof(opts));
    opts.mode = SH_DISPLACE_PUSH;
    opts.strength = strength;
    opts.effect = effect;
    opts.keep_facing = true;
    if (directional && b && src_slot >= 0 && src_slot < b->unit_count) {
        int32_t fdr = 0, fdc = 1;
        sh_dir_vec((ShDir)b->units[src_slot].dir, &fdr, &fdc);
        opts.has_dir = true;
        opts.dir_x = (double)fdc;
        opts.dir_y = (double)fdr;
    }
    return sh_displace_unit(b, src_slot, dst_slot, &opts);
}

double sh_pull_unit(ShBattle *b, int32_t src_slot, int32_t dst_slot,
                    int32_t strength, double to_x, double to_y) {
    ShDisplaceOpts opts;
    memset(&opts, 0, sizeof(opts));
    opts.mode = SH_DISPLACE_PULL;
    opts.strength = strength;
    opts.has_to = true;
    opts.to_x = to_x;
    opts.to_y = to_y;
    opts.keep_facing = true;
    return sh_displace_unit(b, src_slot, dst_slot, &opts);
}

double sh_pull_to_front(ShBattle *b, int32_t src_slot, int32_t dst_slot, int32_t strength) {
    if (!b || src_slot < 0 || src_slot >= b->unit_count) return 0.0;
    const ShUnit *src = &b->units[src_slot];
    int32_t fdr = 0, fdc = 1;
    sh_dir_vec((ShDir)src->dir, &fdr, &fdc);

    ShDisplaceOpts opts;
    memset(&opts, 0, sizeof(opts));
    opts.mode = SH_DISPLACE_PULL;
    opts.strength = strength;
    opts.has_to = true;
    opts.to_x = src->x + (double)fdc * SH_PULL_ORIGIN;
    opts.to_y = src->y + (double)fdr * SH_PULL_ORIGIN;
    opts.has_center = true;
    opts.center_x = src->x;
    opts.center_y = src->y;
    opts.use_src_as_center = true;
    opts.has_stop_radius = true;
    opts.stop_radius = SH_PULL_STOP_RADIUS;
    opts.keep_facing = true;
    return sh_displace_unit(b, src_slot, dst_slot, &opts);
}
