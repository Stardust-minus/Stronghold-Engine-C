/* src/bindings/napi/addon.c — Zero-dependency Node.js N-API native addon for Stronghold-Engine-C */

#define NAPI_VERSION 8
#include <node_api.h>
#include "stronghold/sh_sim.h"
#include "stronghold/sh_pool.h"
#include "stronghold/sh_rl.h"
#include "stronghold/sh_wire.h"
#include "stronghold/sh_net.h"
#include "stronghold/sh_lobby.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define CHECK_NAPI(env, call) do { \
    napi_status _st = (call); \
    if (_st != napi_ok) { \
        napi_throw_error((env), NULL, "N-API call failed"); \
        return NULL; \
    } \
} while (0)

static double get_f64(napi_env env, napi_value v, double def) {
    napi_valuetype t;
    if (napi_typeof(env, v, &t) != napi_ok || t != napi_number) return def;
    double out = def;
    napi_get_value_double(env, v, &out);
    return out;
}

static int32_t get_i32(napi_env env, napi_value v, int32_t def) {
    napi_valuetype t;
    if (napi_typeof(env, v, &t) != napi_ok || t != napi_number) return def;
    int32_t out = def;
    napi_get_value_int32(env, v, &out);
    return out;
}

static uint32_t get_u32(napi_env env, napi_value v, uint32_t def) {
    napi_valuetype t;
    if (napi_typeof(env, v, &t) != napi_ok || t != napi_number) return def;
    uint32_t out = def;
    napi_get_value_uint32(env, v, &out);
    return out;
}

static bool get_bool(napi_env env, napi_value v, bool def) {
    napi_valuetype t;
    if (napi_typeof(env, v, &t) != napi_ok) return def;
    if (t == napi_boolean) {
        bool out = def;
        napi_get_value_bool(env, v, &out);
        return out;
    }
    if (t == napi_number) return get_f64(env, v, 0.0) != 0.0;
    return def;
}

static napi_value get_prop(napi_env env, napi_value obj, const char *name) {
    napi_value out = NULL;
    bool has = false;
    if (napi_has_named_property(env, obj, name, &has) == napi_ok && has) {
        napi_get_named_property(env, obj, name, &out);
    }
    return out;
}

static double prop_f64(napi_env env, napi_value obj, const char *name, double def) {
    napi_value v = get_prop(env, obj, name);
    return v ? get_f64(env, v, def) : def;
}

static int32_t prop_i32(napi_env env, napi_value obj, const char *name, int32_t def) {
    napi_value v = get_prop(env, obj, name);
    return v ? get_i32(env, v, def) : def;
}

static bool prop_bool(napi_env env, napi_value obj, const char *name, bool def) {
    napi_value v = get_prop(env, obj, name);
    return v ? get_bool(env, v, def) : def;
}

/* =========================================================================
 * detmath exports
 * ========================================================================= */

static napi_value fn_hypot(napi_env env, napi_callback_info info) {
    size_t argc = 2; napi_value argv[2];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    double x = argc > 0 ? get_f64(env, argv[0], NAN) : 0.0;
    double y = argc > 1 ? get_f64(env, argv[1], NAN) : 0.0;
    napi_value out;
    CHECK_NAPI(env, napi_create_double(env, sh_hypot(x, y), &out));
    return out;
}

static napi_value fn_round_half_even(napi_env env, napi_callback_info info) {
    size_t argc = 1; napi_value argv[1];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    double x = argc > 0 ? get_f64(env, argv[0], NAN) : NAN;
    napi_value out;
    CHECK_NAPI(env, napi_create_double(env, sh_round_half_even(x), &out));
    return out;
}

static napi_value fn_powi(napi_env env, napi_callback_info info) {
    size_t argc = 2; napi_value argv[2];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    double x = argc > 0 ? get_f64(env, argv[0], NAN) : NAN;
    int32_t n = argc > 1 ? get_i32(env, argv[1], 0) : 0;
    napi_value out;
    CHECK_NAPI(env, napi_create_double(env, sh_powi(x, n), &out));
    return out;
}

static napi_value fn_sin(napi_env env, napi_callback_info info) {
    size_t argc = 1; napi_value argv[1];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    double x = argc > 0 ? get_f64(env, argv[0], NAN) : NAN;
    napi_value out;
    CHECK_NAPI(env, napi_create_double(env, sh_sin(x), &out));
    return out;
}

static napi_value fn_cos(napi_env env, napi_callback_info info) {
    size_t argc = 1; napi_value argv[1];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    double x = argc > 0 ? get_f64(env, argv[0], NAN) : NAN;
    napi_value out;
    CHECK_NAPI(env, napi_create_double(env, sh_cos(x), &out));
    return out;
}

static napi_value fn_atan2(napi_env env, napi_callback_info info) {
    size_t argc = 2; napi_value argv[2];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    double y = argc > 0 ? get_f64(env, argv[0], NAN) : NAN;
    double x = argc > 1 ? get_f64(env, argv[1], NAN) : NAN;
    napi_value out;
    CHECK_NAPI(env, napi_create_double(env, sh_atan2(y, x), &out));
    return out;
}

/* =========================================================================
 * RNG exports
 * ========================================================================= */

static napi_value fn_rng_derive_seed(napi_env env, napi_callback_info info) {
    size_t argc = 2; napi_value argv[2];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    uint32_t seed = argc > 0 ? get_u32(env, argv[0], 0u) : 0u;
    char buf[512];
    size_t len = 0;
    if (argc > 1) napi_get_value_string_utf8(env, argv[1], buf, sizeof(buf), &len);
    napi_value out;
    CHECK_NAPI(env, napi_create_uint32(env, sh_rng_derive_seed(seed, buf, len), &out));
    return out;
}

static napi_value fn_rng_step_batch(napi_env env, napi_callback_info info) {
    size_t argc = 2; napi_value argv[2];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    uint32_t state = argc > 0 ? get_u32(env, argv[0], 0u) : 0u;
    int32_t count = argc > 1 ? get_i32(env, argv[1], 1) : 1;
    if (count < 0) count = 0;
    ShRng rng;
    sh_rng_from_state(&rng, state);
    napi_value ab, ta, res, st_val;
    void *data = NULL;
    CHECK_NAPI(env, napi_create_arraybuffer(env, (size_t)count * sizeof(double), &data, &ab));
    double *dst = (double *)data;
    for (int32_t i = 0; i < count; i++) dst[i] = sh_rng_next(&rng);
    CHECK_NAPI(env, napi_create_typedarray(env, napi_float64_array, (size_t)count, ab, 0, &ta));
    CHECK_NAPI(env, napi_create_object(env, &res));
    CHECK_NAPI(env, napi_create_uint32(env, rng.state, &st_val));
    CHECK_NAPI(env, napi_set_named_property(env, res, "values", ta));
    CHECK_NAPI(env, napi_set_named_property(env, res, "state", st_val));
    return res;
}

/* =========================================================================
 * Grid external handle
 * ========================================================================= */

static void grid_finalizer(napi_env env, void *data, void *hint) {
    (void)env; (void)hint;
    ShGrid *g = (ShGrid *)data;
    if (g) {
        sh_grid_free(g);
        free(g);
    }
}

static napi_value fn_grid_create(napi_env env, napi_callback_info info) {
    size_t argc = 4; napi_value argv[4];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShRect rect = {
        argc > 0 ? get_i32(env, argv[0], 0) : 0,
        argc > 1 ? get_i32(env, argv[1], SH_ROWS - 1) : (SH_ROWS - 1),
        argc > 2 ? get_i32(env, argv[2], 0) : 0,
        argc > 3 ? get_i32(env, argv[3], SH_COLS - 1) : (SH_COLS - 1)
    };
    ShGrid *g = (ShGrid *)malloc(sizeof(ShGrid));
    if (!g) { napi_throw_error(env, NULL, "OOM"); return NULL; }
    sh_grid_init(g, rect);
    napi_value ext;
    CHECK_NAPI(env, napi_create_external(env, g, grid_finalizer, NULL, &ext));
    return ext;
}

static napi_value fn_grid_set_tile(napi_env env, napi_callback_info info) {
    size_t argc = 8; napi_value argv[8];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShGrid *g = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&g));
    int32_t r = get_i32(env, argv[1], 0);
    int32_t c = get_i32(env, argv[2], 0);
    ShTile t;
    t.height  = (uint8_t)get_i32(env, argv[3], SH_HEIGHT_LOW);
    t.build   = (uint8_t)get_i32(env, argv[4], SH_BUILD_NONE);
    t.pass    = (uint8_t)get_i32(env, argv[5], SH_PASS_ALL);
    t.terrain = (uint8_t)get_i32(env, argv[6], SH_TERRAIN_NONE);
    t.special = (uint8_t)get_i32(env, argv[7], SH_SPECIAL_NONE);
    t.glyph   = 0;
    sh_grid_set_tile(g, r, c, t);
    napi_value undef; napi_get_undefined(env, &undef);
    return undef;
}

static napi_value fn_grid_finalize(napi_env env, napi_callback_info info) {
    size_t argc = 1; napi_value argv[1];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShGrid *g = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&g));
    sh_grid_finalize_tiles(g);
    napi_value undef; napi_get_undefined(env, &undef);
    return undef;
}

static napi_value fn_grid_set_obstacle(napi_env env, napi_callback_info info) {
    size_t argc = 5; napi_value argv[5];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShGrid *g = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&g));
    sh_grid_set_obstacle(g, get_i32(env, argv[1], 0), get_i32(env, argv[2], 0),
                         get_bool(env, argv[3], false), argc > 4 ? get_bool(env, argv[4], false) : false);
    napi_value undef; napi_get_undefined(env, &undef);
    return undef;
}

static napi_value make_rc_array(napi_env env, const int32_t *rc, int32_t count) {
    if (count < 0) {
        napi_value nul; napi_get_null(env, &nul);
        return nul;
    }
    napi_value arr;
    CHECK_NAPI(env, napi_create_array_with_length(env, (size_t)count, &arr));
    for (int32_t i = 0; i < count; i++) {
        napi_value pair, vr, vc;
        CHECK_NAPI(env, napi_create_array_with_length(env, 2, &pair));
        CHECK_NAPI(env, napi_create_int32(env, rc[i * 2], &vr));
        CHECK_NAPI(env, napi_create_int32(env, rc[i * 2 + 1], &vc));
        CHECK_NAPI(env, napi_set_element(env, pair, 0, vr));
        CHECK_NAPI(env, napi_set_element(env, pair, 1, vc));
        CHECK_NAPI(env, napi_set_element(env, arr, (uint32_t)i, pair));
    }
    return arr;
}

static napi_value fn_grid_waypoints(napi_env env, napi_callback_info info) {
    size_t argc = 7; napi_value argv[7];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShGrid *g = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&g));
    int32_t sr = get_i32(env, argv[1], 0), sc = get_i32(env, argv[2], 0);
    int32_t er = get_i32(env, argv[3], 0), ec = get_i32(env, argv[4], 0);
    bool diag = argc > 5 ? get_bool(env, argv[5], true) : true;
    bool ign  = argc > 6 ? get_bool(env, argv[6], false) : false;
    int32_t pts[SH_TILES * 2];
    int32_t n = sh_grid_waypoints(g, sr, sc, er, ec, diag, ign, pts, SH_TILES);
    return make_rc_array(env, pts, n);
}

static napi_value fn_grid_find_path(napi_env env, napi_callback_info info) {
    size_t argc = 6; napi_value argv[6];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShGrid *g = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&g));
    int32_t sr = get_i32(env, argv[1], 0), sc = get_i32(env, argv[2], 0);
    int32_t er = get_i32(env, argv[3], 0), ec = get_i32(env, argv[4], 0);
    bool ign = argc > 5 ? get_bool(env, argv[5], false) : false;
    int32_t pts[SH_TILES * 4];
    int32_t n = sh_grid_find_path(g, sr, sc, er, ec, ign, pts, SH_TILES * 2);
    return make_rc_array(env, pts, n);
}

static napi_value fn_grid_field_length(napi_env env, napi_callback_info info) {
    size_t argc = 6; napi_value argv[6];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShGrid *g = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&g));
    int32_t er = get_i32(env, argv[1], 0), ec = get_i32(env, argv[2], 0);
    int32_t k  = get_i32(env, argv[3], 0);
    bool diag  = argc > 4 ? get_bool(env, argv[4], true) : true;
    bool ign   = argc > 5 ? get_bool(env, argv[5], false) : false;
    ShFlowField *f = sh_grid_flow_field(g, er, ec, diag, ign);
    napi_value out;
    CHECK_NAPI(env, napi_create_double(env, sh_grid_field_length(f, k), &out));
    return out;
}

static napi_value fn_grid_straight_clear(napi_env env, napi_callback_info info) {
    size_t argc = 5; napi_value argv[5];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShGrid *g = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&g));
    bool ok = sh_grid_straight_clear(g, get_f64(env, argv[1], 0.0), get_f64(env, argv[2], 0.0),
                                     get_i32(env, argv[3], 0), get_i32(env, argv[4], 0));
    napi_value out;
    CHECK_NAPI(env, napi_get_boolean(env, ok, &out));
    return out;
}

static napi_value fn_mitigate(napi_env env, napi_callback_info info) {
    size_t argc = 9; napi_value argv[9];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    double res = sh_mitigate(
        get_f64(env, argv[0], 0.0),
        (ShDmgType)get_i32(env, argv[1], 0),
        get_f64(env, argv[2], 0.0),
        get_f64(env, argv[3], 0.0),
        argc > 4 ? get_f64(env, argv[4], 0.0) : 0.0,
        argc > 5 ? get_f64(env, argv[5], 0.0) : 0.0,
        argc > 6 ? get_f64(env, argv[6], 0.0) : 0.0,
        argc > 7 ? get_f64(env, argv[7], 0.0) : 0.0,
        argc > 8 ? get_f64(env, argv[8], 0.0) : 0.0);
    napi_value out;
    CHECK_NAPI(env, napi_create_double(env, res, &out));
    return out;
}

/* =========================================================================
 * Battle external handle
 * ========================================================================= */

static void battle_finalizer(napi_env env, void *data, void *hint) {
    (void)env; (void)hint;
    sh_battle_destroy((ShBattle *)data);
}

static napi_value fn_battle_create(napi_env env, napi_callback_info info) {
    size_t argc = 1; napi_value argv[1];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShBattleConfig cfg;
    sh_battle_config_default(&cfg);
    if (argc > 0) {
        napi_value o = argv[0];
        napi_valuetype t;
        if (napi_typeof(env, o, &t) == napi_ok && t == napi_object) {
            cfg.seed = (uint32_t)prop_f64(env, o, "seed", 1.0);
            cfg.kind = (uint8_t)prop_i32(env, o, "kind", SH_BATTLE_NORMAL);
            cfg.rect.r0 = prop_i32(env, o, "r0", 9);
            cfg.rect.r1 = prop_i32(env, o, "r1", 12);
            cfg.rect.c0 = prop_i32(env, o, "c0", 0);
            cfg.rect.c1 = prop_i32(env, o, "c1", 10);
            cfg.time_limit = prop_f64(env, o, "timeLimit", 180.0);
            cfg.dp_init = prop_f64(env, o, "dpInit", 10.0);
            cfg.dp_per_sec = prop_f64(env, o, "dpPerSec", 1.0);
            cfg.dp_max = prop_f64(env, o, "dpMax", 99.0);
            cfg.start_op_cooldown = prop_f64(env, o, "startOpCooldown", SH_AUTO_OP_COOLDOWN);
            cfg.auto_finish = prop_bool(env, o, "autoFinish", true);
            cfg.row_bottom_up_deploy = prop_bool(env, o, "rowBottomUp", false);
            cfg.has_shared_boss = prop_bool(env, o, "hasSharedBoss", false);
            cfg.shared_boss_hp = prop_f64(env, o, "sharedBossHp", 0.0);
            cfg.shared_boss_max_hp = prop_f64(env, o, "sharedBossMaxHp", 0.0);
        }
    }
    ShBattle *b = sh_battle_create(&cfg);
    if (!b) { napi_throw_error(env, NULL, "OOM"); return NULL; }
    napi_value ext;
    CHECK_NAPI(env, napi_create_external(env, b, battle_finalizer, NULL, &ext));
    return ext;
}

static napi_value fn_battle_load_rows(napi_env env, napi_callback_info info) {
    size_t argc = 2; napi_value argv[2];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShBattle *b = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&b));
    uint32_t len = 0;
    CHECK_NAPI(env, napi_get_array_length(env, argv[1], &len));
    if (len > SH_ROWS) len = SH_ROWS;
    char bufs[SH_ROWS][64];
    const char *ptrs[SH_ROWS];
    for (uint32_t i = 0; i < len; i++) {
        napi_value el;
        CHECK_NAPI(env, napi_get_element(env, argv[1], i, &el));
        size_t slen = 0;
        napi_get_value_string_utf8(env, el, bufs[i], sizeof(bufs[i]), &slen);
        ptrs[i] = bufs[i];
    }
    sh_grid_load_default_rows(sh_battle_grid_mut(b), ptrs, (int32_t)len);
    napi_value undef; napi_get_undefined(env, &undef);
    return undef;
}

static napi_value fn_battle_set_tile(napi_env env, napi_callback_info info) {
    size_t argc = 8; napi_value argv[8];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShBattle *b = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&b));
    ShTile t = {
        (uint8_t)get_i32(env, argv[3], SH_HEIGHT_LOW),
        (uint8_t)get_i32(env, argv[4], SH_BUILD_NONE),
        (uint8_t)get_i32(env, argv[5], SH_PASS_ALL),
        (uint8_t)get_i32(env, argv[6], SH_TERRAIN_NONE),
        (uint8_t)get_i32(env, argv[7], SH_SPECIAL_NONE),
        0
    };
    sh_grid_set_tile(sh_battle_grid_mut(b), get_i32(env, argv[1], 0), get_i32(env, argv[2], 0), t);
    napi_value undef; napi_get_undefined(env, &undef);
    return undef;
}

static napi_value fn_battle_set_obstacle(napi_env env, napi_callback_info info) {
    size_t argc = 5; napi_value argv[5];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShBattle *b = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&b));
    sh_grid_set_obstacle(sh_battle_grid_mut(b), get_i32(env, argv[1], 0), get_i32(env, argv[2], 0),
                         get_bool(env, argv[3], false), argc > 4 ? get_bool(env, argv[4], false) : false);
    napi_value undef; napi_get_undefined(env, &undef);
    return undef;
}

static napi_value fn_battle_add_player(napi_env env, napi_callback_info info) {
    size_t argc = 5; napi_value argv[5];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShBattle *b = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&b));
    int32_t idx = sh_battle_add_player(
        b,
        get_i32(env, argv[1], 0),
        argc > 2 ? get_i32(env, argv[2], 0) : 0,
        argc > 3 ? get_bool(env, argv[3], false) : false,
        argc > 4 ? get_bool(env, argv[4], false) : false);
    napi_value out;
    CHECK_NAPI(env, napi_create_int32(env, idx, &out));
    return out;
}

static void parse_base(napi_env env, napi_value obj, ShUnitBase *base) {
    memset(base, 0, sizeof(*base));
    base->max_hp = prop_f64(env, obj, "maxHp", 1000.0);
    base->atk = prop_f64(env, obj, "atk", 100.0);
    base->def = prop_f64(env, obj, "def", 0.0);
    base->res = prop_f64(env, obj, "res", 0.0);
    base->aspd = prop_f64(env, obj, "aspd", 100.0);
    base->bat = prop_f64(env, obj, "bat", 1.0);
    base->block_cnt = prop_f64(env, obj, "blockCnt", 0.0);
    base->move_speed = prop_f64(env, obj, "moveSpeed", 0.0);
    base->sp_recovery = prop_f64(env, obj, "spRecovery", 1.0);
    base->taunt_level = prop_f64(env, obj, "tauntLevel", 0.0);
    base->mass_level = prop_f64(env, obj, "massLevel", 0.0);
    base->hp_recovery_per_sec = prop_f64(env, obj, "hpRecoveryPerSec", 0.0);
    base->cost = prop_f64(env, obj, "cost", 10.0);
    base->respawn_time = prop_f64(env, obj, "respawnTime", 15.0);
    base->range_radius = prop_f64(env, obj, "rangeRadius", 0.0);
    base->ep_damage_resistance = prop_f64(env, obj, "epDamageResistance", 0.0);
    base->attack_windup = prop_f64(env, obj, "attackWindup", 0.0);
    base->attack_clip = prop_f64(env, obj, "attackClip", 0.0);
    base->immunities = (uint32_t)prop_i32(env, obj, "immunities", 0);
    base->melee_apply = prop_bool(env, obj, "meleeApply", false);
    base->rank = (uint8_t)prop_i32(env, obj, "rank", SH_RANK_NORMAL);
}

static void parse_profile(napi_env env, napi_value obj, ShAttackProfile *p) {
    memset(p, 0, sizeof(*p));
    p->dmg_type = (uint8_t)prop_i32(env, obj, "dmgType", SH_DMG_PHYS);
    p->priority = (uint8_t)prop_i32(env, obj, "priority", SH_PRIO_NONE);
    p->ranged = prop_bool(env, obj, "ranged", false);
    p->can_hit_fly = prop_bool(env, obj, "canHitFly", false);
    p->ground_only = prop_bool(env, obj, "groundOnly", false);
    p->hit_sleep = prop_bool(env, obj, "hitSleep", false);
    p->block_free = prop_bool(env, obj, "blockFree", false);
    p->no_attack = prop_bool(env, obj, "noAttack", false);
    p->no_attack_unless_skill = prop_bool(env, obj, "noAttackUnlessSkill", false);
    p->all_in_range = prop_bool(env, obj, "allInRange", false);
    p->range_aoe = prop_bool(env, obj, "rangeAoe", false);
    p->is_heal = prop_bool(env, obj, "isHeal", false);
    p->heal_all = prop_bool(env, obj, "healAll", false);
    p->no_stop_move = prop_bool(env, obj, "noStopMove", false);
    p->max_targets = prop_i32(env, obj, "maxTargets", 1);
    p->multi_hit = prop_i32(env, obj, "multiHit", 1);
    p->dmg_mul = prop_f64(env, obj, "dmgMul", 1.0);
    p->splash_radius = prop_f64(env, obj, "splashRadius", 0.0);
    p->splash_mul = prop_f64(env, obj, "splashMul", 1.0);
    p->projectile_speed = prop_f64(env, obj, "projectileSpeed", 0.0);
    p->def_ignore_flat = prop_f64(env, obj, "defIgnoreFlat", 0.0);
    p->def_ignore_pct = prop_f64(env, obj, "defIgnorePct", 0.0);
    p->res_ignore_flat = prop_f64(env, obj, "resIgnoreFlat", 0.0);
    p->res_ignore_pct = prop_f64(env, obj, "resIgnorePct", 0.0);
    p->elem_id = prop_i32(env, obj, "elemId", -1);
    p->elem_ratio = prop_f64(env, obj, "elemRatio", 0.0);
}

static napi_value fn_battle_add_ally(napi_env env, napi_callback_info info) {
    size_t argc = 2; napi_value argv[2];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShBattle *b = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&b));
    napi_value o = argv[1];

    ShUnitBase base;
    napi_value vb = get_prop(env, o, "base");
    if (vb) parse_base(env, vb, &base);
    else parse_base(env, o, &base);

    ShAttackProfile prof;
    napi_value vp = get_prop(env, o, "profile");
    if (vp) parse_profile(env, vp, &prof);
    else parse_profile(env, o, &prof);

    ShSkill sk;
    memset(&sk, 0, sizeof(sk));
    sk.dmg_type_override = -1;
    napi_value vsk = get_prop(env, o, "skill");
    if (vsk) {
        napi_valuetype st;
        if (napi_typeof(env, vsk, &st) == napi_ok && st == napi_object) {
            sk.enabled = prop_bool(env, vsk, "enabled", true);
            sk.auto_cast = prop_bool(env, vsk, "autoCast", true);
            sk.sp_type = (uint8_t)prop_i32(env, vsk, "spType", 0);
            sk.sp_cost = prop_f64(env, vsk, "spCost", 20.0);
            sk.init_sp = prop_f64(env, vsk, "initSp", 0.0);
            sk.duration = prop_f64(env, vsk, "duration", 10.0);
            sk.atk_pct_bonus = prop_f64(env, vsk, "atkPctBonus", 0.0);
            sk.def_pct_bonus = prop_f64(env, vsk, "defPctBonus", 0.0);
            sk.aspd_bonus = prop_f64(env, vsk, "aspdBonus", 0.0);
            sk.dmg_mul_override = prop_f64(env, vsk, "dmgMulOverride", 0.0);
            sk.dmg_type_override = prop_i32(env, vsk, "dmgTypeOverride", -1);
            sk.max_targets_override = prop_i32(env, vsk, "maxTargetsOverride", 0);
            sk.range_extend_bonus = prop_i32(env, vsk, "rangeExtendBonus", 0);
        }
    }

    int32_t rel_rc[SH_MAX_RANGE_CELLS * 2];
    int32_t rel_n = 0;
    napi_value vr = get_prop(env, o, "range");
    if (vr) {
        bool is_arr = false;
        napi_is_array(env, vr, &is_arr);
        if (is_arr) {
            uint32_t len = 0;
            napi_get_array_length(env, vr, &len);
            if (len > SH_MAX_RANGE_CELLS) len = SH_MAX_RANGE_CELLS;
            for (uint32_t i = 0; i < len; i++) {
                napi_value pair, e0, e1;
                napi_get_element(env, vr, i, &pair);
                napi_get_element(env, pair, 0, &e0);
                napi_get_element(env, pair, 1, &e1);
                rel_rc[rel_n * 2] = get_i32(env, e0, 0);
                rel_rc[rel_n * 2 + 1] = get_i32(env, e1, 0);
                rel_n++;
            }
        }
    }

    int32_t slot = sh_battle_add_ally(
        b,
        prop_i32(env, o, "playerIdx", 0),
        (ShUnitKind)prop_i32(env, o, "kind", SH_KIND_OP),
        prop_i32(env, o, "r", 9),
        prop_i32(env, o, "c", 2),
        (ShDir)prop_i32(env, o, "dir", SH_DIR_RIGHT),
        prop_bool(env, o, "ground", true),
        &base, &prof, &sk, rel_rc, rel_n);
    napi_value out;
    CHECK_NAPI(env, napi_create_int32(env, slot, &out));
    return out;
}

static napi_value fn_battle_add_spawn(napi_env env, napi_callback_info info) {
    size_t argc = 2; napi_value argv[2];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShBattle *b = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&b));
    napi_value o = argv[1];

    ShSpawnEntry sp;
    memset(&sp, 0, sizeof(sp));
    sp.time = prop_f64(env, o, "time", 0.0);
    sp.player_idx = prop_i32(env, o, "playerIdx", 0);
    sp.def_id = prop_i32(env, o, "defId", 0);
    sp.x = prop_f64(env, o, "x", 10.0);
    sp.y = prop_f64(env, o, "y", 9.0);
    sp.motion = (uint8_t)prop_i32(env, o, "motion", SH_MOTION_GROUND);
    sp.is_boss = prop_bool(env, o, "isBoss", false);
    sp.precounted = prop_bool(env, o, "precounted", true);
    sp.block_weight = prop_i32(env, o, "blockWeight", 1);
    sp.lpr = prop_i32(env, o, "lpr", 1);

    napi_value vb = get_prop(env, o, "base");
    if (vb) parse_base(env, vb, &sp.base);
    else parse_base(env, o, &sp.base);

    napi_value vp = get_prop(env, o, "profile");
    if (vp) parse_profile(env, vp, &sp.profile);
    else parse_profile(env, o, &sp.profile);

    sp.route.allow_diagonal = prop_bool(env, o, "allowDiagonal", true);
    napi_value vl = get_prop(env, o, "legs");
    if (vl) {
        bool is_arr = false;
        napi_is_array(env, vl, &is_arr);
        if (is_arr) {
            uint32_t len = 0;
            napi_get_array_length(env, vl, &len);
            if (len > SH_MAX_ROUTE_LEGS) len = SH_MAX_ROUTE_LEGS;
            for (uint32_t i = 0; i < len; i++) {
                napi_value lo;
                napi_get_element(env, vl, i, &lo);
                ShRouteLeg *leg = &sp.route.legs[sp.route.leg_count++];
                leg->type = (uint8_t)prop_i32(env, lo, "type", SH_LEG_MOVE);
                leg->r = (int16_t)prop_i32(env, lo, "r", 9);
                leg->c = (int16_t)prop_i32(env, lo, "c", 2);
                leg->wait_time = prop_f64(env, lo, "waitTime", 0.0);
                leg->reach_offset_x = prop_f64(env, lo, "ox", 0.0);
                leg->reach_offset_y = prop_f64(env, lo, "oy", 0.0);
            }
        }
    }

    int32_t idx = sh_battle_add_spawn(b, &sp);
    napi_value out;
    CHECK_NAPI(env, napi_create_int32(env, idx, &out));
    return out;
}

static napi_value result_to_js(napi_env env, ShBattleResult r) {
    napi_value obj, v;
    CHECK_NAPI(env, napi_create_object(env, &obj));
    napi_create_double(env, r.time, &v); napi_set_named_property(env, obj, "time", v);
    napi_create_int32(env, r.tick_count, &v); napi_set_named_property(env, obj, "tickCount", v);
    napi_create_int32(env, r.reason, &v); napi_set_named_property(env, obj, "reason", v);
    napi_create_int32(env, r.killed, &v); napi_set_named_property(env, obj, "killed", v);
    napi_create_int32(env, r.total, &v); napi_set_named_property(env, obj, "total", v);
    napi_create_int32(env, r.leaked_count, &v); napi_set_named_property(env, obj, "leakedCount", v);
    napi_create_int32(env, r.unspawned_count, &v); napi_set_named_property(env, obj, "unspawnedCount", v);
    napi_create_uint32(env, r.state_hash, &v); napi_set_named_property(env, obj, "stateHash", v);
    napi_create_uint32(env, r.rng_state, &v); napi_set_named_property(env, obj, "rngState", v);
    napi_create_double(env, r.total_ally_dmg, &v); napi_set_named_property(env, obj, "totalAllyDmg", v);
    napi_create_double(env, r.total_ally_heal, &v); napi_set_named_property(env, obj, "totalAllyHeal", v);
    napi_create_double(env, r.shared_boss_hp, &v); napi_set_named_property(env, obj, "sharedBossHp", v);
    return obj;
}

static napi_value fn_battle_start(napi_env env, napi_callback_info info) {
    size_t argc = 1; napi_value argv[1];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShBattle *b = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&b));
    sh_battle_start(b);
    napi_value undef; napi_get_undefined(env, &undef);
    return undef;
}

static napi_value fn_battle_step(napi_env env, napi_callback_info info) {
    size_t argc = 1; napi_value argv[1];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShBattle *b = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&b));
    sh_battle_step(b);
    napi_value out;
    CHECK_NAPI(env, napi_get_boolean(env, b->finished, &out));
    return out;
}

static napi_value fn_battle_advance(napi_env env, napi_callback_info info) {
    size_t argc = 2; napi_value argv[2];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShBattle *b = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&b));
    int32_t ran = sh_battle_advance(b, argc > 1 ? get_i32(env, argv[1], 1) : 1);
    napi_value out;
    CHECK_NAPI(env, napi_create_int32(env, ran, &out));
    return out;
}

static napi_value fn_battle_run_to_end(napi_env env, napi_callback_info info) {
    size_t argc = 2; napi_value argv[2];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShBattle *b = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&b));
    double max_s = argc > 1 ? get_f64(env, argv[1], SH_MAX_BATTLE_TIME) : SH_MAX_BATTLE_TIME;
    return result_to_js(env, sh_battle_run_to_end(b, max_s));
}

static napi_value fn_battle_result(napi_env env, napi_callback_info info) {
    size_t argc = 1; napi_value argv[1];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShBattle *b = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&b));
    return result_to_js(env, sh_battle_result(b));
}

static napi_value fn_battle_state_hash(napi_env env, napi_callback_info info) {
    size_t argc = 1; napi_value argv[1];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShBattle *b = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&b));
    napi_value out;
    CHECK_NAPI(env, napi_create_uint32(env, sh_state_hash(b), &out));
    return out;
}

static bool unpack_base(const int32_t *iv, size_t ilen, size_t *ii,
                        const double *fv, size_t flen, size_t *fi, ShUnitBase *base) {
    if (*ii + 3 > ilen || *fi + 18 > flen) return false;
    memset(base, 0, sizeof(*base));
    base->immunities = (uint32_t)iv[(*ii)++];
    base->melee_apply = iv[(*ii)++] != 0;
    base->rank = (uint8_t)iv[(*ii)++];
    const double *f = fv + *fi;
    *fi += 18;
    base->max_hp = f[0];
    base->atk = f[1];
    base->def = f[2];
    base->res = f[3];
    base->aspd = f[4];
    base->bat = f[5];
    base->block_cnt = f[6];
    base->move_speed = f[7];
    base->sp_recovery = f[8];
    base->taunt_level = f[9];
    base->mass_level = f[10];
    base->hp_recovery_per_sec = f[11];
    base->cost = f[12];
    base->respawn_time = f[13];
    base->range_radius = f[14];
    base->ep_damage_resistance = f[15];
    base->attack_windup = f[16];
    base->attack_clip = f[17];
    return true;
}

static bool unpack_profile(const int32_t *iv, size_t ilen, size_t *ii,
                           const double *fv, size_t flen, size_t *fi, ShAttackProfile *p) {
    if (*ii + 6 > ilen || *fi + 9 > flen) return false;
    memset(p, 0, sizeof(*p));
    p->dmg_type = (uint8_t)iv[(*ii)++];
    p->priority = (uint8_t)iv[(*ii)++];
    uint32_t bm = (uint32_t)iv[(*ii)++];
    p->ranged = (bm & (1u << 0)) != 0u;
    p->can_hit_fly = (bm & (1u << 1)) != 0u;
    p->ground_only = (bm & (1u << 2)) != 0u;
    p->hit_sleep = (bm & (1u << 3)) != 0u;
    p->block_free = (bm & (1u << 4)) != 0u;
    p->no_attack = (bm & (1u << 5)) != 0u;
    p->no_attack_unless_skill = (bm & (1u << 6)) != 0u;
    p->all_in_range = (bm & (1u << 7)) != 0u;
    p->range_aoe = (bm & (1u << 8)) != 0u;
    p->is_heal = (bm & (1u << 9)) != 0u;
    p->heal_all = (bm & (1u << 10)) != 0u;
    p->no_stop_move = (bm & (1u << 11)) != 0u;
    p->max_targets = iv[(*ii)++];
    p->multi_hit = iv[(*ii)++];
    p->elem_id = iv[(*ii)++];
    const double *f = fv + *fi;
    *fi += 9;
    p->dmg_mul = f[0];
    p->splash_radius = f[1];
    p->splash_mul = f[2];
    p->projectile_speed = f[3];
    p->def_ignore_flat = f[4];
    p->def_ignore_pct = f[5];
    p->res_ignore_flat = f[6];
    p->res_ignore_pct = f[7];
    p->elem_ratio = f[8];
    return true;
}

/* Single-call zero-property-lookup binary battle creation:
 * battleCreatePacked(i32Buf, i32Len, f64Buf, f64Len, u8RowsOrNull) -> External<ShBattle> */
static napi_value fn_battle_create_packed(napi_env env, napi_callback_info info) {
    size_t argc = 5; napi_value argv[5];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    if (argc < 4) { napi_throw_type_error(env, NULL, "battleCreatePacked requires at least 4 arguments"); return NULL; }

    napi_typedarray_type itype, ftype;
    size_t icap = 0, fcap = 0;
    void *idata = NULL, *fdata = NULL;
    if (napi_get_typedarray_info(env, argv[0], &itype, &icap, &idata, NULL, NULL) != napi_ok || itype != napi_int32_array ||
        napi_get_typedarray_info(env, argv[2], &ftype, &fcap, &fdata, NULL, NULL) != napi_ok || ftype != napi_float64_array) {
        napi_throw_type_error(env, NULL, "Expected Int32Array and Float64Array");
        return NULL;
    }
    int32_t ilen_arg = get_i32(env, argv[1], (int32_t)icap);
    int32_t flen_arg = get_i32(env, argv[3], (int32_t)fcap);
    size_t ilen = (ilen_arg >= 0 && (size_t)ilen_arg <= icap) ? (size_t)ilen_arg : icap;
    size_t flen = (flen_arg >= 0 && (size_t)flen_arg <= fcap) ? (size_t)flen_arg : fcap;
    const int32_t *iv = (const int32_t *)idata;
    const double *fv = (const double *)fdata;

    if (ilen < 12 || flen < 7) { napi_throw_range_error(env, NULL, "Packed battle header truncated"); return NULL; }

    size_t ii = 0, fi = 0;
    ShBattleConfig cfg;
    sh_battle_config_default(&cfg);
    cfg.seed = (uint32_t)iv[ii++];
    cfg.kind = (uint8_t)iv[ii++];
    cfg.rect.r0 = iv[ii++];
    cfg.rect.r1 = iv[ii++];
    cfg.rect.c0 = iv[ii++];
    cfg.rect.c1 = iv[ii++];
    uint32_t cflags = (uint32_t)iv[ii++];
    cfg.auto_finish = (cflags & 1u) != 0u;
    cfg.row_bottom_up_deploy = (cflags & 2u) != 0u;
    cfg.has_shared_boss = (cflags & 4u) != 0u;
    bool has_rows = (cflags & 8u) != 0u;
    int32_t n_tiles = iv[ii++];
    int32_t n_obstacles = iv[ii++];
    int32_t n_players = iv[ii++];
    int32_t n_allies = iv[ii++];
    int32_t n_spawns = iv[ii++];

    cfg.time_limit = fv[fi++];
    cfg.dp_init = fv[fi++];
    cfg.dp_per_sec = fv[fi++];
    cfg.dp_max = fv[fi++];
    cfg.start_op_cooldown = fv[fi++];
    cfg.shared_boss_hp = fv[fi++];
    cfg.shared_boss_max_hp = fv[fi++];

    ShBattle *b = sh_battle_create(&cfg);
    if (!b) { napi_throw_error(env, NULL, "OOM"); return NULL; }
    sh_battle_reserve(b, n_allies + n_spawns, n_allies, n_spawns < 12 ? n_spawns : 12, n_spawns);

    if (has_rows && argc >= 5) {
        napi_typedarray_type utype;
        size_t ulen = 0;
        void *udata = NULL;
        if (napi_get_typedarray_info(env, argv[4], &utype, &ulen, &udata, NULL, NULL) == napi_ok &&
            utype == napi_uint8_array && ulen >= SH_TILES) {
            const uint8_t *u8 = (const uint8_t *)udata;
            char rbuf[SH_ROWS][SH_COLS + 1];
            const char *ptrs[SH_ROWS];
            for (int32_t r = 0; r < SH_ROWS; r++) {
                memcpy(rbuf[r], u8 + r * SH_COLS, SH_COLS);
                rbuf[r][SH_COLS] = '\0';
                ptrs[r] = rbuf[r];
            }
            sh_grid_load_default_rows(sh_battle_grid_mut(b), ptrs, SH_ROWS);
        }
    }

    for (int32_t i = 0; i < n_tiles; i++) {
        if (ii + 7 > ilen) { sh_battle_destroy(b); napi_throw_range_error(env, NULL, "Truncated tiles"); return NULL; }
        int32_t r = iv[ii++], c = iv[ii++];
        ShTile t = {
            (uint8_t)iv[ii++], (uint8_t)iv[ii++], (uint8_t)iv[ii++],
            (uint8_t)iv[ii++], (uint8_t)iv[ii++], 0
        };
        sh_grid_set_tile(sh_battle_grid_mut(b), r, c, t);
    }
    if (n_tiles > 0) sh_grid_finalize_tiles(sh_battle_grid_mut(b));

    for (int32_t i = 0; i < n_obstacles; i++) {
        if (ii + 3 > ilen) { sh_battle_destroy(b); napi_throw_range_error(env, NULL, "Truncated obstacles"); return NULL; }
        int32_t r = iv[ii++], c = iv[ii++], is_crate = iv[ii++];
        sh_grid_set_obstacle(sh_battle_grid_mut(b), r, c, true, is_crate != 0);
    }

    for (int32_t i = 0; i < n_players; i++) {
        if (ii + 4 > ilen) { sh_battle_destroy(b); napi_throw_range_error(env, NULL, "Truncated players"); return NULL; }
        int32_t pid = iv[ii++], coff = iv[ii++], mir = iv[ii++], cf = iv[ii++];
        sh_battle_add_player(b, pid, coff, mir != 0, cf != 0);
    }

    int32_t rel_rc[SH_MAX_RANGE_CELLS * 2];
    for (int32_t i = 0; i < n_allies; i++) {
        if (ii + 7 > ilen) { sh_battle_destroy(b); napi_throw_range_error(env, NULL, "Truncated ally"); return NULL; }
        int32_t p_idx = iv[ii++];
        ShUnitKind kind = (ShUnitKind)iv[ii++];
        int32_t r = iv[ii++], c = iv[ii++];
        ShDir dir = (ShDir)iv[ii++];
        bool ground = iv[ii++] != 0;
        int32_t rn = iv[ii++];
        if (rn < 0 || ii + (size_t)rn * 2 > ilen) { sh_battle_destroy(b); napi_throw_range_error(env, NULL, "Truncated ally range"); return NULL; }
        int32_t rkeep = rn < SH_MAX_RANGE_CELLS ? rn : SH_MAX_RANGE_CELLS;
        if (rkeep > 0) memcpy(rel_rc, iv + ii, (size_t)rkeep * 2 * sizeof(int32_t));
        ii += (size_t)rn * 2;

        ShUnitBase base;
        ShAttackProfile prof;
        if (!unpack_base(iv, ilen, &ii, fv, flen, &fi, &base) ||
            !unpack_profile(iv, ilen, &ii, fv, flen, &fi, &prof)) {
            sh_battle_destroy(b); napi_throw_range_error(env, NULL, "Truncated ally stats"); return NULL;
        }
        if (ii + 1 > ilen) { sh_battle_destroy(b); napi_throw_range_error(env, NULL, "Truncated ally skill flag"); return NULL; }
        int32_t has_sk = iv[ii++];
        ShSkill sk;
        memset(&sk, 0, sizeof(sk));
        sk.dmg_type_override = -1;
        if (has_sk) {
            if (ii + 4 > ilen || fi + 7 > flen) { sh_battle_destroy(b); napi_throw_range_error(env, NULL, "Truncated ally skill"); return NULL; }
            uint32_t sf = (uint32_t)iv[ii++];
            sk.enabled = (sf & 1u) != 0u;
            sk.auto_cast = (sf & 2u) != 0u;
            sk.has_can_hit_fly_override = (sf & 4u) != 0u;
            sk.can_hit_fly_override = (sf & 8u) != 0u;
            sk.sp_type = (uint8_t)((sf >> 8) & 0xFFu);
            sk.dmg_type_override = iv[ii++];
            sk.max_targets_override = iv[ii++];
            sk.range_extend_bonus = iv[ii++];
            sk.sp_cost = fv[fi++];
            sk.init_sp = fv[fi++];
            sk.duration = fv[fi++];
            sk.atk_pct_bonus = fv[fi++];
            sk.def_pct_bonus = fv[fi++];
            sk.aspd_bonus = fv[fi++];
            sk.dmg_mul_override = fv[fi++];
        }
        sh_battle_add_ally(b, p_idx, kind, r, c, dir, ground, &base, &prof, has_sk ? &sk : NULL, rel_rc, rkeep);
    }

    for (int32_t i = 0; i < n_spawns; i++) {
        if (ii + 7 > ilen || fi + 3 > flen) { sh_battle_destroy(b); napi_throw_range_error(env, NULL, "Truncated spawn"); return NULL; }
        ShSpawnEntry sp;
        memset(&sp, 0, sizeof(sp));
        sp.player_idx = iv[ii++];
        sp.def_id = iv[ii++];
        sp.motion = (uint8_t)iv[ii++];
        uint32_t sflags = (uint32_t)iv[ii++];
        sp.is_boss = (sflags & 1u) != 0u;
        sp.precounted = (sflags & 2u) != 0u;
        sp.route.allow_diagonal = (sflags & 4u) != 0u;
        sp.block_weight = iv[ii++];
        sp.lpr = iv[ii++];
        int32_t leg_n = iv[ii++];
        sp.time = fv[fi++];
        sp.x = fv[fi++];
        sp.y = fv[fi++];
        if (leg_n < 0 || ii + (size_t)leg_n * 3 > ilen || fi + (size_t)leg_n * 3 > flen) {
            sh_battle_destroy(b); napi_throw_range_error(env, NULL, "Truncated spawn legs"); return NULL;
        }
        for (int32_t l = 0; l < leg_n; l++) {
            int32_t lt = iv[ii++], lr = iv[ii++], lc = iv[ii++];
            double wt = fv[fi++], ox = fv[fi++], oy = fv[fi++];
            if (sp.route.leg_count < SH_MAX_ROUTE_LEGS) {
                ShRouteLeg *leg = &sp.route.legs[sp.route.leg_count++];
                leg->type = (uint8_t)lt;
                leg->r = (int16_t)lr;
                leg->c = (int16_t)lc;
                leg->wait_time = wt;
                leg->reach_offset_x = ox;
                leg->reach_offset_y = oy;
            }
        }
        if (!unpack_base(iv, ilen, &ii, fv, flen, &fi, &sp.base) ||
            !unpack_profile(iv, ilen, &ii, fv, flen, &fi, &sp.profile)) {
            sh_battle_destroy(b); napi_throw_range_error(env, NULL, "Truncated spawn stats"); return NULL;
        }
        sh_battle_add_spawn(b, &sp);
    }

    napi_value ext;
    CHECK_NAPI(env, napi_create_external(env, b, battle_finalizer, NULL, &ext));
    return ext;
}

/* =========================================================================
 * Shared Stage Grid & Multi-Threaded Battle Pool Exports
 * ========================================================================= */

static void pool_finalizer(napi_env env, void *data, void *hint) {
    (void)env; (void)hint;
    sh_pool_destroy((ShBattlePool *)data);
}

static napi_value fn_grid_prewarm(napi_env env, napi_callback_info info) {
    size_t argc = 1; napi_value argv[1];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShGrid *g = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&g));
    sh_grid_prewarm(g);
    napi_value undef; napi_get_undefined(env, &undef);
    return undef;
}

static napi_value fn_battle_attach_shared_grid(napi_env env, napi_callback_info info) {
    size_t argc = 2; napi_value argv[2];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShBattle *b = NULL;
    ShGrid *g = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&b));
    CHECK_NAPI(env, napi_get_value_external(env, argv[1], (void **)&g));
    sh_battle_attach_shared_grid(b, g);
    napi_value undef; napi_get_undefined(env, &undef);
    return undef;
}

static napi_value fn_battle_reserve(napi_env env, napi_callback_info info) {
    size_t argc = 5; napi_value argv[5];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShBattle *b = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&b));
    bool ok = sh_battle_reserve(
        b,
        argc > 1 ? get_i32(env, argv[1], 0) : 0,
        argc > 2 ? get_i32(env, argv[2], 0) : 0,
        argc > 3 ? get_i32(env, argv[3], 0) : 0,
        argc > 4 ? get_i32(env, argv[4], 0) : 0);
    napi_value out;
    CHECK_NAPI(env, napi_get_boolean(env, ok, &out));
    return out;
}

static napi_value fn_battle_reset(napi_env env, napi_callback_info info) {
    size_t argc = 2; napi_value argv[2];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShBattle *b = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&b));
    uint32_t seed = argc > 1 ? get_u32(env, argv[1], b->cfg.seed) : b->cfg.seed;
    sh_battle_reset(b, seed);
    napi_value undef; napi_get_undefined(env, &undef);
    return undef;
}

static napi_value fn_pool_create(napi_env env, napi_callback_info info) {
    size_t argc = 1; napi_value argv[1];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    int32_t nt = argc > 0 ? get_i32(env, argv[0], 4) : 4;
    ShBattlePool *p = sh_pool_create(nt);
    if (!p) { napi_throw_error(env, NULL, "Failed to create battle pool"); return NULL; }
    napi_value ext;
    CHECK_NAPI(env, napi_create_external(env, p, pool_finalizer, NULL, &ext));
    return ext;
}

static napi_value fn_pool_step_batch(napi_env env, napi_callback_info info) {
    size_t argc = 3; napi_value argv[3];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShBattlePool *p = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&p));
    uint32_t len = 0;
    CHECK_NAPI(env, napi_get_array_length(env, argv[1], &len));
    int32_t ticks = argc > 2 ? get_i32(env, argv[2], 1) : 1;
    if (len > 0 && ticks > 0) {
        ShBattle *small_buf[64];
        ShBattle **arr = len <= 64 ? small_buf : (ShBattle **)malloc((size_t)len * sizeof(ShBattle *));
        if (!arr) { napi_throw_error(env, NULL, "OOM"); return NULL; }
        for (uint32_t i = 0; i < len; i++) {
            napi_value el;
            napi_get_element(env, argv[1], i, &el);
            void *ptr = NULL;
            napi_get_value_external(env, el, &ptr);
            arr[i] = (ShBattle *)ptr;
        }
        sh_pool_step_batch(p, arr, (int32_t)len, ticks);
        if (arr != small_buf) free(arr);
    }
    napi_value undef; napi_get_undefined(env, &undef);
    return undef;
}

static napi_value fn_pool_run_batch(napi_env env, napi_callback_info info) {
    size_t argc = 3; napi_value argv[3];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShBattlePool *p = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&p));
    uint32_t len = 0;
    CHECK_NAPI(env, napi_get_array_length(env, argv[1], &len));
    double max_s = argc > 2 ? get_f64(env, argv[2], SH_MAX_BATTLE_TIME) : SH_MAX_BATTLE_TIME;
    napi_value out_arr;
    CHECK_NAPI(env, napi_create_array_with_length(env, len, &out_arr));
    if (len > 0) {
        ShBattle **arr = (ShBattle **)malloc((size_t)len * sizeof(ShBattle *));
        ShBattleResult *res = (ShBattleResult *)malloc((size_t)len * sizeof(ShBattleResult));
        if (!arr || !res) { free(arr); free(res); napi_throw_error(env, NULL, "OOM"); return NULL; }
        for (uint32_t i = 0; i < len; i++) {
            napi_value el;
            napi_get_element(env, argv[1], i, &el);
            void *ptr = NULL;
            napi_get_value_external(env, el, &ptr);
            arr[i] = (ShBattle *)ptr;
        }
        sh_pool_run_batch(p, arr, (int32_t)len, max_s, res);
        for (uint32_t i = 0; i < len; i++) {
            napi_set_element(env, out_arr, i, result_to_js(env, res[i]));
        }
        free(arr);
        free(res);
    }
    return out_arr;
}

/* =========================================================================
 * RL Zero-Copy Float32Array SIMD Kernel Exports
 * ========================================================================= */

static bool get_f32_ptr(napi_env env, napi_value v, float **ptr, size_t *len) {
    napi_typedarray_type type;
    void *data = NULL;
    if (napi_get_typedarray_info(env, v, &type, len, &data, NULL, NULL) != napi_ok) return false;
    if (type != napi_float32_array) return false;
    *ptr = (float *)data;
    return true;
}

static napi_value fn_rl_cpu_features(napi_env env, napi_callback_info info) {
    (void)info;
    napi_value out;
    CHECK_NAPI(env, napi_create_uint32(env, sh_rl_cpu_features(), &out));
    return out;
}

static napi_value fn_rl_sgemm_nt(napi_env env, napi_callback_info info) {
    size_t argc = 7; napi_value argv[7];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    float *a = NULL, *b = NULL, *bias = NULL, *c = NULL;
    size_t la = 0, lb = 0, lbias = 0, lc = 0;
    if (!get_f32_ptr(env, argv[0], &a, &la) || !get_f32_ptr(env, argv[1], &b, &lb) || !get_f32_ptr(env, argv[3], &c, &lc)) {
        napi_throw_type_error(env, NULL, "Expected Float32Array arguments");
        return NULL;
    }
    napi_valuetype bt;
    if (napi_typeof(env, argv[2], &bt) == napi_ok && bt == napi_object) {
        get_f32_ptr(env, argv[2], &bias, &lbias);
    }
    int32_t M = get_i32(env, argv[4], 0);
    int32_t N = get_i32(env, argv[5], 0);
    int32_t K = get_i32(env, argv[6], 0);
    if (M > 0 && N > 0 && K > 0 && (size_t)M * (size_t)K <= la && (size_t)N * (size_t)K <= lb && (size_t)M * (size_t)N <= lc) {
        sh_rl_sgemm_nt(a, b, bias, c, M, N, K);
    }
    napi_value undef; napi_get_undefined(env, &undef);
    return undef;
}

static napi_value fn_rl_layernorm(napi_env env, napi_callback_info info) {
    size_t argc = 7; napi_value argv[7];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    float *x = NULL, *g = NULL, *bt = NULL, *o = NULL;
    size_t lx = 0, lg = 0, lbt = 0, lo = 0;
    if (!get_f32_ptr(env, argv[0], &x, &lx) || !get_f32_ptr(env, argv[3], &o, &lo)) {
        napi_throw_type_error(env, NULL, "Expected Float32Array arguments");
        return NULL;
    }
    get_f32_ptr(env, argv[1], &g, &lg);
    get_f32_ptr(env, argv[2], &bt, &lbt);
    sh_rl_layernorm(x, g, bt, o, get_i32(env, argv[4], 0), get_i32(env, argv[5], 0), (float)get_f64(env, argv[6], 1e-5));
    napi_value undef; napi_get_undefined(env, &undef);
    return undef;
}

static napi_value fn_rl_gelu_inplace(napi_env env, napi_callback_info info) {
    size_t argc = 2; napi_value argv[2];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    float *x = NULL; size_t lx = 0;
    if (!get_f32_ptr(env, argv[0], &x, &lx)) {
        napi_throw_type_error(env, NULL, "Expected Float32Array");
        return NULL;
    }
    int32_t n = argc > 1 ? get_i32(env, argv[1], (int32_t)lx) : (int32_t)lx;
    if (n > (int32_t)lx) n = (int32_t)lx;
    sh_rl_gelu_inplace(x, n);
    napi_value undef; napi_get_undefined(env, &undef);
    return undef;
}

/* =========================================================================
 * Combat Wire, Pool Topology, Network Packet Stack & Coop Lobby Bindings
 * ========================================================================= */

static bool get_bytes_arg(napi_env env, napi_value v, uint8_t **out_ptr, size_t *out_len) {
    bool is_buf = false;
    if (napi_is_buffer(env, v, &is_buf) == napi_ok && is_buf) {
        void *p = NULL; size_t n = 0;
        if (napi_get_buffer_info(env, v, &p, &n) == napi_ok) {
            *out_ptr = (uint8_t *)p; *out_len = n; return true;
        }
    }
    bool is_ta = false;
    if (napi_is_typedarray(env, v, &is_ta) == napi_ok && is_ta) {
        napi_typedarray_type tt; size_t len = 0; void *data = NULL;
        if (napi_get_typedarray_info(env, v, &tt, &len, &data, NULL, NULL) == napi_ok &&
            (tt == napi_uint8_array || tt == napi_uint8_clamped_array)) {
            *out_ptr = (uint8_t *)data; *out_len = len; return true;
        }
    }
    return false;
}

static napi_value fn_pool_numa_nodes(napi_env env, napi_callback_info info) {
    size_t argc = 1; napi_value argv[1];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShBattlePool *p = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&p));
    napi_value out; napi_create_int32(env, sh_pool_numa_nodes(p), &out);
    return out;
}

static napi_value fn_battle_emit_snap(napi_env env, napi_callback_info info) {
    size_t argc = 2; napi_value argv[2];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShBattle *b = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&b));
    char fid[64] = "f0"; size_t fid_len = 0;
    if (argc > 1) napi_get_value_string_utf8(env, argv[1], fid, sizeof(fid), &fid_len);
    char stack_buf[8192];
    size_t need = sh_wire_emit_snap(b, fid, stack_buf, sizeof(stack_buf));
    if (need < sizeof(stack_buf)) {
        napi_value out; napi_create_string_utf8(env, stack_buf, need, &out);
        return out;
    }
    char *heap = (char *)malloc(need + 1);
    if (!heap) return NULL;
    size_t actual = sh_wire_emit_snap(b, fid, heap, need + 1);
    napi_value out; napi_create_string_utf8(env, heap, actual, &out);
    free(heap);
    return out;
}

static napi_value fn_battle_emit_sync(napi_env env, napi_callback_info info) {
    size_t argc = 2; napi_value argv[2];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShBattle *b = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&b));
    char bid[64] = "b0"; size_t bid_len = 0;
    if (argc > 1) napi_get_value_string_utf8(env, argv[1], bid, sizeof(bid), &bid_len);
    char buf[256];
    size_t n = sh_wire_emit_sync(b, bid, buf, sizeof(buf));
    napi_value out; napi_create_string_utf8(env, buf, n, &out);
    return out;
}

static napi_value fn_battle_emit_damage(napi_env env, napi_callback_info info) {
    size_t argc = 4; napi_value argv[4];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShBattle *b = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&b));
    char fid[64] = "f0", kind[32] = "normal"; size_t l = 0;
    if (argc > 1) napi_get_value_string_utf8(env, argv[1], fid, sizeof(fid), &l);
    if (argc > 2) napi_get_value_string_utf8(env, argv[2], kind, sizeof(kind), &l);
    int32_t rnd = argc > 3 ? get_i32(env, argv[3], 1) : 1;
    char stack_buf[4096];
    size_t need = sh_wire_emit_damage(b, fid, kind, rnd, NULL, stack_buf, sizeof(stack_buf));
    if (need < sizeof(stack_buf)) {
        napi_value out; napi_create_string_utf8(env, stack_buf, need, &out);
        return out;
    }
    char *heap = (char *)malloc(need + 1);
    if (!heap) return NULL;
    size_t actual = sh_wire_emit_damage(b, fid, kind, rnd, NULL, heap, need + 1);
    napi_value out; napi_create_string_utf8(env, heap, actual, &out);
    free(heap);
    return out;
}

static napi_value fn_ws_mask_inplace(napi_env env, napi_callback_info info) {
    size_t argc = 2; napi_value argv[2];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    uint8_t *ptr = NULL; size_t len = 0;
    if (!get_bytes_arg(env, argv[0], &ptr, &len)) {
        napi_throw_type_error(env, NULL, "Expected Buffer or Uint8Array");
        return NULL;
    }
    uint32_t key = argc > 1 ? get_u32(env, argv[1], 0u) : 0u;
    sh_ws_mask_inplace(ptr, len, key);
    napi_value undef; napi_get_undefined(env, &undef);
    return undef;
}

static napi_value fn_utf8_valid(napi_env env, napi_callback_info info) {
    size_t argc = 1; napi_value argv[1];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    uint8_t *ptr = NULL; size_t len = 0;
    if (!get_bytes_arg(env, argv[0], &ptr, &len)) {
        napi_throw_type_error(env, NULL, "Expected Buffer or Uint8Array");
        return NULL;
    }
    napi_value out; napi_get_boolean(env, sh_utf8_valid(ptr, len), &out);
    return out;
}

static napi_value fn_net_inspect_frame(napi_env env, napi_callback_info info) {
    size_t argc = 1; napi_value argv[1];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    uint8_t *ptr = NULL; size_t len = 0;
    if (!get_bytes_arg(env, argv[0], &ptr, &len)) {
        napi_throw_type_error(env, NULL, "Expected Buffer or Uint8Array");
        return NULL;
    }
    ShFrameInspect ins;
    sh_net_inspect_frame(ptr, len, &ins);
    napi_value obj, v;
    napi_create_object(env, &obj);
    napi_get_boolean(env, ins.valid_utf8, &v); napi_set_named_property(env, obj, "validUtf8", v);
    napi_get_boolean(env, ins.valid_object, &v); napi_set_named_property(env, obj, "validObject", v);
    if (ins.has_type && ins.type_ptr) {
        napi_create_string_utf8(env, (const char *)ins.type_ptr, ins.type_len, &v);
    } else {
        napi_get_null(env, &v);
    }
    napi_set_named_property(env, obj, "type", v);
    napi_get_boolean(env, ins.is_compressible, &v); napi_set_named_property(env, obj, "isCompressible", v);
    napi_get_boolean(env, ins.is_heavy, &v); napi_set_named_property(env, obj, "isHeavy", v);
    napi_get_boolean(env, ins.is_state_kind, &v); napi_set_named_property(env, obj, "isStateKind", v);
    napi_get_boolean(env, ins.is_terminal_public, &v); napi_set_named_property(env, obj, "isTerminalPublic", v);
    return obj;
}

static napi_value fn_json_hash_ignore_server_now(napi_env env, napi_callback_info info) {
    size_t argc = 1; napi_value argv[1];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    uint8_t *ptr = NULL; size_t len = 0;
    if (!get_bytes_arg(env, argv[0], &ptr, &len)) {
        napi_throw_type_error(env, NULL, "Expected Buffer or Uint8Array");
        return NULL;
    }
    uint64_t h = sh_json_hash_ignore_server_now(ptr, len);
    napi_value out; napi_create_bigint_uint64(env, h, &out);
    return out;
}

static void delta_finalizer(napi_env env, void *data, void *hint) {
    (void)env; (void)hint;
    sh_delta_destroy((ShStateDelta *)data);
}

static napi_value fn_state_delta_create(napi_env env, napi_callback_info info) {
    size_t argc = 1; napi_value argv[1];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    uint32_t cap = argc > 0 ? get_u32(env, argv[0], 256u) : 256u;
    ShStateDelta *eng = sh_delta_create(cap);
    if (!eng) return NULL;
    napi_value ext;
    CHECK_NAPI(env, napi_create_external(env, eng, delta_finalizer, NULL, &ext));
    return ext;
}

static napi_value fn_state_delta_enable(napi_env env, napi_callback_info info) {
    size_t argc = 3; napi_value argv[3];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShStateDelta *eng = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&eng));
    uint32_t sid = get_u32(env, argv[1], 0u);
    bool en = get_bool(env, argv[2], true);
    sh_delta_socket_enable(eng, sid, en);
    napi_value undef; napi_get_undefined(env, &undef);
    return undef;
}

static napi_value fn_state_delta_reset_socket(napi_env env, napi_callback_info info) {
    size_t argc = 2; napi_value argv[2];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShStateDelta *eng = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&eng));
    sh_delta_socket_reset(eng, get_u32(env, argv[1], 0u));
    napi_value undef; napi_get_undefined(env, &undef);
    return undef;
}

static napi_value fn_state_delta_intern(napi_env env, napi_callback_info info) {
    size_t argc = 3; napi_value argv[3];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShStateDelta *eng = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&eng));
    ShStateKind kind = (ShStateKind)get_i32(env, argv[1], 0);
    uint8_t *ptr = NULL; size_t len = 0;
    if (!get_bytes_arg(env, argv[2], &ptr, &len)) {
        napi_throw_type_error(env, NULL, "Expected Buffer or Uint8Array");
        return NULL;
    }
    uint64_t sid = sh_delta_intern_snap(eng, kind, ptr, len);
    napi_value out; napi_create_bigint_uint64(env, sid, &out);
    return out;
}

static napi_value fn_state_delta_release(napi_env env, napi_callback_info info) {
    size_t argc = 2; napi_value argv[2];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShStateDelta *eng = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&eng));
    uint64_t snap_id = 0; bool lossless = false;
    CHECK_NAPI(env, napi_get_value_bigint_uint64(env, argv[1], &snap_id, &lossless));
    sh_delta_release_snap(eng, snap_id);
    napi_value undef; napi_get_undefined(env, &undef);
    return undef;
}

static napi_value fn_state_delta_prepare_batch(napi_env env, napi_callback_info info) {
    size_t argc = 4; napi_value argv[4];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShStateDelta *eng = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&eng));
    ShStateKind kind = (ShStateKind)get_i32(env, argv[1], 0);
    uint64_t snap_id = 0; bool lossless = false;
    CHECK_NAPI(env, napi_get_value_bigint_uint64(env, argv[2], &snap_id, &lossless));
    napi_typedarray_type tt; size_t scount = 0; void *sdata = NULL;
    CHECK_NAPI(env, napi_get_typedarray_info(env, argv[3], &tt, &scount, &sdata, NULL, NULL));
    if (tt != napi_uint32_array) {
        napi_throw_type_error(env, NULL, "Expected Uint32Array of socket IDs");
        return NULL;
    }
    uint32_t max_g = (uint32_t)(scount > 0 ? scount : 1);
    ShDeltaGroup stack_g[64];
    uint32_t stack_s[64];
    ShDeltaGroup *groups = max_g <= 64 ? stack_g : (ShDeltaGroup *)malloc(max_g * sizeof(ShDeltaGroup));
    uint32_t *scratch = max_g <= 64 ? stack_s : (uint32_t *)malloc(max_g * sizeof(uint32_t));
    uint32_t gcount = 0;
    ShDeltaStatus st = sh_delta_prepare_batch(eng, kind, snap_id, (const uint32_t *)sdata,
                                              (uint32_t)scount, groups, max_g, &gcount, scratch);
    napi_value arr;
    napi_create_array_with_length(env, st == SH_DELTA_OK ? gcount : 0, &arr);
    if (st == SH_DELTA_OK) {
        for (uint32_t i = 0; i < gcount; i++) {
            napi_value item, wbuf, tbuf, v;
            napi_create_object(env, &item);
            void *cp = NULL;
            napi_create_buffer_copy(env, groups[i].wire_len, groups[i].wire_ptr, &cp, &wbuf);
            napi_set_named_property(env, item, "wire", wbuf);
            napi_get_boolean(env, groups[i].is_delta, &v); napi_set_named_property(env, item, "isDelta", v);
            napi_get_boolean(env, groups[i].is_plain, &v); napi_set_named_property(env, item, "isPlain", v);
            napi_get_boolean(env, !groups[i].is_delta && !groups[i].is_plain, &v); napi_set_named_property(env, item, "isFull", v);
            napi_value ab; void *abp = NULL;
            napi_create_arraybuffer(env, groups[i].socket_count * sizeof(uint32_t), &abp, &ab);
            if (groups[i].socket_count > 0) {
                memcpy(abp, groups[i].socket_ids, groups[i].socket_count * sizeof(uint32_t));
            }
            napi_create_typedarray(env, napi_uint32_array, groups[i].socket_count, ab, 0, &tbuf);
            napi_set_named_property(env, item, "targets", tbuf);
            napi_set_element(env, arr, i, item);
        }
    }
    if (groups != stack_g) free(groups);
    if (scratch != stack_s) free(scratch);
    return arr;
}

static napi_value fn_state_delta_commit(napi_env env, napi_callback_info info) {
    size_t argc = 4; napi_value argv[4];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShStateDelta *eng = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&eng));
    uint32_t sock_id = get_u32(env, argv[1], 0u);
    ShStateKind kind = (ShStateKind)get_i32(env, argv[2], 0);
    uint64_t snap_id = 0; bool lossless = false;
    CHECK_NAPI(env, napi_get_value_bigint_uint64(env, argv[3], &snap_id, &lossless));
    sh_delta_commit(eng, sock_id, kind, snap_id);
    napi_value undef; napi_get_undefined(env, &undef);
    return undef;
}

static void lobby_finalizer(napi_env env, void *data, void *hint) {
    (void)env; (void)hint;
    sh_lobby_destroy((ShLobby *)data);
}

static napi_value fn_lobby_create(napi_env env, napi_callback_info info) {
    size_t argc = 2; napi_value argv[2];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    uint32_t isess = argc > 0 ? get_u32(env, argv[0], 256u) : 256u;
    uint32_t iroom = argc > 1 ? get_u32(env, argv[1], 64u) : 64u;
    ShLobby *l = sh_lobby_create(isess, iroom);
    if (!l) return NULL;
    napi_value ext;
    CHECK_NAPI(env, napi_create_external(env, l, lobby_finalizer, NULL, &ext));
    return ext;
}

static napi_value fn_lobby_register_session(napi_env env, napi_callback_info info) {
    size_t argc = 5; napi_value argv[5];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShLobby *l = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&l));
    char pid[32] = "", name[48] = ""; size_t ln = 0;
    napi_get_value_string_utf8(env, argv[1], pid, sizeof(pid), &ln);
    napi_get_value_string_utf8(env, argv[2], name, sizeof(name), &ln);
    uint64_t addr = (uint64_t)get_u32(env, argv[3], 0u);
    int64_t now_ms = (int64_t)get_f64(env, argv[4], 0.0);
    ShLobbyErr err = SH_LOBBY_OK;
    int32_t idx = sh_lobby_register_session(l, pid, name, addr, false, now_ms, &err);
    napi_value out; napi_create_int32(env, idx, &out);
    return out;
}

static napi_value fn_lobby_create_room(napi_env env, napi_callback_info info) {
    size_t argc = 7; napi_value argv[7];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShLobby *l = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&l));
    int32_t host_idx = get_i32(env, argv[1], -1);
    ShLobbyRoomCreateOpts opts;
    memset(&opts, 0, sizeof(opts));
    opts.mode = (uint8_t)get_i32(env, argv[2], SH_ROOM_COOP);
    opts.difficulty = (uint8_t)get_i32(env, argv[3], SH_DIFF_FUNNY);
    opts.capacity = (uint8_t)get_i32(env, argv[4], 4);
    opts.listed = get_bool(env, argv[5], false);
    opts.enemy_hp_mul_x100 = 100;
    opts.enemy_atk_mul_x100 = 100;
    int64_t now_ms = (int64_t)get_f64(env, argv[6], 0.0);
    ShLobbyErr err = SH_LOBBY_OK;
    int32_t ridx = sh_lobby_create_room(l, host_idx, &opts, now_ms, &err);
    napi_value obj, v;
    napi_create_object(env, &obj);
    napi_create_int32(env, ridx, &v); napi_set_named_property(env, obj, "roomIdx", v);
    napi_create_int32(env, (int32_t)err, &v); napi_set_named_property(env, obj, "err", v);
    const ShRoom *r = ridx >= 0 ? sh_lobby_get_room(l, ridx) : NULL;
    if (r) {
        char code[5]; sh_room_code_unpack(r->code_key, code);
        napi_create_string_utf8(env, code, 4, &v);
    } else {
        napi_get_null(env, &v);
    }
    napi_set_named_property(env, obj, "code", v);
    return obj;
}

static napi_value fn_lobby_list_rooms_json(napi_env env, napi_callback_info info) {
    size_t argc = 1; napi_value argv[1];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShLobby *l = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&l));
    char buf[32768];
    int32_t n = sh_lobby_emit_room_list_json(l, buf, sizeof(buf));
    if (n < 0) n = 0;
    napi_value out; napi_create_string_utf8(env, buf, (size_t)n, &out);
    return out;
}

static napi_value fn_lobby_emit_presence_json(napi_env env, napi_callback_info info) {
    size_t argc = 3; napi_value argv[3];
    CHECK_NAPI(env, napi_get_cb_info(env, info, &argc, argv, NULL, NULL));
    ShLobby *l = NULL;
    CHECK_NAPI(env, napi_get_value_external(env, argv[0], (void **)&l));
    uint64_t seq = (uint64_t)get_f64(env, argv[1], 1.0);
    int64_t now_ms = (int64_t)get_f64(env, argv[2], 0.0);
    char buf[256];
    int32_t n = sh_lobby_emit_presence_json(l, seq, now_ms, buf, sizeof(buf));
    if (n < 0) n = 0;
    napi_value out; napi_create_string_utf8(env, buf, (size_t)n, &out);
    return out;
}

static napi_value Init(napi_env env, napi_value exports) {
    napi_property_descriptor props[] = {
        { "hypot", NULL, fn_hypot, NULL, NULL, NULL, napi_default, NULL },
        { "roundHalfEven", NULL, fn_round_half_even, NULL, NULL, NULL, napi_default, NULL },
        { "powi", NULL, fn_powi, NULL, NULL, NULL, napi_default, NULL },
        { "sin", NULL, fn_sin, NULL, NULL, NULL, napi_default, NULL },
        { "cos", NULL, fn_cos, NULL, NULL, NULL, napi_default, NULL },
        { "atan2", NULL, fn_atan2, NULL, NULL, NULL, napi_default, NULL },
        { "rngDeriveSeed", NULL, fn_rng_derive_seed, NULL, NULL, NULL, napi_default, NULL },
        { "rngStepBatch", NULL, fn_rng_step_batch, NULL, NULL, NULL, napi_default, NULL },
        { "gridCreate", NULL, fn_grid_create, NULL, NULL, NULL, napi_default, NULL },
        { "gridSetTile", NULL, fn_grid_set_tile, NULL, NULL, NULL, napi_default, NULL },
        { "gridFinalize", NULL, fn_grid_finalize, NULL, NULL, NULL, napi_default, NULL },
        { "gridPrewarm", NULL, fn_grid_prewarm, NULL, NULL, NULL, napi_default, NULL },
        { "gridSetObstacle", NULL, fn_grid_set_obstacle, NULL, NULL, NULL, napi_default, NULL },
        { "gridWaypoints", NULL, fn_grid_waypoints, NULL, NULL, NULL, napi_default, NULL },
        { "gridFindPath", NULL, fn_grid_find_path, NULL, NULL, NULL, napi_default, NULL },
        { "gridFieldLength", NULL, fn_grid_field_length, NULL, NULL, NULL, napi_default, NULL },
        { "gridStraightClear", NULL, fn_grid_straight_clear, NULL, NULL, NULL, napi_default, NULL },
        { "mitigate", NULL, fn_mitigate, NULL, NULL, NULL, napi_default, NULL },
        { "battleCreate", NULL, fn_battle_create, NULL, NULL, NULL, napi_default, NULL },
        { "battleCreatePacked", NULL, fn_battle_create_packed, NULL, NULL, NULL, napi_default, NULL },
        { "battleAttachSharedGrid", NULL, fn_battle_attach_shared_grid, NULL, NULL, NULL, napi_default, NULL },
        { "battleReserve", NULL, fn_battle_reserve, NULL, NULL, NULL, napi_default, NULL },
        { "battleReset", NULL, fn_battle_reset, NULL, NULL, NULL, napi_default, NULL },
        { "battleEmitSnap", NULL, fn_battle_emit_snap, NULL, NULL, NULL, napi_default, NULL },
        { "battleEmitSync", NULL, fn_battle_emit_sync, NULL, NULL, NULL, napi_default, NULL },
        { "battleEmitDamage", NULL, fn_battle_emit_damage, NULL, NULL, NULL, napi_default, NULL },
        { "poolCreate", NULL, fn_pool_create, NULL, NULL, NULL, napi_default, NULL },
        { "poolNumaNodes", NULL, fn_pool_numa_nodes, NULL, NULL, NULL, napi_default, NULL },
        { "poolStepBatch", NULL, fn_pool_step_batch, NULL, NULL, NULL, napi_default, NULL },
        { "poolRunBatch", NULL, fn_pool_run_batch, NULL, NULL, NULL, napi_default, NULL },
        { "battleLoadRows", NULL, fn_battle_load_rows, NULL, NULL, NULL, napi_default, NULL },
        { "battleSetTile", NULL, fn_battle_set_tile, NULL, NULL, NULL, napi_default, NULL },
        { "battleSetObstacle", NULL, fn_battle_set_obstacle, NULL, NULL, NULL, napi_default, NULL },
        { "battleAddPlayer", NULL, fn_battle_add_player, NULL, NULL, NULL, napi_default, NULL },
        { "battleAddAlly", NULL, fn_battle_add_ally, NULL, NULL, NULL, napi_default, NULL },
        { "battleAddSpawn", NULL, fn_battle_add_spawn, NULL, NULL, NULL, napi_default, NULL },
        { "battleStart", NULL, fn_battle_start, NULL, NULL, NULL, napi_default, NULL },
        { "battleStep", NULL, fn_battle_step, NULL, NULL, NULL, napi_default, NULL },
        { "battleAdvance", NULL, fn_battle_advance, NULL, NULL, NULL, napi_default, NULL },
        { "battleRunToEnd", NULL, fn_battle_run_to_end, NULL, NULL, NULL, napi_default, NULL },
        { "battleResult", NULL, fn_battle_result, NULL, NULL, NULL, napi_default, NULL },
        { "battleStateHash", NULL, fn_battle_state_hash, NULL, NULL, NULL, napi_default, NULL },
        { "wsMaskInplace", NULL, fn_ws_mask_inplace, NULL, NULL, NULL, napi_default, NULL },
        { "utf8Valid", NULL, fn_utf8_valid, NULL, NULL, NULL, napi_default, NULL },
        { "netInspectFrame", NULL, fn_net_inspect_frame, NULL, NULL, NULL, napi_default, NULL },
        { "jsonHashIgnoreServerNow", NULL, fn_json_hash_ignore_server_now, NULL, NULL, NULL, napi_default, NULL },
        { "stateDeltaCreate", NULL, fn_state_delta_create, NULL, NULL, NULL, napi_default, NULL },
        { "stateDeltaEnable", NULL, fn_state_delta_enable, NULL, NULL, NULL, napi_default, NULL },
        { "stateDeltaResetSocket", NULL, fn_state_delta_reset_socket, NULL, NULL, NULL, napi_default, NULL },
        { "stateDeltaIntern", NULL, fn_state_delta_intern, NULL, NULL, NULL, napi_default, NULL },
        { "stateDeltaRelease", NULL, fn_state_delta_release, NULL, NULL, NULL, napi_default, NULL },
        { "stateDeltaPrepareBatch", NULL, fn_state_delta_prepare_batch, NULL, NULL, NULL, napi_default, NULL },
        { "stateDeltaCommit", NULL, fn_state_delta_commit, NULL, NULL, NULL, napi_default, NULL },
        { "lobbyCreate", NULL, fn_lobby_create, NULL, NULL, NULL, napi_default, NULL },
        { "lobbyRegisterSession", NULL, fn_lobby_register_session, NULL, NULL, NULL, napi_default, NULL },
        { "lobbyCreateRoom", NULL, fn_lobby_create_room, NULL, NULL, NULL, napi_default, NULL },
        { "lobbyListRoomsJson", NULL, fn_lobby_list_rooms_json, NULL, NULL, NULL, napi_default, NULL },
        { "lobbyEmitPresenceJson", NULL, fn_lobby_emit_presence_json, NULL, NULL, NULL, napi_default, NULL },
        { "rlCpuFeatures", NULL, fn_rl_cpu_features, NULL, NULL, NULL, napi_default, NULL },
        { "rlSgemmNT", NULL, fn_rl_sgemm_nt, NULL, NULL, NULL, napi_default, NULL },
        { "rlLayerNorm", NULL, fn_rl_layernorm, NULL, NULL, NULL, napi_default, NULL },
        { "rlGeluInplace", NULL, fn_rl_gelu_inplace, NULL, NULL, NULL, napi_default, NULL },
    };
    napi_define_properties(env, exports, sizeof(props) / sizeof(props[0]), props);
    return exports;
}

NAPI_MODULE(NODE_GYP_MODULE_NAME, Init)
