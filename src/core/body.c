/* src/core/body.c — Exact unit body & collider geometry (port of server/sim/body.js) */

#include "stronghold/sh_sim.h"
#include <math.h>

static inline int32_t pos_key(const ShUnit *u) {
    int32_t r = (int32_t)sh_round_half_even(u->y);
    int32_t c = (int32_t)sh_round_half_even(u->x);
    return (r < 0 || r >= SH_ROWS || c < 0 || c >= SH_COLS) ? -1 : (r * SH_COLS + c);
}

int32_t sh_body_keys(const ShUnit *u, int32_t *out_keys, int32_t max_keys) {
    if (!u || max_keys <= 0) return 0;
    if (!u->hit_area.active) {
        int32_t k = pos_key(u);
        if (k < 0) return 0;
        out_keys[0] = k;
        return 1;
    }
    double cx = u->x + u->hit_area.dx;
    double cy = u->y + u->hit_area.dy;
    double x0 = cx - u->hit_area.w * 0.5, x1 = cx + u->hit_area.w * 0.5;
    double y0 = cy - u->hit_area.h * 0.5, y1 = cy + u->hit_area.h * 0.5;
    int32_t r0 = (int32_t)floor(y0 + 0.5 + 1e-9);
    int32_t r1 = (int32_t)ceil(y1 - 0.5 - 1e-9);
    int32_t c0 = (int32_t)floor(x0 + 0.5 + 1e-9);
    int32_t c1 = (int32_t)ceil(x1 - 0.5 - 1e-9);
    if (r0 < 0) r0 = 0;
    if (r1 >= SH_ROWS) r1 = SH_ROWS - 1;
    if (c0 < 0) c0 = 0;
    if (c1 >= SH_COLS) c1 = SH_COLS - 1;
    int32_t n = 0;
    for (int32_t r = r0; r <= r1; r++) {
        for (int32_t c = c0; c <= c1; c++) {
            if (n < max_keys) out_keys[n++] = r * SH_COLS + c;
        }
    }
    return n;
}

int32_t sh_collider_keys(const ShUnit *u, int32_t *out_keys, int32_t max_keys) {
    if (!u || max_keys <= 0) return 0;
    if (u->hit_area.active || u->side == SH_SIDE_ALLY) {
        return sh_body_keys(u, out_keys, max_keys);
    }
    const double rho = SH_ENEMY_COLLIDER_RADIUS;
    const double rho2 = rho * rho;
    const double x = u->x, y = u->y;
    int32_t r0 = (int32_t)floor(y - rho + 0.5 + 1e-9);
    int32_t r1 = (int32_t)ceil(y + rho - 0.5 - 1e-9);
    int32_t c0 = (int32_t)floor(x - rho + 0.5 + 1e-9);
    int32_t c1 = (int32_t)ceil(x + rho - 0.5 - 1e-9);
    if (r0 < 0) r0 = 0;
    if (r1 >= SH_ROWS) r1 = SH_ROWS - 1;
    if (c0 < 0) c0 = 0;
    if (c1 >= SH_COLS) c1 = SH_COLS - 1;
    int32_t n = 0;
    for (int32_t r = r0; r <= r1; r++) {
        double dy = y < (double)r - 0.5 ? (double)r - 0.5 - y : (y > (double)r + 0.5 ? y - (double)r - 0.5 : 0.0);
        for (int32_t c = c0; c <= c1; c++) {
            double dx = x < (double)c - 0.5 ? (double)c - 0.5 - x : (x > (double)c + 0.5 ? x - (double)c - 0.5 : 0.0);
            if (dx > 0.0 && dy > 0.0 && dx * dx + dy * dy >= rho2) continue;
            if (n < max_keys) out_keys[n++] = r * SH_COLS + c;
        }
    }
    return n;
}

bool sh_body_on_tile(const ShUnit *u, int32_t r, int32_t c) {
    if (!u) return false;
    if (!u->hit_area.active) {
        return (int32_t)sh_round_half_even(u->y) == r && (int32_t)sh_round_half_even(u->x) == c;
    }
    double cx = u->x + u->hit_area.dx, cy = u->y + u->hit_area.dy;
    double x0 = cx - u->hit_area.w * 0.5, x1 = cx + u->hit_area.w * 0.5;
    double y0 = cy - u->hit_area.h * 0.5, y1 = cy + u->hit_area.h * 0.5;
    return (double)c + 0.5 > x0 + 1e-9 && (double)c - 0.5 < x1 - 1e-9 &&
           (double)r + 0.5 > y0 + 1e-9 && (double)r - 0.5 < y1 - 1e-9;
}

double sh_body_dist(const ShUnit *u, double x, double y) {
    if (!u) return INFINITY;
    if (!u->hit_area.active) return sh_hypot(u->x - x, u->y - y);
    double cx = u->x + u->hit_area.dx, cy = u->y + u->hit_area.dy;
    double x0 = cx - u->hit_area.w * 0.5, x1 = cx + u->hit_area.w * 0.5;
    double y0 = cy - u->hit_area.h * 0.5, y1 = cy + u->hit_area.h * 0.5;
    double dx = x < x0 ? x0 - x : (x > x1 ? x - x1 : 0.0);
    double dy = y < y0 ? y0 - y : (y > y1 ? y - y1 : 0.0);
    return sh_hypot(dx, dy);
}
