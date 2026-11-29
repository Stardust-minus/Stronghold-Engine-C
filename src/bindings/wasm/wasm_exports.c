/* src/bindings/wasm/wasm_exports.c — Freestanding WebAssembly export entrypoints
 *
 * Compiles with emcc or clang --target=wasm32 (and host gcc -c) against
 * the exact same deterministic C23 core sources (including combat_wire.c).
 * Lets browser clients run a bit-exact local replica of ShBattle + detmath +
 * grid + syncHash + sh_wire with zero V8/JS object marshalling. */

#include "stronghold/sh_sim.h"
#include "stronghold/sh_wire.h"
#include "stronghold/sh_rl.h"
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * Linear Memory & ABI Metadata
 * ========================================================================= */

SH_API void *sh_wasm_alloc(size_t bytes) {
    return malloc(bytes ? bytes : 1u);
}

SH_API void sh_wasm_free(void *ptr) {
    free(ptr);
}

SH_API uint32_t sh_wasm_abi_version(void) { return 2u; }
SH_API uint32_t sh_wasm_sizeof_battle(void) { return (uint32_t)sizeof(ShBattle); }
SH_API uint32_t sh_wasm_sizeof_grid(void) { return (uint32_t)sizeof(ShGrid); }

/* =========================================================================
 * Deterministic Math (exact IEEE-754 parity)
 * ========================================================================= */

SH_API double sh_wasm_detmath_hypot(double x, double y) { return sh_hypot(x, y); }
SH_API double sh_wasm_detmath_round_half_even(double x) { return sh_round_half_even(x); }
SH_API double sh_wasm_detmath_powi(double x, int32_t n) { return sh_powi(x, n); }
SH_API double sh_wasm_detmath_sin(double x) { return sh_sin(x); }
SH_API double sh_wasm_detmath_cos(double x) { return sh_cos(x); }
SH_API double sh_wasm_detmath_atan2(double y, double x) { return sh_atan2(y, x); }
SH_API double sh_wasm_detmath_js_round(double x) { return sh_js_round(x); }

/* =========================================================================
 * Deterministic Mulberry32 PRNG
 * ========================================================================= */

SH_API uint32_t sh_wasm_rng_derive_seed(uint32_t seed, const char *salt, uint32_t salt_len) {
    return sh_rng_derive_seed(seed, salt ? salt : "", (size_t)salt_len);
}

SH_API double sh_wasm_rng_next(uint32_t *state_inout) {
    if (!state_inout) return 0.0;
    ShRng rng;
    sh_rng_from_state(&rng, *state_inout);
    double v = sh_rng_next(&rng);
    *state_inout = rng.state;
    return v;
}

SH_API uint32_t sh_wasm_rng_step_batch(uint32_t state, double *out_vals, int32_t count) {
    ShRng rng;
    sh_rng_from_state(&rng, state);
    if (out_vals && count > 0) {
        for (int32_t i = 0; i < count; i++) {
            out_vals[i] = sh_rng_next(&rng);
        }
    }
    return rng.state;
}

/* =========================================================================
 * Pure Damage Mitigation
 * ========================================================================= */

SH_API double sh_wasm_mitigate(double amount, int32_t dmg_type,
                               double def, double res,
                               double def_ign_flat, double def_ign_pct,
                               double res_ign_flat, double res_ign_pct,
                               double elem_res) {
    return sh_mitigate(amount, (ShDmgType)dmg_type, def, res,
                       def_ign_flat, def_ign_pct, res_ign_flat, res_ign_pct, elem_res);
}

/* =========================================================================
 * Grid & Flow-Field Pathfinding
 * ========================================================================= */

static void load_flat_rows_into_grid(ShGrid *g, const uint8_t *rows_flat, int32_t num_rows) {
    if (!g || !rows_flat || num_rows <= 0) return;
    if (num_rows > SH_ROWS) num_rows = SH_ROWS;
    char row_bufs[SH_ROWS][SH_COLS + 1];
    const char *ptrs[SH_ROWS];
    for (int32_t r = 0; r < num_rows; r++) {
        memcpy(row_bufs[r], rows_flat + (size_t)r * SH_COLS, SH_COLS);
        row_bufs[r][SH_COLS] = '\0';
        ptrs[r] = row_bufs[r];
    }
    sh_grid_load_default_rows(g, ptrs, num_rows);
}

SH_API ShGrid *sh_wasm_grid_create(int32_t r0, int32_t r1, int32_t c0, int32_t c1) {
    ShGrid *g = (ShGrid *)malloc(sizeof(ShGrid));
    if (!g) return NULL;
    sh_grid_init(g, (ShRect){ r0, r1, c0, c1 });
    return g;
}

SH_API void sh_wasm_grid_destroy(ShGrid *g) {
    if (!g) return;
    sh_grid_free(g);
    free(g);
}

SH_API void sh_wasm_grid_set_tile(ShGrid *g, int32_t r, int32_t c,
                                  int32_t height, int32_t build, int32_t pass,
                                  int32_t terrain, int32_t special) {
    if (!g) return;
    ShTile t = {
        (uint8_t)height, (uint8_t)build, (uint8_t)pass,
        (uint8_t)terrain, (uint8_t)special, 0u
    };
    sh_grid_set_tile(g, r, c, t);
}

SH_API void sh_wasm_grid_load_rows(ShGrid *g, const uint8_t *rows_flat, int32_t num_rows) {
    load_flat_rows_into_grid(g, rows_flat, num_rows);
}

SH_API void sh_wasm_grid_finalize(ShGrid *g) {
    if (g) sh_grid_finalize_tiles(g);
}

SH_API void sh_wasm_grid_prewarm(ShGrid *g) {
    if (g) sh_grid_prewarm(g);
}

SH_API void sh_wasm_grid_set_obstacle(ShGrid *g, int32_t r, int32_t c,
                                      int32_t on, int32_t is_crate) {
    if (g) sh_grid_set_obstacle(g, r, c, on != 0, is_crate != 0);
}

SH_API int32_t sh_wasm_grid_waypoints(ShGrid *g, int32_t sr, int32_t sc,
                                      int32_t er, int32_t ec,
                                      int32_t allow_diag, int32_t ignore_obs,
                                      int32_t *out_rc, int32_t max_pts) {
    if (!g || !out_rc || max_pts <= 0) return -1;
    return sh_grid_waypoints(g, sr, sc, er, ec, allow_diag != 0, ignore_obs != 0, out_rc, max_pts);
}

SH_API int32_t sh_wasm_grid_find_path(ShGrid *g, int32_t sr, int32_t sc,
                                      int32_t er, int32_t ec, int32_t ignore_obs,
                                      int32_t *out_rc, int32_t max_pts) {
    if (!g || !out_rc || max_pts <= 0) return -1;
    return sh_grid_find_path(g, sr, sc, er, ec, ignore_obs != 0, out_rc, max_pts);
}

SH_API double sh_wasm_grid_field_length(ShGrid *g, int32_t er, int32_t ec, int32_t k,
                                        int32_t allow_diag, int32_t ignore_obs) {
    if (!g) return -1.0;
    ShFlowField *f = sh_grid_flow_field(g, er, ec, allow_diag != 0, ignore_obs != 0);
    return sh_grid_field_length(f, k);
}

SH_API int32_t sh_wasm_grid_straight_clear(const ShGrid *g, double x, double y,
                                           int32_t pr, int32_t pc) {
    if (!g) return 0;
    return sh_grid_straight_clear(g, x, y, pr, pc) ? 1 : 0;
}

/* =========================================================================
 * Packed Struct Unpack Helpers (ABI-stable across JS/WASM linear memory)
 * ========================================================================= */

static void wasm_unpack_base(const int32_t *i32, int32_t *ii,
                             const double *f64, int32_t *fi, ShUnitBase *b) {
    memset(b, 0, sizeof(*b));
    int32_t i = *ii, f = *fi;
    b->immunities           = (uint32_t)i32[i++];
    b->melee_apply          = i32[i++] != 0;
    b->rank                 = (uint8_t)i32[i++];
    b->max_hp               = f64[f++];
    b->atk                  = f64[f++];
    b->def                  = f64[f++];
    b->res                  = f64[f++];
    b->aspd                 = f64[f++];
    b->bat                  = f64[f++];
    b->block_cnt            = f64[f++];
    b->move_speed           = f64[f++];
    b->sp_recovery          = f64[f++];
    b->taunt_level          = f64[f++];
    b->mass_level           = f64[f++];
    b->hp_recovery_per_sec  = f64[f++];
    b->cost                 = f64[f++];
    b->respawn_time         = f64[f++];
    b->range_radius         = f64[f++];
    b->ep_damage_resistance = f64[f++];
    b->attack_windup        = f64[f++];
    b->attack_clip          = f64[f++];
    *ii = i;
    *fi = f;
}

static void wasm_unpack_profile(const int32_t *i32, int32_t *ii,
                                const double *f64, int32_t *fi, ShAttackProfile *p) {
    memset(p, 0, sizeof(*p));
    int32_t i = *ii, f = *fi;
    p->dmg_type = (uint8_t)i32[i++];
    p->priority = (uint8_t)i32[i++];
    uint32_t bm = (uint32_t)i32[i++];
    p->ranged                 = (bm & (1u << 0))  != 0u;
    p->can_hit_fly            = (bm & (1u << 1))  != 0u;
    p->ground_only            = (bm & (1u << 2))  != 0u;
    p->hit_sleep              = (bm & (1u << 3))  != 0u;
    p->block_free             = (bm & (1u << 4))  != 0u;
    p->no_attack              = (bm & (1u << 5))  != 0u;
    p->no_attack_unless_skill = (bm & (1u << 6))  != 0u;
    p->all_in_range           = (bm & (1u << 7))  != 0u;
    p->range_aoe              = (bm & (1u << 8))  != 0u;
    p->is_heal                = (bm & (1u << 9))  != 0u;
    p->heal_all               = (bm & (1u << 10)) != 0u;
    p->no_stop_move           = (bm & (1u << 11)) != 0u;
    p->max_targets     = i32[i++];
    p->multi_hit       = i32[i++];
    p->elem_id         = i32[i++];
    p->dmg_mul         = f64[f++];
    p->splash_radius   = f64[f++];
    p->splash_mul      = f64[f++];
    p->projectile_speed= f64[f++];
    p->def_ignore_flat = f64[f++];
    p->def_ignore_pct  = f64[f++];
    p->res_ignore_flat = f64[f++];
    p->res_ignore_pct  = f64[f++];
    p->elem_ratio      = f64[f++];
    *ii = i;
    *fi = f;
}

static void write_battle_result(const ShBattleResult *r, double *out_f64, int32_t *out_i32) {
    if (out_f64) {
        out_f64[0] = r->time;
        out_f64[1] = r->total_ally_dmg;
        out_f64[2] = r->total_ally_heal;
        out_f64[3] = r->shared_boss_hp;
    }
    if (out_i32) {
        out_i32[0] = r->tick_count;
        out_i32[1] = (int32_t)r->reason;
        out_i32[2] = r->killed;
        out_i32[3] = r->total;
        out_i32[4] = r->leaked_count;
        out_i32[5] = r->unspawned_count;
        out_i32[6] = (int32_t)r->state_hash;
        out_i32[7] = (int32_t)r->rng_state;
    }
}

/* =========================================================================
 * Battle Lifecycle, Stepping, Sync Hash & Direct Linear-Memory Wire Emitters
 * ========================================================================= */

SH_API ShBattle *sh_wasm_battle_create(uint32_t seed, int32_t kind,
                                       int32_t r0, int32_t r1, int32_t c0, int32_t c1,
                                       double time_limit, double dp_init, double dp_per_sec,
                                       double dp_max, double start_op_cd, int32_t flags,
                                       double shared_boss_hp, double shared_boss_max_hp) {
    ShBattleConfig cfg;
    sh_battle_config_default(&cfg);
    cfg.seed                 = seed;
    cfg.kind                 = (uint8_t)kind;
    cfg.rect                 = (ShRect){ r0, r1, c0, c1 };
    cfg.time_limit           = time_limit;
    cfg.dp_init              = dp_init;
    cfg.dp_per_sec           = dp_per_sec;
    cfg.dp_max               = dp_max;
    cfg.start_op_cooldown    = start_op_cd;
    cfg.auto_finish          = (flags & 1) != 0;
    cfg.row_bottom_up_deploy = (flags & 2) != 0;
    cfg.has_shared_boss      = (flags & 4) != 0;
    cfg.shared_boss_hp       = shared_boss_hp;
    cfg.shared_boss_max_hp   = shared_boss_max_hp;
    return sh_battle_create(&cfg);
}

SH_API void sh_wasm_battle_destroy(ShBattle *b) {
    sh_battle_destroy(b);
}

SH_API void sh_wasm_battle_reset(ShBattle *b, uint32_t new_seed) {
    if (b) sh_battle_reset(b, new_seed);
}

SH_API void sh_wasm_battle_attach_shared_grid(ShBattle *b, const ShGrid *g) {
    if (b && g) sh_battle_attach_shared_grid(b, g);
}

SH_API void sh_wasm_battle_load_rows(ShBattle *b, const uint8_t *rows_flat, int32_t num_rows) {
    if (!b) return;
    load_flat_rows_into_grid(sh_battle_grid_mut(b), rows_flat, num_rows);
}

SH_API void sh_wasm_battle_set_tile(ShBattle *b, int32_t r, int32_t c,
                                    int32_t height, int32_t build, int32_t pass,
                                    int32_t terrain, int32_t special) {
    if (!b) return;
    ShTile t = {
        (uint8_t)height, (uint8_t)build, (uint8_t)pass,
        (uint8_t)terrain, (uint8_t)special, 0u
    };
    sh_grid_set_tile(sh_battle_grid_mut(b), r, c, t);
}

SH_API void sh_wasm_battle_finalize_tiles(ShBattle *b) {
    if (!b) return;
    sh_grid_finalize_tiles(sh_battle_grid_mut(b));
}

SH_API void sh_wasm_battle_set_obstacle(ShBattle *b, int32_t r, int32_t c,
                                        int32_t on, int32_t is_crate) {
    if (!b) return;
    sh_grid_set_obstacle(sh_battle_grid_mut(b), r, c, on != 0, is_crate != 0);
}

SH_API int32_t sh_wasm_battle_add_player(ShBattle *b, int32_t player_id,
                                         int32_t col_offset, int32_t mirror,
                                         int32_t coords_field) {
    if (!b) return -1;
    return sh_battle_add_player(b, player_id, col_offset, mirror != 0, coords_field != 0);
}

SH_API int32_t sh_wasm_battle_add_ally(ShBattle *b, const int32_t *i32_args,
                                       const double *f64_args) {
    if (!b || !i32_args || !f64_args) return -1;
    int32_t ii = 0, fi = 0;
    int32_t player_idx = i32_args[ii++];
    ShUnitKind kind    = (ShUnitKind)i32_args[ii++];
    int32_t board_r    = i32_args[ii++];
    int32_t board_c    = i32_args[ii++];
    ShDir   dir        = (ShDir)i32_args[ii++];
    bool    ground     = i32_args[ii++] != 0;
    int32_t def_id     = i32_args[ii++];
    int32_t rn         = i32_args[ii++];
    if (rn < 0) rn = 0;
    if (rn > SH_MAX_RANGE_CELLS) rn = SH_MAX_RANGE_CELLS;

    const int32_t *range_ptr = rn > 0 ? &i32_args[ii] : NULL;
    ii += rn * 2;

    ShUnitBase base;
    ShAttackProfile prof;
    wasm_unpack_base(i32_args, &ii, f64_args, &fi, &base);
    wasm_unpack_profile(i32_args, &ii, f64_args, &fi, &prof);

    ShSkill sk;
    const ShSkill *sk_ptr = NULL;
    if (i32_args[ii++] != 0) {
        memset(&sk, 0, sizeof(sk));
        uint32_t sf = (uint32_t)i32_args[ii++];
        sk.enabled                  = (sf & 1u) != 0u;
        sk.auto_cast                = (sf & 2u) != 0u;
        sk.has_can_hit_fly_override = (sf & 4u) != 0u;
        sk.can_hit_fly_override     = (sf & 8u) != 0u;
        sk.sp_type                  = (uint8_t)((sf >> 8) & 0xFFu);
        sk.dmg_type_override        = i32_args[ii++];
        sk.max_targets_override     = i32_args[ii++];
        sk.range_extend_bonus       = i32_args[ii++];
        sk.sp_cost                  = f64_args[fi++];
        sk.init_sp                  = f64_args[fi++];
        sk.duration                 = f64_args[fi++];
        sk.atk_pct_bonus            = f64_args[fi++];
        sk.def_pct_bonus            = f64_args[fi++];
        sk.aspd_bonus               = f64_args[fi++];
        sk.dmg_mul_override         = f64_args[fi++];
        sk_ptr = &sk;
    }

    int32_t slot = sh_battle_add_ally(b, player_idx, kind, board_r, board_c, dir, ground,
                                      &base, &prof, sk_ptr, range_ptr, rn);
    if (slot >= 0 && slot < b->unit_count) {
        b->units[slot].def_id = def_id;
    }
    return slot;
}

SH_API int32_t sh_wasm_battle_add_spawn(ShBattle *b, const int32_t *i32_args,
                                        const double *f64_args) {
    if (!b || !i32_args || !f64_args) return -1;
    ShSpawnEntry sp;
    memset(&sp, 0, sizeof(sp));

    int32_t ii = 0, fi = 0;
    sp.player_idx   = i32_args[ii++];
    sp.def_id       = i32_args[ii++];
    sp.motion       = (uint8_t)i32_args[ii++];
    uint32_t sflags = (uint32_t)i32_args[ii++];
    sp.is_boss      = (sflags & 1u) != 0u;
    sp.precounted   = (sflags & 2u) != 0u;
    sp.route.allow_diagonal = (sflags & 4u) != 0u;
    sp.block_weight = i32_args[ii++];
    sp.lpr          = i32_args[ii++];
    int32_t ln      = i32_args[ii++];
    if (ln < 0) ln = 0;
    if (ln > SH_MAX_ROUTE_LEGS) ln = SH_MAX_ROUTE_LEGS;
    sp.route.leg_count = ln;

    sp.time = f64_args[fi++];
    sp.x    = f64_args[fi++];
    sp.y    = f64_args[fi++];

    for (int32_t l = 0; l < ln; l++) {
        sp.route.legs[l].type           = (uint8_t)i32_args[ii++];
        sp.route.legs[l].r              = (int16_t)i32_args[ii++];
        sp.route.legs[l].c              = (int16_t)i32_args[ii++];
        sp.route.legs[l].wait_time      = f64_args[fi++];
        sp.route.legs[l].reach_offset_x = f64_args[fi++];
        sp.route.legs[l].reach_offset_y = f64_args[fi++];
    }

    wasm_unpack_base(i32_args, &ii, f64_args, &fi, &sp.base);
    wasm_unpack_profile(i32_args, &ii, f64_args, &fi, &sp.profile);

    return sh_battle_add_spawn(b, &sp);
}

SH_API void sh_wasm_battle_start(ShBattle *b) {
    if (b) sh_battle_start(b);
}

SH_API int32_t sh_wasm_battle_step(ShBattle *b) {
    if (!b) return 1;
    sh_battle_step(b);
    return b->finished ? 1 : 0;
}

SH_API int32_t sh_wasm_battle_advance(ShBattle *b, int32_t max_ticks) {
    if (!b || max_ticks <= 0) return 0;
    return sh_battle_advance(b, max_ticks);
}

SH_API int32_t sh_wasm_battle_run_to_end(ShBattle *b, double max_seconds,
                                         double *out_f64, int32_t *out_i32) {
    if (!b) return SH_END_NONE;
    ShBattleResult r = sh_battle_run_to_end(b, max_seconds);
    write_battle_result(&r, out_f64, out_i32);
    return (int32_t)r.reason;
}

SH_API int32_t sh_wasm_battle_result(const ShBattle *b,
                                     double *out_f64, int32_t *out_i32) {
    if (!b) return SH_END_NONE;
    ShBattleResult r = sh_battle_result(b);
    write_battle_result(&r, out_f64, out_i32);
    return (int32_t)r.reason;
}

SH_API uint32_t sh_wasm_battle_state_hash(const ShBattle *b) {
    return b ? sh_state_hash(b) : 0u;
}

SH_API int32_t sh_wasm_battle_is_sync_tick(const ShBattle *b) {
    return (b && sh_is_sync_tick(b)) ? 1 : 0;
}

/* Direct linear-memory JSON wire emitters (JS reads one UTF-8 slice via TextDecoder) */
SH_API uint32_t sh_wasm_battle_emit_snap(const ShBattle *b, const char *field_id,
                                         char *out, uint32_t cap) {
    return (uint32_t)sh_wire_emit_snap(b, field_id, out, (size_t)cap);
}

SH_API uint32_t sh_wasm_battle_emit_sync(const ShBattle *b, const char *battle_id,
                                         char *out, uint32_t cap) {
    return (uint32_t)sh_wire_emit_sync(b, battle_id, out, (size_t)cap);
}

SH_API uint32_t sh_wasm_battle_emit_damage(const ShBattle *b, const char *field_id,
                                           const char *kind, int32_t round_num,
                                           const ShGameData *gd,
                                           char *out, uint32_t cap) {
    return (uint32_t)sh_wire_emit_damage(b, field_id, kind, round_num, gd, out, (size_t)cap);
}
