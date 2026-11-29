/* src/core/grid.c — Exact field grid, directions, SPFA flow fields & pathing
 * (bit-exact port of server/sim/grid.js, server/sim/dir.js, and targeting.js absoluteRangeKeys) */

#include "stronghold/sh_grid.h"
#include "stronghold/sh_detmath.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static const int32_t FOUR_WAYS[4][2] = { { 1, 0 }, { 0, 1 }, { -1, 0 }, { 0, -1 } };
static const int32_t FOUR_OFF[4] = { SH_COLS, 1, -SH_COLS, -1 };

static uint8_t TILE_R[SH_TILES];
static uint8_t TILE_C[SH_TILES];
static bool TILE_LUT_INIT = false;

static void init_tile_lut(void) {
    if (TILE_LUT_INIT) return;
    for (int32_t r = 0; r < SH_ROWS; r++) {
        for (int32_t c = 0; c < SH_COLS; c++) {
            int32_t k = r * SH_COLS + c;
            TILE_R[k] = (uint8_t)r;
            TILE_C[k] = (uint8_t)c;
        }
    }
    TILE_LUT_INIT = true;
}

/* =========================================================================
 * Direction helpers (server/sim/dir.js)
 * ========================================================================= */

void sh_dir_vec(ShDir dir, int32_t *dr, int32_t *dc) {
    switch (dir) {
        case SH_DIR_UP:    *dr =  1; *dc =  0; break;
        case SH_DIR_DOWN:  *dr = -1; *dc =  0; break;
        case SH_DIR_LEFT:  *dr =  0; *dc = -1; break;
        default:           *dr =  0; *dc =  1; break;
    }
}

void sh_rotate_offset(int32_t dr, int32_t dc, ShDir dir, int32_t *out_r, int32_t *out_c) {
    switch (dir) {
        case SH_DIR_UP:    *out_r =  dc; *out_c = -dr; break;
        case SH_DIR_LEFT:  *out_r = -dr; *out_c = -dc; break;
        case SH_DIR_DOWN:  *out_r = -dc; *out_c =  dr; break;
        default:           *out_r =  dr; *out_c =  dc; break;
    }
}

void sh_to_local(int32_t ar, int32_t ac, ShDir dir, int32_t *out_r, int32_t *out_c) {
    switch (dir) {
        case SH_DIR_UP:    *out_r = -ac; *out_c =  ar; break;
        case SH_DIR_LEFT:  *out_r = -ar; *out_c = -ac; break;
        case SH_DIR_DOWN:  *out_r =  ac; *out_c = -ar; break;
        default:           *out_r =  ar; *out_c =  ac; break;
    }
}

ShDir sh_mirror_dir(ShDir dir) {
    if (dir == SH_DIR_RIGHT) return SH_DIR_LEFT;
    if (dir == SH_DIR_LEFT) return SH_DIR_RIGHT;
    return dir;
}

ShDir sh_opposite_dir(ShDir dir) {
    switch (dir) {
        case SH_DIR_UP:    return SH_DIR_DOWN;
        case SH_DIR_DOWN:  return SH_DIR_UP;
        case SH_DIR_RIGHT: return SH_DIR_LEFT;
        default:           return SH_DIR_RIGHT;
    }
}

ShDir sh_dir_from_delta(double d_row, double d_col, ShDir fallback) {
    double r = isfinite(d_row) ? d_row : 0.0;
    double c = isfinite(d_col) ? d_col : 0.0;
    if (r == 0.0 && c == 0.0) return fallback;
    if (fabs(c) >= fabs(r)) return c > 0.0 ? SH_DIR_RIGHT : SH_DIR_LEFT;
    return r > 0.0 ? SH_DIR_UP : SH_DIR_DOWN;
}

/* =========================================================================
 * Default glyph table (server/sim/grid.js DEFAULT_LEGEND)
 * ========================================================================= */

static ShTile default_tile_for_glyph(char glyph) {
    ShTile t = { SH_HEIGHT_LOW, SH_BUILD_NONE, SH_PASS_ALL, SH_TERRAIN_NONE, SH_SPECIAL_NONE, (uint8_t)glyph };
    switch (glyph) {
        case '#': t.height = SH_HEIGHT_HIGH; t.build = SH_BUILD_NONE;   t.pass = SH_PASS_FLY;  break;
        case 'X': t.height = SH_HEIGHT_HIGH; t.build = SH_BUILD_NONE;   t.pass = SH_PASS_NONE; break;
        case 'r': t.height = SH_HEIGHT_LOW;  t.build = SH_BUILD_ALL;    t.pass = SH_PASS_ALL;  break;
        case 'R': t.height = SH_HEIGHT_LOW;  t.build = SH_BUILD_NONE;   t.pass = SH_PASS_ALL;  break;
        case 'f':
        case 'p': t.height = SH_HEIGHT_LOW;  t.build = SH_BUILD_NONE;   t.pass = SH_PASS_ALL;  break;
        case 'h': t.height = SH_HEIGHT_HIGH; t.build = SH_BUILD_RANGED; t.pass = SH_PASS_FLY;  break;
        case 'b': t.height = SH_HEIGHT_LOW;  t.build = SH_BUILD_ALL;    t.pass = SH_PASS_FLY;  break;
        case 'a':
        case 'A': t.height = SH_HEIGHT_HIGH; t.build = SH_BUILD_NONE;   t.pass = SH_PASS_FLY;  break;
        case 'S': t.height = SH_HEIGHT_LOW;  t.build = SH_BUILD_NONE;   t.pass = SH_PASS_ALL;  t.special = SH_SPECIAL_START;  break;
        case 'E': t.height = SH_HEIGHT_LOW;  t.build = SH_BUILD_NONE;   t.pass = SH_PASS_ALL;  t.special = SH_SPECIAL_END;    break;
        case 'I': t.height = SH_HEIGHT_LOW;  t.build = SH_BUILD_NONE;   t.pass = SH_PASS_ALL;  t.special = SH_SPECIAL_TELIN;  break;
        case 'O': t.height = SH_HEIGHT_LOW;  t.build = SH_BUILD_NONE;   t.pass = SH_PASS_ALL;  t.special = SH_SPECIAL_TELOUT; break;
        case 'm': t.height = SH_HEIGHT_LOW;  t.build = SH_BUILD_ALL;    t.pass = SH_PASS_ALL;  t.terrain = SH_TERRAIN_MIRE;      break;
        case 'g': t.height = SH_HEIGHT_LOW;  t.build = SH_BUILD_ALL;    t.pass = SH_PASS_ALL;  t.terrain = SH_TERRAIN_SMOG;      break;
        case 'd': t.height = SH_HEIGHT_LOW;  t.build = SH_BUILD_NONE;   t.pass = SH_PASS_ALL;  t.terrain = SH_TERRAIN_DEEPSEA;   break;
        case 'i': t.height = SH_HEIGHT_LOW;  t.build = SH_BUILD_ALL;    t.pass = SH_PASS_ALL;  t.terrain = SH_TERRAIN_INFECTION; break;
        case 'z': t.height = SH_HEIGHT_LOW;  t.build = SH_BUILD_ALL;    t.pass = SH_PASS_ALL;  t.terrain = SH_TERRAIN_SPEEDUP;   break;
        case 'w': t.height = SH_HEIGHT_LOW;  t.build = SH_BUILD_ALL;    t.pass = SH_PASS_ALL;  t.terrain = SH_TERRAIN_DUEL_GRASS; break;
        default: break;
    }
    return t;
}

static inline bool tile_is_blockable(const ShTile *t) {
    return t->height == SH_HEIGHT_LOW && (t->build == SH_BUILD_ALL || t->build == SH_BUILD_MELEE);
}

void sh_grid_init(ShGrid *g, ShRect rect) {
    init_tile_lut();
    g->rect = rect;
    memset(g->obstacle, 0, sizeof(g->obstacle));
    g->version = 0;
    g->cache_count = 0;
    g->cache_cap = 0;
    g->cache_fields = NULL;
    ShTile empty = { SH_HEIGHT_HIGH, SH_BUILD_NONE, SH_PASS_NONE, SH_TERRAIN_NONE, SH_SPECIAL_NONE, 'X' };
    for (int32_t k = 0; k < SH_TILES; k++) g->tiles[k] = empty;
    sh_grid_finalize_tiles(g);
}

void sh_grid_free(ShGrid *g) {
    if (!g) return;
    free(g->cache_fields);
    g->cache_fields = NULL;
    g->cache_count = 0;
    g->cache_cap = 0;
}

void sh_grid_set_tile(ShGrid *g, int32_t r, int32_t c, ShTile tile) {
    if (!sh_grid_in_bounds(r, c)) return;
    int32_t k = r * SH_COLS + c;
    g->tiles[k] = tile;
    g->unblockable[k] = (tile.pass == SH_PASS_ALL && !tile_is_blockable(&tile)) ? 1u : 0u;
    g->deep_water[k] = (tile.pass == SH_PASS_ALL && tile.terrain == SH_TERRAIN_DEEPSEA) ? 1u : 0u;
}

void sh_grid_load_default_rows(ShGrid *g, const char *const *rows, int32_t num_rows) {
    ShTile empty = { SH_HEIGHT_HIGH, SH_BUILD_NONE, SH_PASS_NONE, SH_TERRAIN_NONE, SH_SPECIAL_NONE, 'X' };
    for (int32_t r = 0; r < SH_ROWS; r++) {
        const char *line = (rows && r < num_rows && rows[r]) ? rows[r] : "";
        size_t len = strlen(line);
        for (int32_t c = 0; c < SH_COLS; c++) {
            g->tiles[r * SH_COLS + c] = ((size_t)c < len) ? default_tile_for_glyph(line[c]) : empty;
        }
    }
    sh_grid_finalize_tiles(g);
}

void sh_grid_finalize_tiles(ShGrid *g) {
    for (int32_t k = 0; k < SH_TILES; k++) {
        const ShTile *t = &g->tiles[k];
        g->unblockable[k] = (t->pass == SH_PASS_ALL && !tile_is_blockable(t)) ? 1u : 0u;
        g->deep_water[k] = (t->pass == SH_PASS_ALL && t->terrain == SH_TERRAIN_DEEPSEA) ? 1u : 0u;
    }
    g->version++;
    g->cache_count = 0;
}

void sh_grid_set_obstacle(ShGrid *g, int32_t r, int32_t c, bool on, bool is_crate) {
    if (!sh_grid_in_bounds(r, c)) return;
    int32_t k = r * SH_COLS + c;
    uint8_t bit = is_crate ? SH_OB_CRATE : SH_OB_BLOCK;
    uint8_t v = on ? (uint8_t)(g->obstacle[k] | bit) : (uint8_t)(g->obstacle[k] & ~bit);
    if (g->obstacle[k] == v) return;
    g->obstacle[k] = v;
    g->version++;
    g->cache_count = 0;
}

bool sh_grid_in_bounds(int32_t r, int32_t c) {
    return r >= 0 && r < SH_ROWS && c >= 0 && c < SH_COLS;
}

bool sh_grid_in_rect(const ShGrid *g, int32_t r, int32_t c) {
    return r >= g->rect.r0 && r <= g->rect.r1 && c >= g->rect.c0 && c <= g->rect.c1;
}

bool sh_grid_ground_passable(const ShGrid *g, int32_t r, int32_t c, bool ignore_obstacles) {
    if (!sh_grid_in_rect(g, r, c)) return false;
    int32_t k = r * SH_COLS + c;
    if (g->tiles[k].pass != SH_PASS_ALL) return false;
    return ignore_obstacles || g->obstacle[k] == 0u;
}

bool sh_grid_walkable(const ShGrid *g, int32_t r, int32_t c, bool ignore_obstacles) {
    if (!sh_grid_in_rect(g, r, c)) return false;
    int32_t k = r * SH_COLS + c;
    if (g->tiles[k].pass != SH_PASS_ALL) return false;
    return ignore_obstacles || !(g->obstacle[k] & SH_OB_BLOCK);
}

bool sh_grid_fly_passable(const ShGrid *g, int32_t r, int32_t c) {
    if (!sh_grid_in_rect(g, r, c) || !sh_grid_in_bounds(r, c)) return false;
    return g->tiles[r * SH_COLS + c].pass != SH_PASS_NONE;
}

bool sh_grid_can_stand(const ShGrid *g, int32_t r, int32_t c, bool ranged) {
    if (!sh_grid_in_bounds(r, c)) return false;
    int32_t k = r * SH_COLS + c;
    const ShTile *t = &g->tiles[k];
    if (t->build == SH_BUILD_NONE) return false;
    if (ranged) {
        return t->build == SH_BUILD_ALL || t->build == SH_BUILD_RANGED ||
               (t->height == SH_HEIGHT_LOW && t->build == SH_BUILD_MELEE);
    }
    if (g->obstacle[k] & SH_OB_BLOCK) return false;
    return tile_is_blockable(t);
}

bool sh_grid_blockable(const ShGrid *g, int32_t r, int32_t c) {
    if (!sh_grid_in_bounds(r, c)) return false;
    return tile_is_blockable(&g->tiles[r * SH_COLS + c]);
}

/* =========================================================================
 * Official SPFA Flow Field + Preference Smoothing (server/sim/grid.js)
 * ========================================================================= */

static void run_spfa(const ShGrid *g, const uint8_t walk_ok[SH_TILES], int32_t dest, bool ignore,
                     const uint8_t *penalty,
                     int32_t dist[SH_TILES], int16_t parent[SH_TILES], int16_t pen[SH_TILES]) {
    uint8_t in_q[SH_TILES];
    int16_t q[1024]; /* power-of-2 ring buffer: zero memmove */
    const int32_t r0 = g->rect.r0, r1 = g->rect.r1, c0 = g->rect.c0, c1 = g->rect.c1;

    for (int32_t i = 0; i < SH_TILES; i++) {
        dist[i] = -1;
        parent[i] = -1;
        pen[i] = 0;
        in_q[i] = 0;
    }

    uint32_t qh = 0, qt = 0;
    dist[dest] = 0;
    q[qt++ & 1023u] = (int16_t)dest;
    in_q[dest] = 1;

    while (qh != qt) {
        int32_t cur = q[qh++ & 1023u];
        in_q[cur] = 0;
        int32_t r = TILE_R[cur];
        int32_t c = TILE_C[cur];
        int32_t dcur = dist[cur];
        int16_t pcur = pen[cur];
        for (int32_t i = 0; i < 4; i++) {
            int32_t nr = r + FOUR_WAYS[i][0];
            int32_t nc = c + FOUR_WAYS[i][1];
            if (nr < r0 || nr > r1 || nc < c0 || nc > c1) continue;
            int32_t nb = cur + FOUR_OFF[i];
            if (!walk_ok[nb]) continue;
            int32_t step_cost = (!ignore && (g->obstacle[nb] & SH_OB_CRATE)) ? SH_OBSTACLE_COST : 1;
            int32_t nd = dcur + step_cost;
            int16_t np = penalty ? (int16_t)(pcur + (int16_t)penalty[nb]) : 0;
            if (dist[nb] < 0 || nd < dist[nb] || (nd == dist[nb] && np < pen[nb])) {
                dist[nb] = nd;
                pen[nb] = np;
                parent[nb] = (int16_t)cur;
                if (!in_q[nb]) {
                    q[qt++ & 1023u] = (int16_t)nb;
                    in_q[nb] = 1;
                }
            }
        }
    }
}

typedef struct RayCtx {
    const uint8_t *ray_ok;
    const uint8_t *unblockable;
    bool use_pref;
    const int32_t *dist;
    const int16_t *on_chain;
    int32_t from;
    int32_t to;
} RayCtx;

static inline bool ray_clear_k(const RayCtx *ctx, int32_t k) {
    if (!ctx->ray_ok[k]) return false;
    if (!ctx->use_pref) return true;
    return !ctx->unblockable[k] || (ctx->on_chain[k] == ctx->from && ctx->dist[k] >= ctx->dist[ctx->to]);
}

static bool bresenham_clear(int32_t a, int32_t b, const RayCtx *ctx) {
    int32_t r = TILE_R[a], c = TILE_C[a];
    int32_t r1 = TILE_R[b], c1 = TILE_C[b];
    int32_t dr = abs(r1 - r), dc = abs(c1 - c);
    int32_t sr = r1 > r ? 1 : -1, sc = c1 > c ? 1 : -1;
    int32_t err = dc - dr;
    if (!ray_clear_k(ctx, a)) return false;
    while (r != r1 || c != c1) {
        int32_t e2 = 2 * err;
        int32_t nr = r, nc = c;
        if (e2 > -dr) { err -= dr; nc += sc; }
        if (e2 < dc)  { err += dc; nr += sr; }
        if (nr != r && nc != c && !(ray_clear_k(ctx, nr * SH_COLS + c) && ray_clear_k(ctx, r * SH_COLS + nc))) return false;
        r = nr; c = nc;
        if (!ray_clear_k(ctx, r * SH_COLS + c)) return false;
    }
    return true;
}

static bool segment_clear(int32_t a, int32_t b, const RayCtx *ctx) {
    int32_t r = TILE_R[a], c = TILE_C[a];
    int32_t r1 = TILE_R[b], c1 = TILE_C[b];
    if (r != r1 && c != c1) return false;
    int32_t sr = (r1 > r) - (r1 < r);
    int32_t sc = (c1 > c) - (c1 < c);
    if (!ray_clear_k(ctx, a)) return false;
    while (r != r1 || c != c1) {
        r += sr; c += sc;
        if (!ray_clear_k(ctx, r * SH_COLS + c)) return false;
    }
    return true;
}

static void smooth_chains(const int16_t parent[SH_TILES], const int32_t dist[SH_TILES],
                          bool allow_diagonal, RayCtx *ctx, int16_t on_chain[SH_TILES],
                          int16_t next_out[SH_TILES]) {
    memcpy(next_out, parent, SH_TILES * sizeof(int16_t));
    for (int32_t n = 0; n < SH_TILES; n++) {
        if (dist[n] < 0 || next_out[n] < 0) continue;
        if (ctx->use_pref) {
            int32_t x = n, guard = SH_TILES;
            while (x >= 0 && guard-- > 0) {
                on_chain[x] = (int16_t)n;
                x = parent[x];
            }
        }
        int32_t b = next_out[n];
        while (next_out[b] >= 0) {
            ctx->from = n;
            ctx->to = next_out[b];
            bool ok = allow_diagonal ? bresenham_clear(n, next_out[b], ctx)
                                     : segment_clear(n, next_out[b], ctx);
            if (!ok) break;
            b = next_out[b];
        }
        next_out[n] = (int16_t)b;
    }
}

static bool on_segment(int32_t a, int32_t b, int32_t c) {
    int32_t ar = TILE_R[a], ac = TILE_C[a];
    int32_t br = TILE_R[b], bc = TILE_C[b];
    int32_t cr = TILE_R[c], cc = TILE_C[c];
    return (br - ar) * (cc - ac) == (bc - ac) * (cr - ar) &&
           (br - ar) * (cr - br) + (bc - ac) * (cc - bc) > 0;
}

static int32_t cross_tiles_sum(int32_t a, int32_t b, const uint8_t arr[SH_TILES]) {
    int32_t r = TILE_R[a], c = TILE_C[a];
    int32_t r1 = TILE_R[b], c1 = TILE_C[b];
    int32_t dy = abs(r1 - r), dx = abs(c1 - c);
    int32_t sr = r1 > r ? 1 : -1, sc = c1 > c ? 1 : -1;
    int32_t sum = 0;
    int32_t kx = 1, ky = 1;
    while (r != r1 || c != c1) {
        bool has_x = (kx <= dx);
        bool has_y = (ky <= dy);
        int64_t tx = has_x ? (int64_t)(2 * kx - 1) * (int64_t)dy : INT64_MAX;
        int64_t ty = has_y ? (int64_t)(2 * ky - 1) * (int64_t)dx : INT64_MAX;
        if (tx == ty) { c += sc; r += sr; kx++; ky++; }
        else if (tx < ty) { c += sc; kx++; }
        else { r += sr; ky++; }
        sum += (int32_t)arr[r * SH_COLS + c];
    }
    return sum;
}

static void build_flow_field(const ShGrid *g, int32_t er, int32_t ec,
                             bool allow_diagonal, bool ignore, ShFlowField *f) {
    init_tile_lut();
    f->version = g->version;
    f->allow_diagonal = allow_diagonal;
    f->ignore_obstacles = ignore;
    f->len_init = false;

    if (!sh_grid_in_bounds(er, ec)) {
        f->dest = -1;
        for (int32_t i = 0; i < SH_TILES; i++) {
            f->dist[i] = -1;
            f->parent[i] = -1;
            f->pen[i] = 0;
            f->next[i] = -1;
            f->official[i] = -1;
            f->cost[i] = 0;
            f->deep[i] = 0;
        }
        return;
    }

    int32_t dest = er * SH_COLS + ec;
    f->dest = dest;

    /* Precompute flat walk_ok / ray_ok tables once per build (zero bounds/struct checks in inner SPFA/Bresenham) */
    uint8_t walk_ok[SH_TILES];
    uint8_t ray_ok[SH_TILES];
    memset(walk_ok, 0, sizeof(walk_ok));
    memset(ray_ok, 0, sizeof(ray_ok));
    for (int32_t r = g->rect.r0; r <= g->rect.r1; r++) {
        int32_t base = r * SH_COLS;
        for (int32_t c = g->rect.c0; c <= g->rect.c1; c++) {
            int32_t k = base + c;
            if (g->tiles[k].pass != SH_PASS_ALL) continue;
            uint8_t ob = g->obstacle[k];
            if (ignore || !(ob & SH_OB_BLOCK)) {
                walk_ok[k] = 1u;
                if (ignore || !(ob & SH_OB_CRATE)) ray_ok[k] = 1u;
            }
        }
    }

    int32_t off_dist[SH_TILES];
    int16_t off_parent[SH_TILES], off_pen[SH_TILES];
    run_spfa(g, walk_ok, dest, ignore, NULL, off_dist, off_parent, off_pen);
    run_spfa(g, walk_ok, dest, ignore, g->unblockable, f->dist, f->parent, f->pen);

    int16_t on_chain[SH_TILES];
    for (int32_t i = 0; i < SH_TILES; i++) on_chain[i] = -1;

    RayCtx ctx_o = { ray_ok, g->unblockable, false, f->dist, on_chain, -1, -1 };
    smooth_chains(off_parent, f->dist, allow_diagonal, &ctx_o, on_chain, f->official);

    int16_t next_p[SH_TILES];
    RayCtx ctx_p = { ray_ok, g->unblockable, true, f->dist, on_chain, -1, -1 };
    smooth_chains(f->parent, f->dist, allow_diagonal, &ctx_p, on_chain, next_p);

    int16_t order[SH_TILES];
    int32_t ord_n = 0;
    for (int32_t k = 0; k < SH_TILES; k++) {
        if (f->dist[k] >= 0) order[ord_n++] = (int16_t)k;
    }
    for (int32_t i = 1; i < ord_n; i++) {
        int16_t key = order[i];
        int32_t dk = f->dist[key];
        int32_t j = i - 1;
        while (j >= 0 && (f->dist[order[j]] > dk || (f->dist[order[j]] == dk && order[j] > key))) {
            order[j + 1] = order[j];
            j--;
        }
        order[j + 1] = key;
    }

    for (int32_t i = 0; i < SH_TILES; i++) {
        f->next[i] = -1;
        f->cost[i] = 0;
        f->deep[i] = 0;
    }

    for (int32_t i = 0; i < ord_n; i++) {
        int32_t k = order[i];
        int32_t o = f->official[k];
        int32_t p = next_p[k];
        if (o < 0) continue;
        int32_t use = o;
        int32_t best = cross_tiles_sum(k, o, g->unblockable) + f->cost[o];
        int32_t best_wet = cross_tiles_sum(k, o, g->deep_water) + f->deep[o];
        if (p >= 0 && p != o) {
            int32_t cp = cross_tiles_sum(k, p, g->unblockable) + f->cost[p];
            int32_t wp = cross_tiles_sum(k, p, g->deep_water) + f->deep[p];
            if (wp <= best_wet && (cp < best || (cp == best && f->next[o] == p && on_segment(k, o, p)))) {
                use = p;
                best = cp;
                best_wet = wp;
            }
        }
        f->next[k] = (int16_t)use;
        f->cost[k] = (int16_t)best;
        f->deep[k] = (int16_t)best_wet;
    }
}

ShFlowField *sh_grid_flow_field(ShGrid *g, int32_t er, int32_t ec, bool allow_diagonal, bool ignore_obstacles) {
    int32_t key = ((er * SH_COLS + ec) << 2) | ((allow_diagonal ? 1 : 0) << 1) | (ignore_obstacles ? 1 : 0);
    if (!sh_grid_in_bounds(er, ec)) {
        key = -1 - ((er & 0xff) << 10) - ((ec & 0xff) << 2) - ((allow_diagonal ? 1 : 0) << 1) - (ignore_obstacles ? 1 : 0);
    }
    for (int32_t i = 0; i < g->cache_count; i++) {
        if (g->cache_keys[i] == key) return &g->cache_fields[i];
    }
    int32_t slot;
    if (g->cache_count >= SH_FIELD_CACHE_MAX) {
        memmove(&g->cache_keys[0], &g->cache_keys[1], (SH_FIELD_CACHE_MAX - 1) * sizeof(int32_t));
        memmove(&g->cache_fields[0], &g->cache_fields[1], (SH_FIELD_CACHE_MAX - 1) * sizeof(ShFlowField));
        slot = SH_FIELD_CACHE_MAX - 1;
    } else {
        if (g->cache_count >= g->cache_cap) {
            int32_t ncap = g->cache_cap ? g->cache_cap * 2 : 4;
            if (ncap > SH_FIELD_CACHE_MAX) ncap = SH_FIELD_CACHE_MAX;
            ShFlowField *nf = (ShFlowField *)realloc(g->cache_fields, (size_t)ncap * sizeof(ShFlowField));
            if (!nf) return NULL;
            g->cache_fields = nf;
            g->cache_cap = ncap;
        }
        slot = g->cache_count++;
    }
    g->cache_keys[slot] = key;
    build_flow_field(g, er, ec, allow_diagonal, ignore_obstacles, &g->cache_fields[slot]);
    return &g->cache_fields[slot];
}

double sh_grid_field_length(ShFlowField *f, int32_t k) {
    if (!f || k < 0 || k >= SH_TILES || f->dist[k] < 0) return INFINITY;
    if (!f->len_init) {
        for (int32_t i = 0; i < SH_TILES; i++) f->len[i] = -1.0;
        f->len_init = true;
    }
    int32_t stack[SH_TILES + 1];
    int32_t sp = 0;
    int32_t x = k;
    while (x >= 0 && f->len[x] < 0.0) {
        if (x == f->dest || f->next[x] < 0) {
            f->len[x] = 0.0;
            break;
        }
        if (sp >= SH_TILES) return INFINITY;
        stack[sp++] = x;
        x = f->next[x];
    }
    for (int32_t i = sp - 1; i >= 0; i--) {
        int32_t a = stack[i], b = f->next[a];
        int32_t ar = a / SH_COLS, ac = a - ar * SH_COLS;
        int32_t br = b / SH_COLS, bc = b - br * SH_COLS;
        f->len[a] = f->len[b] + sh_hypot((double)(br - ar), (double)(bc - ac));
    }
    return f->len[k];
}

int32_t sh_grid_waypoints(ShGrid *g, int32_t sr, int32_t sc, int32_t er, int32_t ec,
                          bool allow_diagonal, bool ignore_obstacles,
                          int32_t *out_rc, int32_t max_pts) {
    if (!sh_grid_in_bounds(sr, sc) || !sh_grid_in_bounds(er, ec) || max_pts <= 0) return -1;
    int32_t start = sr * SH_COLS + sc;
    int32_t goal = er * SH_COLS + ec;
    if (start == goal) {
        out_rc[0] = sr; out_rc[1] = sc;
        return 1;
    }
    ShFlowField *f = sh_grid_flow_field(g, er, ec, allow_diagonal, ignore_obstacles);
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

int32_t sh_bresenham_tiles(int32_t r0, int32_t c0, int32_t r1, int32_t c1,
                           int32_t *out_rc, int32_t max_pts) {
    if (max_pts <= 0) return 0;
    int32_t r = r0, c = c0;
    int32_t dr = abs(r1 - r), dc = abs(c1 - c);
    int32_t sr = r1 > r ? 1 : -1, sc = c1 > c ? 1 : -1;
    int32_t err = dc - dr;
    int32_t n = 0;
    out_rc[0] = r; out_rc[1] = c; n++;
    int32_t guard = 256;
    while ((r != r1 || c != c1) && guard-- > 0) {
        int32_t e2 = 2 * err;
        if (e2 > -dr) { err -= dr; c += sc; }
        if (e2 < dc)  { err += dc; r += sr; }
        if (n < max_pts) {
            out_rc[n * 2] = r;
            out_rc[n * 2 + 1] = c;
            n++;
        }
    }
    return n;
}

int32_t sh_segment_tiles(int32_t r0, int32_t c0, int32_t r1, int32_t c1,
                         int32_t *out_rc, int32_t max_pts) {
    if (max_pts <= 0) return 0;
    int32_t r = r0, c = c0;
    int32_t dy = abs(r1 - r), dx = abs(c1 - c);
    int32_t sr = r1 > r ? 1 : -1, sc = c1 > c ? 1 : -1;
    int32_t n = 0;
    out_rc[0] = r; out_rc[1] = c; n++;
    int32_t kx = 1, ky = 1;
    while (r != r1 || c != c1) {
        bool has_x = (kx <= dx);
        bool has_y = (ky <= dy);
        int64_t tx = has_x ? (int64_t)(2 * kx - 1) * (int64_t)dy : INT64_MAX;
        int64_t ty = has_y ? (int64_t)(2 * ky - 1) * (int64_t)dx : INT64_MAX;
        if (tx == ty) { c += sc; r += sr; kx++; ky++; }
        else if (tx < ty) { c += sc; kx++; }
        else { r += sr; ky++; }
        if (n < max_pts) {
            out_rc[n * 2] = r;
            out_rc[n * 2 + 1] = c;
            n++;
        }
    }
    return n;
}

int32_t sh_grid_find_path(ShGrid *g, int32_t sr, int32_t sc, int32_t er, int32_t ec,
                          bool ignore_obstacles, int32_t *out_rc, int32_t max_pts) {
    int32_t wp[SH_TILES * 2];
    int32_t wp_n = sh_grid_waypoints(g, sr, sc, er, ec, true, ignore_obstacles, wp, SH_TILES);
    if (wp_n < 0 || max_pts <= 0) return -1;
    int32_t n = 0;
    out_rc[0] = wp[0]; out_rc[1] = wp[1]; n++;
    int32_t seg[260 * 2];
    for (int32_t i = 1; i < wp_n; i++) {
        int32_t sn = sh_bresenham_tiles(wp[(i - 1) * 2], wp[(i - 1) * 2 + 1], wp[i * 2], wp[i * 2 + 1], seg, 260);
        for (int32_t j = 1; j < sn && n < max_pts; j++) {
            out_rc[n * 2] = seg[j * 2];
            out_rc[n * 2 + 1] = seg[j * 2 + 1];
            n++;
        }
    }
    return n;
}

bool sh_grid_straight_clear(const ShGrid *g, double x, double y, int32_t pr, int32_t pc) {
    int32_t c = sh_js_round_i32(x), r = sh_js_round_i32(y);
    double dx = (double)pc - x, dy = (double)pr - y;
    int32_t sc = dx > 0.0 ? 1 : -1, sr = dy > 0.0 ? 1 : -1;
    double ddx = dx != 0.0 ? fabs(1.0 / dx) : INFINITY;
    double ddy = dy != 0.0 ? fabs(1.0 / dy) : INFINITY;
    double tx = dx != 0.0 ? ((double)c + 0.5 * (double)sc - x) / dx : INFINITY;
    double ty = dy != 0.0 ? ((double)r + 0.5 * (double)sr - y) / dy : INFINITY;

    for (int32_t guard = 4 * SH_COLS; guard > 0 && (r != pr || c != pc); guard--) {
        if (tx >= 1.0 && ty >= 1.0) break;
        if (fabs(tx - ty) < 1e-9) {
            int32_t r1 = r, c1 = c + sc;
            int32_t r2 = r + sr, c2 = c;
            bool ok1 = (r1 == pr && c1 == pc) || (sh_grid_walkable(g, r1, c1, false) && !(g->obstacle[r1 * SH_COLS + c1] & SH_OB_CRATE));
            bool ok2 = (r2 == pr && c2 == pc) || (sh_grid_walkable(g, r2, c2, false) && !(g->obstacle[r2 * SH_COLS + c2] & SH_OB_CRATE));
            if (!ok1 || !ok2) return false;
            c += sc; r += sr; tx += ddx; ty += ddy;
        } else if (tx < ty) {
            c += sc; tx += ddx;
        } else {
            r += sr; ty += ddy;
        }
        bool ok = (r == pr && c == pc) || (sh_grid_walkable(g, r, c, false) && !(g->obstacle[r * SH_COLS + c] & SH_OB_CRATE));
        if (!ok) return false;
    }
    return true;
}

int32_t sh_absolute_range_keys(const int32_t *rel_rc, int32_t rel_count,
                               int32_t r, int32_t c, ShDir dir, int32_t extend,
                               int32_t *out_keys, int32_t max_keys) {
    uint8_t seen[SH_TILES];
    memset(seen, 0, sizeof(seen));
    int32_t n = 0;

    for (int32_t i = 0; i < rel_count; i++) {
        int32_t ar, ac;
        sh_rotate_offset(rel_rc[i * 2], rel_rc[i * 2 + 1], dir, &ar, &ac);
        int32_t rr = r + ar, cc = c + ac;
        if (rr < 0 || rr >= SH_ROWS || cc < 0 || cc >= SH_COLS) continue;
        int32_t k = rr * SH_COLS + cc;
        if (!seen[k]) {
            seen[k] = 1;
            if (n < max_keys) out_keys[n++] = k;
        }
    }

    if (extend > 0 && rel_count > 0) {
        /* Preserve insertion order of unique dr rows, matching JS Map iteration order */
        int32_t row_drs[SH_MAX_RANGE_CELLS];
        int32_t row_max_dc[SH_MAX_RANGE_CELLS];
        int32_t row_cnt = 0;
        for (int32_t i = 0; i < rel_count; i++) {
            int32_t dr = rel_rc[i * 2], dc = rel_rc[i * 2 + 1];
            int32_t found = -1;
            for (int32_t j = 0; j < row_cnt; j++) {
                if (row_drs[j] == dr) { found = j; break; }
            }
            if (found < 0) {
                if (row_cnt < SH_MAX_RANGE_CELLS) {
                    row_drs[row_cnt] = dr;
                    row_max_dc[row_cnt] = dc;
                    row_cnt++;
                }
            } else if (dc > row_max_dc[found]) {
                row_max_dc[found] = dc;
            }
        }
        int32_t ext_lim = extend < SH_COLS ? extend : SH_COLS;
        for (int32_t j = 0; j < row_cnt; j++) {
            int32_t dr = row_drs[j];
            int32_t mx = row_max_dc[j];
            for (int32_t k = 1; k <= ext_lim; k++) {
                int32_t ar, ac;
                sh_rotate_offset(dr, mx + k, dir, &ar, &ac);
                int32_t rr = r + ar, cc = c + ac;
                if (rr < 0 || rr >= SH_ROWS || cc < 0 || cc >= SH_COLS) continue;
                int32_t tk = rr * SH_COLS + cc;
                if (!seen[tk]) {
                    seen[tk] = 1;
                    if (n < max_keys) out_keys[n++] = tk;
                }
            }
        }
    }
    return n;
}

void sh_grid_copy(ShGrid *dst, const ShGrid *src) {
    if (!dst || !src) return;
    sh_grid_free(dst);
    *dst = *src;
    dst->cache_fields = NULL;
    dst->cache_count = 0;
    dst->cache_cap = 0;
    if (src->cache_count > 0 && src->cache_fields) {
        dst->cache_fields = (ShFlowField *)malloc((size_t)src->cache_count * sizeof(ShFlowField));
        if (dst->cache_fields) {
            memcpy(dst->cache_fields, src->cache_fields, (size_t)src->cache_count * sizeof(ShFlowField));
            dst->cache_count = src->cache_count;
            dst->cache_cap = src->cache_count;
        }
    }
}

void sh_grid_prewarm(ShGrid *g) {
    if (!g) return;
    init_tile_lut();
    for (int32_t r = g->rect.r0; r <= g->rect.r1; r++) {
        for (int32_t c = g->rect.c0; c <= g->rect.c1; c++) {
            if (g->tiles[r * SH_COLS + c].special != SH_SPECIAL_END) continue;
            for (int32_t diag = 0; diag < 2; diag++) {
                for (int32_t ign = 0; ign < 2; ign++) {
                    ShFlowField *f = sh_grid_flow_field(g, r, c, diag != 0, ign != 0);
                    if (!f) continue;
                    for (int32_t k = 0; k < SH_TILES; k++) {
                        if (f->dist[k] >= 0) (void)sh_grid_field_length(f, k);
                    }
                }
            }
        }
    }
}

const ShFlowField *sh_grid_flow_field_ro(const ShGrid *g, int32_t er, int32_t ec,
                                         bool allow_diagonal, bool ignore_obstacles) {
    if (!g || !g->cache_fields || g->cache_count <= 0) return NULL;
    int32_t dest = sh_grid_in_bounds(er, ec) ? (er * SH_COLS + ec) : -1;
    int32_t key = (dest + 1) * 4 + (allow_diagonal ? 2 : 0) + (ignore_obstacles ? 1 : 0);
    for (int32_t i = 0; i < g->cache_count; i++) {
        if (g->cache_keys[i] == key && g->cache_fields[i].version == g->version) {
            return &g->cache_fields[i];
        }
    }
    return NULL;
}

double sh_grid_field_length_ro(const ShFlowField *f, int32_t k) {
    if (!f || k < 0 || k >= SH_TILES || f->dist[k] < 0) return INFINITY;
    if (f->len_init && f->len[k] >= 0.0) return f->len[k];
    double acc = 0.0;
    int32_t x = k, guard = SH_TILES;
    while (x >= 0 && x != f->dest && f->next[x] >= 0 && guard-- > 0) {
        int32_t nx = f->next[x];
        int32_t ar = TILE_R[x], ac = TILE_C[x];
        int32_t br = TILE_R[nx], bc = TILE_C[nx];
        acc += sh_hypot((double)(br - ar), (double)(bc - ac));
        x = nx;
    }
    return acc;
}

int32_t sh_grid_waypoints_ro(const ShGrid *g, int32_t sr, int32_t sc, int32_t er, int32_t ec,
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
    const ShFlowField *f = sh_grid_flow_field_ro(g, er, ec, allow_diagonal, ignore_obstacles);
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
            out_rc[n * 2] = TILE_R[k];
            out_rc[n * 2 + 1] = TILE_C[k];
            n++;
        }
    }
    return n;
}
