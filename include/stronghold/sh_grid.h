#ifndef STRONGHOLD_SH_GRID_H
#define STRONGHOLD_SH_GRID_H

#include "sh_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Direction helpers (exact port of server/sim/dir.js) */
SH_API void sh_dir_vec(ShDir dir, int32_t *dr, int32_t *dc);
SH_API void sh_rotate_offset(int32_t dr, int32_t dc, ShDir dir, int32_t *out_r, int32_t *out_c);
SH_API void sh_to_local(int32_t ar, int32_t ac, ShDir dir, int32_t *out_r, int32_t *out_c);
SH_API ShDir sh_mirror_dir(ShDir dir);
SH_API ShDir sh_opposite_dir(ShDir dir);
SH_API ShDir sh_dir_from_delta(double d_row, double d_col, ShDir fallback);

typedef struct ShTile {
    uint8_t height;   /* ShTileHeight */
    uint8_t build;    /* ShTileBuild */
    uint8_t pass;     /* ShTilePass */
    uint8_t terrain;  /* ShTerrain */
    uint8_t special;  /* ShSpecial */
    uint8_t glyph;    /* ASCII glyph if any */
} ShTile;

typedef struct ShFlowField {
    int32_t dest;
    uint32_t version;
    bool allow_diagonal;
    bool ignore_obstacles;
    bool len_init;
    int32_t dist[SH_TILES];
    int16_t parent[SH_TILES];
    int16_t pen[SH_TILES];
    int16_t next[SH_TILES];
    int16_t official[SH_TILES];
    int16_t cost[SH_TILES];
    int16_t deep[SH_TILES];
    double len[SH_TILES];
} ShFlowField;

typedef struct ShGrid {
    ShRect rect;
    ShTile tiles[SH_TILES];
    uint8_t unblockable[SH_TILES];
    uint8_t deep_water[SH_TILES];
    uint8_t obstacle[SH_TILES];
    uint32_t version;
    /* Lazily allocated FIFO-evicted flow field cache (keeps sizeof(ShGrid) ~2.5 KB) */
    int32_t cache_count;
    int32_t cache_cap;
    int32_t cache_keys[SH_FIELD_CACHE_MAX];
    ShFlowField *cache_fields;
} ShGrid;

SH_API void sh_grid_init(ShGrid *g, ShRect rect);
SH_API void sh_grid_free(ShGrid *g);
SH_API void sh_grid_copy(ShGrid *dst, const ShGrid *src);
SH_API void sh_grid_prewarm(ShGrid *g);
SH_API void sh_grid_set_tile(ShGrid *g, int32_t r, int32_t c, ShTile tile);
SH_API void sh_grid_load_default_rows(ShGrid *g, const char *const *rows, int32_t num_rows);
SH_API void sh_grid_finalize_tiles(ShGrid *g);
SH_API void sh_grid_set_obstacle(ShGrid *g, int32_t r, int32_t c, bool on, bool is_crate);

SH_API bool sh_grid_in_bounds(int32_t r, int32_t c);
SH_API bool sh_grid_in_rect(const ShGrid *g, int32_t r, int32_t c);
SH_API bool sh_grid_ground_passable(const ShGrid *g, int32_t r, int32_t c, bool ignore_obstacles);
SH_API bool sh_grid_walkable(const ShGrid *g, int32_t r, int32_t c, bool ignore_obstacles);
SH_API bool sh_grid_fly_passable(const ShGrid *g, int32_t r, int32_t c);
SH_API bool sh_grid_can_stand(const ShGrid *g, int32_t r, int32_t c, bool ranged);
SH_API bool sh_grid_blockable(const ShGrid *g, int32_t r, int32_t c);

SH_API ShFlowField *sh_grid_flow_field(ShGrid *g, int32_t er, int32_t ec, bool allow_diagonal, bool ignore_obstacles);
SH_API const ShFlowField *sh_grid_flow_field_ro(const ShGrid *g, int32_t er, int32_t ec, bool allow_diagonal, bool ignore_obstacles);
SH_API double sh_grid_field_length(ShFlowField *f, int32_t k);
SH_API double sh_grid_field_length_ro(const ShFlowField *f, int32_t k);

/* Writes flattened [r0, c0, r1, c1, ...] pairs; returns number of points (-1 if unreachable) */
SH_API int32_t sh_grid_waypoints(ShGrid *g, int32_t sr, int32_t sc, int32_t er, int32_t ec,
                                 bool allow_diagonal, bool ignore_obstacles,
                                 int32_t *out_rc, int32_t max_pts);
SH_API int32_t sh_grid_waypoints_ro(const ShGrid *g, int32_t sr, int32_t sc, int32_t er, int32_t ec,
                                    bool allow_diagonal, bool ignore_obstacles,
                                    int32_t *out_rc, int32_t max_pts, bool *out_cache_hit);
SH_API int32_t sh_grid_find_path(ShGrid *g, int32_t sr, int32_t sc, int32_t er, int32_t ec,
                                 bool ignore_obstacles, int32_t *out_rc, int32_t max_pts);

SH_API bool sh_grid_straight_clear(const ShGrid *g, double x, double y, int32_t pr, int32_t pc);
SH_API int32_t sh_bresenham_tiles(int32_t r0, int32_t c0, int32_t r1, int32_t c1,
                                  int32_t *out_rc, int32_t max_pts);
SH_API int32_t sh_segment_tiles(int32_t r0, int32_t c0, int32_t r1, int32_t c1,
                                int32_t *out_rc, int32_t max_pts);

#define SH_MAX_RANGE_CELLS 128

/* Absolute range keys builder (exact port of server/sim/targeting.js absoluteRangeKeys) */
SH_API int32_t sh_absolute_range_keys(const int32_t *rel_rc, int32_t rel_count,
                                      int32_t r, int32_t c, ShDir dir, int32_t extend,
                                      int32_t *out_keys, int32_t max_keys);

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_GRID_H */
