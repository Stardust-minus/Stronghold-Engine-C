/* src/core/kits/kits_tier5.c — Complete 1:1 Pure-C23 Port of All 23 Tier-5 Operator Kits
 *
 * Zero-per-tick-malloc, deterministic IEEE-754 implementation built directly on
 * sh_kits_shared.h (ShOpKitRegistry, ShKitRuntime, ShSkillRuntime, ShHookBus, ShTokenManager).
 *
 * Covers all 23 Tier-5 operators (chess_char_5_01 through chess_char_5_23):
 *   5_01 char_1032_excu2   5_02 char_4056_titi    5_03 char_1040_blaze2  5_04 char_171_bldsk
 *   5_05 char_4145_ulpia   5_06 char_4010_etlchi  5_07 char_350_surtr    5_08 char_4039_horn
 *   5_09 char_4134_cetsyr  5_10 char_358_lisa     5_11 char_202_demkni   5_12 char_2015_dusk
 *   5_13 char_1023_ghost2  5_14 char_1045_svash2  5_15 char_1039_thorn2  5_16 char_128_plosis
 *   5_17 char_264_f12yin   5_18 char_1026_gvial2  5_19 char_4064_mlynar  5_20 char_291_aglina
 *   5_21 char_341_sntlla   5_22 char_4146_nymph   5_23 char_4196_reckpr
 */

#include "stronghold/sh_kits_shared.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define T5_ETAG_SARKAZ (UINT32_C(1) << 8)

extern void sh_battle_kill_unit(ShBattle *b, int32_t unit_slot, int32_t killer_slot);
extern bool sh_csys_unit_has_enemy_tag(const ShBattle *b, int32_t slot, uint32_t tag_bit);

/* =========================================================================
 * Tier-5 Text-Only Constants & Capacities
 * ========================================================================= */

static const double T5_PI                  = 3.14159265358979323846;
static const double T5_BLAZE_NEARBY_RADIUS = 1.7;
static const double T5_BLAZE_S3_SPLASH     = 1.7;
static const double T5_CANDLE_MIN_ATK      = 0.35;
static const double T5_HORN_S2_OVERLOAD_AT = 0.5;
static const double T5_MOTE_HIT_RADIUS     = 0.4;
static const double T5_DUSK_SPLASH_RADIUS  = 1.7;
static const double T5_WEIGHTLESS_MASS     = 1.0;
static const double T5_ICICLE_RADIUS       = 1.5;
static const double T5_ICICLE_DELAY        = 0.3;
static const double T5_MLYNAR_AROUND_R     = 1.5;

#define T5_AUX_CAP        64
#define T5_MAX_TRACK      32
#define T5_MAX_ZONES      16
#define T5_MAX_FLARES     8
#define T5_MAX_CANDLES    8
#define T5_MAX_SOULS      24
#define T5_MAX_WAIT_MODS  32

static const int32_t T5_GRID_SELF[2] = { 0, 0 };

/* Exact skill range grids from chess.json */
static const int32_t T5_GRID_2_5[14] = {
    1, 1, 1, 2, 0, 0, 0, 1, 0, 2, -1, 1, -1, 2
};
static const int32_t T5_GRID_X_2[42] = {
    2, -1, 2, 0, 2, 1,
    1, -2, 1, -1, 1, 0, 1, 1, 1, 2,
    0, -2, 0, -1, 0, 0, 0, 1, 0, 2,
    -1, -2, -1, -1, -1, 0, -1, 1, -1, 2,
    -2, -1, -2, 0, -2, 1
};
static const int32_t T5_GRID_4_11[26] = {
    2, 2,
    1, 1, 1, 2, 1, 3,
    0, 0, 0, 1, 0, 2, 0, 3, 0, 4,
    -1, 1, -1, 2, -1, 3,
    -2, 2
};
static const int32_t T5_GRID_3_2[8] = {
    0, 0, 0, 1, 0, 2, 0, 3
};
static const int32_t T5_GRID_SURTR_S2[6] = {
    0, 0, 0, 1, 0, 2
};
static const int32_t T5_GRID_LISA_S3[46] = {
    2, -1, 2, 0, 2, 1, 2, 2,
    1, -1, 1, 0, 1, 1, 1, 2, 1, 3,
    0, -1, 0, 0, 0, 1, 0, 2, 0, 3,
    -1, -1, -1, 0, -1, 1, -1, 2, -1, 3,
    -2, -1, -2, 0, -2, 1, -2, 2
};
static const int32_t T5_GRID_PLOSIS_S2[30] = {
    1, -1, 1, 0, 1, 1, 1, 2, 1, 3,
    0, -1, 0, 0, 0, 1, 0, 2, 0, 3,
    -1, -1, -1, 0, -1, 1, -1, 2, -1, 3
};
static const int32_t T5_GRID_PLOSIS_RINX[26] = {
    1, -1, 1, 0, 1, 1, 1, 2,
    0, -1, 0, 0, 0, 1, 0, 2, 0, 3,
    -1, -1, -1, 0, -1, 1, -1, 2
};
static const int32_t T5_GRID_X2_21[42] = {
     2, -1,  2, 0,  2, 1,
     1, -2,  1, -1,  1, 0,  1, 1,  1, 2,
     0, -2,  0, -1,  0, 0,  0, 1,  0, 2,
    -1, -2, -1, -1, -1, 0, -1, 1, -1, 2,
    -2, -1, -2, 0, -2, 1
};
static const int32_t T5_GRID_6_1[14] = {
    0, 0, 0, 1, 0, 2, 0, 3, 0, 4, 0, 5, 0, 6
};
static const int32_t T5_GRID_3_7[32] = {
    3, 0,
    2, 0, 2, 1,
    1, 0, 1, 1, 1, 2,
    0, 0, 0, 1, 0, 2, 0, 3,
    -1, 0, -1, 1, -1, 2,
    -2, 0, -2, 1,
    -3, 0
};
static const int32_t T5_GRID_3_1[20] = {
    1, 0, 1, 1, 1, 2,
    0, 0, 0, 1, 0, 2, 0, 3,
    -1, 0, -1, 1, -1, 2
};
static const int32_t T5_GRID_X_5[10] = {
    1, 0, 0, -1, 0, 0, 0, 1, -1, 0
};
static const int32_t T5_GRID_2_3[14] = {
    1, 0, 1, 1,
    0, 0, 0, 1, 0, 2,
    -1, 0, -1, 1
};
static const int32_t T5_GRID_THORN2_S3[38] = {
    2, 0, 2, 1, 2, 2,
    1, 0, 1, 1, 1, 2, 1, 3,
    0, 0, 0, 1, 0, 2, 0, 3, 0, 4,
    -1, 0, -1, 1, -1, 2, -1, 3,
    -2, 0, -2, 1, -2, 2
};

static const int32_t T5_GRID_3_18[28] = {
    2, 0, 2, 1,
    1, 0, 1, 1, 1, 2,
    0, 0, 0, 1, 0, 2, 0, 3,
    -1, 0, -1, 1, -1, 2,
    -2, 0, -2, 1
};
static const int32_t T5_GRID_Y_4[38] = {
    2, -1, 2, 0, 2, 1,
    1, -1, 1, 0, 1, 1, 1, 2,
    0, -1, 0, 0, 0, 1, 0, 2, 0, 3,
    -1, -1, -1, 0, -1, 1, -1, 2,
    -2, -1, -2, 0, -2, 1
};
static const int32_t T5_GRID_3_3[24] = {
    1, 0, 1, 1, 1, 2, 1, 3,
    0, 0, 0, 1, 0, 2, 0, 3,
    -1, 0, -1, 1, -1, 2, -1, 3
};
static const int32_t T5_GRID_3_15[36] = {
    2, 0, 2, 1, 2, 2,
    1, 0, 1, 1, 1, 2, 1, 3,
    0, 0, 0, 1, 0, 2, 0, 3,
    -1, 0, -1, 1, -1, 2, -1, 3,
    -2, 0, -2, 1, -2, 2
};

/* =========================================================================
 * Zero-Malloc Per-Unit Auxiliary State Pool (replaces JS unit.mem Maps/Sets)
 * ========================================================================= */

typedef struct T5SleepEntry {
    bool active;
    int32_t slot;
    int32_t id;
    double sleep_since;
} T5SleepEntry;

typedef struct T5Flare {
    bool active;
    double x;
    double y;
    double until;
} T5Flare;

typedef struct T5CandleLink {
    bool active;
    int32_t candle_slot;
    int32_t candle_id;
    int32_t orig_slot;
    int32_t orig_id;
    int32_t spawn_idx;
} T5CandleLink;

typedef struct T5AlchemyZone {
    bool active;
    int32_t kind; /* 0 = S2 drift, 1 = S1 guard, 2 = S3 sea */
    int32_t r;
    int32_t c;
    int32_t anchor_slot;
    int32_t anchor_id;
    double x;
    double y;
    double vx;
    double vy;
    double t;
    double acc;
    double dur;
    uint32_t seq;
} T5AlchemyZone;

typedef struct T5SoulEntry {
    bool active;
    int32_t slot;
    int32_t id;
    double scale;
    double acc;
} T5SoulEntry;

typedef struct T5WaitMod {
    bool active;
    int32_t slot;
    int32_t id;
    double orig_cost;
    bool has_orig_cost;
    double pending_shield;
    int32_t pending_casts;
} T5WaitMod;

typedef struct T5Aux {
    bool in_use;
    ShKitRuntime *rt;
    ShBattle *battle;
    int32_t unit_slot;
    int32_t unit_id;
    int32_t deploy_seq;
    int32_t skill_num;

    /* Saved attack profile / range for clean skill-end restoration */
    bool has_saved_prof;
    ShAttackProfile saved_prof;
    int8_t saved_range_rc[SH_MAX_RANGE_CELLS * 2];
    int16_t saved_range_cnt;
    bool has_saved_range;

    /* Generic timers / counters / accumulators */
    double acc0;
    double acc1;
    double acc2;
    double timer0;
    double timer1;
    int32_t count0;
    int32_t count1;
    int32_t count2;
    int32_t last_attacks;
    int32_t last_kills;
    double last_taken;
    bool flag0;
    bool flag1;
    bool flag2;
    bool in_guard;

    /* Multi-operator specialized storage (zero malloc) */
    int32_t track_slots[T5_MAX_TRACK];
    int32_t track_ids[T5_MAX_TRACK];
    int32_t track_count;

    T5SleepEntry sleeps[T5_MAX_TRACK];
    T5Flare flares[T5_MAX_FLARES];
    T5CandleLink candles[T5_MAX_CANDLES];
    T5AlchemyZone zones[T5_MAX_ZONES];
    T5SoulEntry souls[T5_MAX_SOULS];
    T5WaitMod wait_mods[T5_MAX_WAIT_MODS];

    /* Burning tile bitset (Blaze2 S2) */
    uint64_t tile_bits[(SH_TILES + 63) / 64];

    /* Civilight Eterna bard + motes */
    ShBardState bard;
    double mote_ready_at[8];
    int32_t mote_count;

    /* Ghost2 Dollkeeper state */
    ShDollState doll;

    /* Mlynar librator ramp */
    double lib_ramp;
    double lib_saved_ramp;
    bool lib_keep;
    bool lib_has_saved;

    /* Guarded allies / warded allies / sickle carriers */
    int32_t pair_slot;
    int32_t pair_id;
    double pair_val;
    int32_t home_r;
    int32_t home_c;
    int32_t marker_slot;
    int32_t marker_id;
    bool has_home;
} T5Aux;

static T5Aux g_t5_aux[T5_AUX_CAP];

static uint32_t g_t5_aux_cursor = 0u;

static T5Aux *t5_aux_alloc(ShOpKitCtx *ctx) {
    if (!ctx || !ctx->rt || !ctx->u) return NULL;
    int32_t free_idx = -1;
    for (int32_t i = 0; i < T5_AUX_CAP; i++) {
        T5Aux *a = &g_t5_aux[i];
        if (a->in_use && a->rt == ctx->rt && a->battle == ctx->b && a->unit_slot == ctx->u->slot) {
            memset(a, 0, sizeof(*a));
            a->in_use = true;
            a->rt = ctx->rt;
            a->battle = ctx->b;
            a->unit_slot = ctx->u->slot;
            a->unit_id = ctx->u->id;
            a->deploy_seq = ctx->u->deploy_seq;
            a->pair_slot = -1;
            a->marker_slot = -1;
            a->last_attacks = ctx->u->stat_attacks;
            a->last_kills = ctx->u->stat_kills;
            a->last_taken = ctx->u->stat_taken;
            return a;
        }
        if (free_idx < 0 && (!a->in_use || sh_kit_runtime_for_battle(a->battle) != a->rt)) {
            free_idx = i;
        }
    }
    if (free_idx < 0) free_idx = (int32_t)((g_t5_aux_cursor++) % (uint32_t)T5_AUX_CAP);
    T5Aux *a = &g_t5_aux[free_idx];
    memset(a, 0, sizeof(*a));
    a->in_use = true;
    a->rt = ctx->rt;
    a->battle = ctx->b;
    a->unit_slot = ctx->u->slot;
    a->unit_id = ctx->u->id;
    a->deploy_seq = ctx->u->deploy_seq;
    a->pair_slot = -1;
    a->marker_slot = -1;
    a->last_attacks = ctx->u->stat_attacks;
    a->last_kills = ctx->u->stat_kills;
    a->last_taken = ctx->u->stat_taken;
    return a;
}

static inline bool t5_aux_valid(const T5Aux *a, const ShBattle *b) {
    if (!a || !a->in_use || !b || a->battle != b) return false;
    if (a->unit_slot < 0 || a->unit_slot >= b->unit_count) return false;
    return b->units[a->unit_slot].id == a->unit_id;
}

/* =========================================================================
 * Common Tier-5 Simulation Helpers
 * ========================================================================= */

static inline bool t5_valid(const ShBattle *b, int32_t slot) {
    return b != NULL && slot >= 0 && slot < b->unit_count;
}

static inline double t5_hp_ratio(const ShBattle *b, ShUnit *u) {
    if (!b || !u) return 1.0;
    const ShUnitStats *s = sh_unit_stats_fast(b, u);
    return (s->max_hp > 0.0) ? (u->hp / s->max_hp) : 1.0;
}

static inline double t5_base_bat(const ShBattle *b, const ShUnit *u) {
    const ShUnitBase *ub = sh_unit_base_ro(b, u);
    return (ub && ub->bat > 0.0) ? ub->bat : 1.0;
}

static inline double t5_dur(const ShUnit *u, double def_dur) {
    double v = sh_kit_bb(u, "duration", def_dur);
    return v > 0.0 ? v : def_dur;
}

static void t5_set_trig_range(ShSkillRuntime *sk, const int32_t *rc, int32_t cnt) {
    if (!sk || !rc || cnt <= 0) return;
    if (cnt > SH_MAX_RANGE_CELLS) cnt = SH_MAX_RANGE_CELLS;
    sk->has_range_override = true;
    sk->range_override_count = (int16_t)cnt;
    for (int32_t i = 0; i < cnt * 2; i++) sk->range_override_rc[i] = (int8_t)rc[i];
}

static int32_t t5_skill_num(const ShOpKitCtx *ctx, int32_t def_num,
                            const char *s1, const char *s2, const char *s3) {
    if (ctx && ctx->skill_id && ctx->skill_id[0]) {
        if (s1 && strcmp(ctx->skill_id, s1) == 0) return 1;
        if (s2 && strcmp(ctx->skill_id, s2) == 0) return 2;
        if (s3 && strcmp(ctx->skill_id, s3) == 0) return 3;
    }
    if (ctx && ctx->skill_idx >= 0 && ctx->skill_idx <= 2) {
        return ctx->skill_idx + 1;
    }
    return def_num;
}

static uint32_t t5_hook(ShOpKitCtx *ctx, ShHookEvent ev, ShHookFn fn,
                        void *user_ctx, int32_t prio, bool once) {
    if (!ctx || !ctx->bus || !ctx->u) return 0u;
    uint32_t h = sh_hooks_on(ctx->bus, ev, fn, user_ctx, prio, ctx->u->slot, once);
    if (h) {
        ShAllyKitData *ad = sh_kit_ally_data(ctx->rt, ctx->u->slot);
        if (ad && ad->hook_count < SH_OPKIT_MAX_HOOKS) {
            ad->hook_handles[ad->hook_count++] = h;
        }
    }
    return h;
}

static bool t5_has_module_suffix(const ShOpKitCtx *ctx, const char *sub) {
    if (!ctx || !ctx->module_id || !sub) return false;
    return strstr(ctx->module_id, sub) != NULL;
}

static void t5_perm_buff(ShBattle *b, int32_t slot, const char *key, const ShKitBuffSpec *in_spec) {
    if (!b || !in_spec || !t5_valid(b, slot)) return;
    ShKitBuffSpec spec = *in_spec;
    spec.duration = INFINITY;
    spec.persist = true;
    sh_kit_add_buff(b, slot, slot, key, &spec);
}

static bool t5_unit_in_range(const ShBattle *b, const ShUnit *src, const ShUnit *target) {
    if (!b || !src || !target || !target->alive || target->hidden) return false;
    if (src->ally_idx < 0 || !b->ally_ranges) return false;
    const uint64_t *bits = b->ally_ranges[src->ally_idx].range_key_bits;
    if (target->side == SH_SIDE_ALLY) {
        if (!sh_grid_in_bounds(target->tile_r, target->tile_c)) return false;
        int32_t k = target->tile_r * SH_COLS + target->tile_c;
        return (bits[k >> 6] & (UINT64_C(1) << (k & 63))) != 0u;
    }
    if (target->hit_area.active) {
        int32_t keys[32];
        int32_t n = sh_body_keys(target, keys, 32);
        for (int32_t i = 0; i < n; i++) {
            int32_t k = keys[i];
            if (k >= 0 && k < SH_TILES && (bits[k >> 6] & (UINT64_C(1) << (k & 63)))) return true;
        }
        return false;
    }
    int32_t r = sh_js_round_i32(target->y);
    int32_t c = sh_js_round_i32(target->x);
    if (!sh_grid_in_bounds(r, c)) return false;
    int32_t k = r * SH_COLS + c;
    return (bits[k >> 6] & (UINT64_C(1) << (k & 63))) != 0u;
}

static bool t5_is_still(const ShBattle *b, ShUnit *e) {
    if (!b || !e) return false;
    const ShUnitStats *es = sh_unit_stats_fast(b, e);
    return (e->blocked_by >= 0) || !e->moving ||
           ((es->flags & (SH_FLAG_STUN | SH_FLAG_NO_MOVE | SH_FLAG_FREEZE | SH_FLAG_BIND)) != 0u) ||
           !(es->move_speed > 0.0);
}

static bool t5_enemy_has_status(const ShBattle *b, const ShUnit *u, ShStatusId st) {
    if (!b || !u || !b->buff_pool) return false;
    for (int32_t i = 0; i < u->buff_count; i++) {
        if (b->buff_pool[u->buff_ids[i]].status == (uint8_t)st) return true;
    }
    return false;
}

static bool t5_enemy_in_burst(const ShBattle *b, ShUnit *e, ShStatusId burst_status) {
    if (!b || !e || !e->alive) return false;
    if (t5_enemy_has_status(b, e, burst_status)) return true;
    if (burst_status == SH_STATUS_BURN_BURST && (sh_unit_stats_fast(b, e)->flags & SH_FLAG_BURST_LOCK)) {
        return e->elem[SH_ELEM_BURN] > 0.0 || t5_enemy_has_status(b, e, SH_STATUS_BURN_BURST);
    }
    if (burst_status == SH_STATUS_APOPTOSIS_BURST && (sh_unit_stats_fast(b, e)->flags & SH_FLAG_BURST_LOCK)) {
        return e->elem[SH_ELEM_APOPTOSIS] > 0.0 || t5_enemy_has_status(b, e, SH_STATUS_APOPTOSIS_BURST);
    }
    return false;
}

static void t5_release_blocked(ShBattle *b, ShUnit *u) {
    if (!b || !u) return;
    if (u->blocking_count > 0) {
        b->block_zone_dirty = true;
        b->block_gen++;
    }
    if (u->ally_idx >= 0 && b->ally_ranges) {
        int16_t *blk = b->ally_ranges[u->ally_idx].blocking;
        while (u->blocking_count > 0) {
            int32_t eslot = blk[--u->blocking_count];
            if (t5_valid(b, eslot) && b->units[eslot].blocked_by == u->slot) {
                b->units[eslot].blocked_by = -1;
            }
        }
    } else {
        u->blocking_count = 0;
    }
    u->block_used = 0;
}

static bool t5_on_own_board(const ShBattle *b, const ShUnit *u, int32_t r, int32_t c) {
    if (!b || !u || u->player_idx < 0 || u->player_idx >= b->player_count) return true;
    const ShPlayerState *ps = &b->players[u->player_idx];
    bool boss_like = (b->cfg.kind == SH_BATTLE_BOSS || b->cfg.kind == SH_BATTLE_HIDDEN);
    int32_t r0 = boss_like ? (9 + SH_BOSS_ROW_OFFSET) : 9;
    int32_t r1 = boss_like ? (12 + SH_BOSS_ROW_OFFSET) : 12;
    int32_t c0, c1;
    if (ps->mirror) {
        c0 = (SH_COLS - 1) - 10;
        c1 = (SH_COLS - 1) - 2;
    } else {
        c0 = 2 + ps->col_offset;
        c1 = 10 + ps->col_offset;
    }
    /* Synthetic unit-test boards may place ops outside canonical rows 9..12 */
    if (u->home_r < r0 || u->home_r > r1 || u->home_c < c0 || u->home_c > c1) {
        const ShGrid *g = sh_battle_grid_ro(b);
        return g != NULL && sh_grid_in_rect(g, r, c);
    }
    return r >= r0 && r <= r1 && c >= c0 && c <= c1;
}

static bool t5_tile_free_melee(const ShBattle *b, int32_t r, int32_t c) {
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g || !sh_grid_in_rect(g, r, c)) return false;
    if (!sh_grid_can_stand(g, r, c, false)) return false;
    if (g->obstacle[r * SH_COLS + c] != 0u) return false;
    if (b->occ[r * SH_COLS + c] >= 0) return false;
    for (int32_t i = 0; i < b->ally_count; i++) {
        const ShUnit *a = &b->units[b->ally_slots[i]];
        if (a->removed) continue;
        if (!a->alive && a->kind == SH_KIND_OP) {
            if ((a->home_r == r && a->home_c == c) ||
                (a->has_body && a->body_r == r && a->body_c == c)) return false;
        }
    }
    return true;
}

static bool t5_relocate_ally(ShBattle *b, ShUnit *u, int32_t nr, int32_t nc) {
    if (!b || !u || !sh_grid_in_bounds(nr, nc)) return false;
    if (u->tile_r == nr && u->tile_c == nc) return true;
    if (b->occ[nr * SH_COLS + nc] >= 0) return false;
    t5_release_blocked(b, u);
    if (sh_grid_in_bounds(u->tile_r, u->tile_c) && b->occ[u->tile_r * SH_COLS + u->tile_c] == u->slot) {
        b->occ[u->tile_r * SH_COLS + u->tile_c] = -1;
    }
    u->tile_r = (int16_t)nr;
    u->tile_c = (int16_t)nc;
    u->x = (double)nc;
    u->y = (double)nr;
    b->occ[nr * SH_COLS + nc] = (int16_t)u->slot;
    b->block_zone_dirty = true;
    b->block_gen++;
    sh_unit_refresh_range(b, u);
    return true;
}

static bool t5_move_redeploy_ally(ShKitRuntime *rt, ShBattle *b, ShUnit *u,
                                  int32_t nr, int32_t nc, bool clear_sp) {
    if (!b || !u || !u->alive || !u->deployed) return false;
    t5_release_blocked(b, u);
    if (u->tile_r != nr || u->tile_c != nc) {
        if (!t5_relocate_ally(b, u, nr, nc)) return false;
    }
    /* Reset element gauges & bump deploy_seq (faithful Battle.moveRedeploy) */
    for (int32_t e = 0; e < SH_ELEM_COUNT; e++) u->elem[e] = 0.0;
    u->burst_pending_mask = 0u;
    u->deploy_seq = ++b->deploy_seq;
    u->aggro_seq = u->deploy_seq;
    u->deployed_at = b->time;
    if (clear_sp && rt) {
        ShSkillRuntime *sk = sh_kit_skill_rt(rt, u->slot);
        if (sk) {
            sk->sp = 0.0;
            sk->charges = 0;
        }
    }
    if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_DEPLOY)) {
        ShHookCtx dc;
        sh_hook_ctx_init(&dc);
        dc.unit_slot = u->slot;
        dc.initial = false;
        sh_hooks_emit(b->hooks, b, SH_HOOK_DEPLOY, &dc);
    }
    return true;
}

static void t5_save_profile(T5Aux *a, const ShBattle *b, const ShUnit *u) {
    if (!a || !b || !u || u->ally_idx < 0 || !b->ally_ranges) return;
    if (!a->has_saved_prof) {
        a->saved_prof = b->ally_ranges[u->ally_idx].profile;
        a->has_saved_prof = true;
    }
}

static void t5_restore_profile(T5Aux *a, ShBattle *b, ShUnit *u) {
    if (!a || !b || !u || !a->has_saved_prof || u->ally_idx < 0 || !b->ally_ranges) return;
    b->ally_ranges[u->ally_idx].profile = a->saved_prof;
}

static void t5_save_range(T5Aux *a, const ShBattle *b, const ShUnit *u) {
    if (!a || !b || !u || u->ally_idx < 0 || !b->ally_ranges || a->has_saved_range) return;
    const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    a->saved_range_cnt = ar->rel_range_count;
    memcpy(a->saved_range_rc, ar->rel_range_rc, sizeof(a->saved_range_rc));
    a->has_saved_range = true;
}

static void t5_set_range(ShBattle *b, ShUnit *u, const int32_t *rc, int32_t cnt) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges || !rc || cnt <= 0) return;
    ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    if (cnt > SH_MAX_RANGE_CELLS) cnt = SH_MAX_RANGE_CELLS;
    ar->rel_range_count = (int16_t)cnt;
    for (int32_t i = 0; i < cnt * 2; i++) ar->rel_range_rc[i] = (int8_t)rc[i];
    sh_unit_refresh_range(b, u);
}

static void t5_restore_range(T5Aux *a, ShBattle *b, ShUnit *u) {
    if (!a || !b || !u || !a->has_saved_range || u->ally_idx < 0 || !b->ally_ranges) return;
    ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    ar->rel_range_count = a->saved_range_cnt;
    memcpy(ar->rel_range_rc, a->saved_range_rc, sizeof(ar->rel_range_rc));
    sh_unit_refresh_range(b, u);
}

/* Faction predicates via ShOpKitState.char_id */
static const char *t5_char_id(const ShKitRuntime *rt, int32_t slot) {
    if (!rt || slot < 0 || slot >= SH_MAX_UNITS) return "";
    return rt->states[slot].char_id;
}

static bool t5_str_in_list(const char *s, const char *const *list, int32_t n) {
    if (!s || !s[0]) return false;
    for (int32_t i = 0; i < n; i++) {
        if (strcmp(s, list[i]) == 0) return true;
    }
    return false;
}

static bool t5_is_abyssal(const ShKitRuntime *rt, int32_t slot) {
    static const char *const k_abyssal[] = {
        "char_143_ghost", "char_263_skadi", "char_474_glady",
        "char_4145_ulpia", "char_1023_ghost2", "char_218_cuttle"
    };
    return t5_str_in_list(t5_char_id(rt, slot), k_abyssal, 6);
}

static bool t5_is_laterano(const ShKitRuntime *rt, int32_t slot) {
    static const char *const k_lat[] = {
        "char_1032_excu2", "char_279_excu", "char_103_angel", "char_1041_angel2",
        "char_4193_lemuen", "char_4036_forcer", "char_332_archet", "char_213_mostma",
        "char_498_inside", "char_4015_spuria", "char_300_phenxi", "char_245_cello",
        "char_302_glaze", "char_211_adnach", "char_192_falco", "char_4066_highmo"
    };
    return t5_str_in_list(t5_char_id(rt, slot), k_lat, 16);
}

static bool t5_is_sargon_minos(const ShKitRuntime *rt, int32_t slot) {
    static const char *const k_sm[] = {
        "char_4056_titi", "char_1026_gvial2", "char_187_ccheal", "char_4058_pepe",
        "char_4139_papyrs", "char_416_zumama", "char_4016_kazema", "char_485_pallas",
        "char_127_estell", "char_4138_narant", "char_250_phatom", "char_325_bison",
        "char_196_sunbr", "char_301_cutter", "char_4117_ray", "char_4131_odda"
    };
    return t5_str_in_list(t5_char_id(rt, slot), k_sm, 16);
}

static bool t5_is_kjerag(const ShKitRuntime *rt, int32_t slot) {
    static const char *const k_kj[] = {
        "char_1045_svash2", "char_172_svrash", "char_174_slbell", "char_1046_sbell2",
        "char_173_slchan", "char_199_yak", "char_198_blackd", "char_206_gnosis",
        "char_4013_kjera", "char_4116_blkkgt", "char_4114_harold", "char_4211_snhunt"
    };
    return t5_str_in_list(t5_char_id(rt, slot), k_kj, 12);
}

static bool t5_is_kazimierz(const ShKitRuntime *rt, int32_t slot) {
    static const char *const k_kz[] = {
        "char_4064_mlynar", "char_1014_nearl2", "char_148_nearl", "char_423_blemsh",
        "char_420_flamtl", "char_430_fartth", "char_431_ashlok", "char_496_wildmn",
        "char_204_platnm", "char_237_gravel", "char_145_prove", "char_378_asbest",
        "char_265_sophia", "char_421_crow"
    };
    return t5_str_in_list(t5_char_id(rt, slot), k_kz, 14);
}

static bool t5_is_defender(const ShBattle *b, const ShKitRuntime *rt, int32_t slot) {
    if (!t5_valid(b, slot)) return false;
    const ShUnit *u = &b->units[slot];
    if (u->kind != SH_KIND_OP) return false;
    if (rt && rt->states[slot].subprof == SH_SUBPROF_FORTRESS) return true;
    const ShUnitBase *ub = sh_unit_base_ro(b, u);
    if (u->ground && ub && ub->block_cnt >= 3.0) return true;
    static const char *const k_def[] = {
        "char_4039_horn", "char_202_demkni", "char_136_hsguma", "char_311_mudrok",
        "char_423_blemsh", "char_150_snakek", "char_199_yak", "char_196_sunbr",
        "char_107_liskam", "char_381_bubble", "char_431_ashlok", "char_4148_philae",
        "char_4137_udflow", "char_4194_rmixer", "char_2014_nian", "char_2025_shu",
        "char_2026_yu", "char_1034_jesca2", "char_4065_judge"
    };
    return t5_str_in_list(t5_char_id(rt, slot), k_def, 19);
}

static bool t5_is_supporter(const ShBattle *b, const ShKitRuntime *rt, int32_t slot) {
    if (!t5_valid(b, slot)) return false;
    const ShUnit *u = &b->units[slot];
    if (u->kind != SH_KIND_OP) return false;
    if (rt && rt->states[slot].subprof == SH_SUBPROF_BARD) return true;
    static const char *const k_sup[] = {
        "char_358_lisa", "char_291_aglina", "char_4134_cetsyr", "char_1012_skadi2",
        "char_206_gnosis", "char_245_cello", "char_174_slbell", "char_254_vodfox",
        "char_183_skgoat", "char_258_podego", "char_4056_titi", "char_1046_sbell2",
        "char_4079_haini", "char_4162_cathy", "char_4054_malist", "char_4122_grabds"
    };
    return t5_str_in_list(t5_char_id(rt, slot), k_sup, 16);
}

static bool t5_is_dps_class(const ShBattle *b, const ShKitRuntime *rt, int32_t slot) {
    if (!t5_valid(b, slot)) return false;
    const ShUnit *u = &b->units[slot];
    if (u->kind != SH_KIND_OP) return false;
    const ShAttackProfile *p = sh_unit_profile_ro(b, u);
    if (p && !p->is_heal && (p->dmg_type == SH_DMG_PHYS || p->dmg_type == SH_DMG_ARTS)) {
        if (!t5_is_defender(b, rt, slot) && !t5_is_supporter(b, rt, slot)) return true;
    }
    return false;
}

static int32_t t5_straight_run(const ShBattle *b, int32_t r, int32_t c) {
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g || !sh_grid_ground_passable(g, r, c, true)) return 0;
    int32_t h = 1, v = 1;
    for (int32_t k = c - 1; k >= g->rect.c0 && sh_grid_ground_passable(g, r, k, true); k--) h++;
    for (int32_t k = c + 1; k <= g->rect.c1 && sh_grid_ground_passable(g, r, k, true); k++) h++;
    for (int32_t k = r - 1; k >= g->rect.r0 && sh_grid_ground_passable(g, k, c, true); k--) v++;
    for (int32_t k = r + 1; k <= g->rect.r1 && sh_grid_ground_passable(g, k, c, true); k++) v++;
    return h > v ? h : v;
}

static void t5_track_add(T5Aux *a, int32_t slot, int32_t id) {
    if (!a || slot < 0) return;
    for (int32_t i = 0; i < a->track_count; i++) {
        if (a->track_slots[i] == slot && a->track_ids[i] == id) return;
    }
    if (a->track_count < T5_MAX_TRACK) {
        a->track_slots[a->track_count] = slot;
        a->track_ids[a->track_count] = id;
        a->track_count++;
    }
}

/* =========================================================================
 * 5_01: Executor the Ex Foedere (圣约送葬人, char_1032_excu2)
 * ========================================================================= */

static void excu2_s2_melee_dodge(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->target_slot != a->unit_slot) return;
    if (!sh_kit_skill_active(a->rt, a->unit_slot)) return;
    if (!t5_valid(b, hc->source_slot)) return;
    const ShUnit *src = &b->units[hc->source_slot];
    if (src->side != SH_SIDE_ENEMY || src->is_ranged_enemy) return;
    ShUnit *u = &b->units[a->unit_slot];
    double prob = sh_kit_bb(u, "prob", 0.5);
    int32_t refill = (int32_t)sh_js_round(sh_kit_bb(u, "recover_cnt", 1.0));
    if (prob > 0.0 && sh_rng_chance(&b->rng, prob)) {
        hc->cancel = true;
        hc->prevented = true;
        ShSkillRuntime *sk = sh_kit_skill_rt(a->rt, a->unit_slot);
        if (sk && sk->active && sk->kind == SH_SK_AMMO && refill > 0) sk->ammo_left += refill;
    }
}

static void excu2_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    a->track_count = 0;
    a->count0 = 0; /* ammo spent in current skill */
    a->count1 = 0;
    sh_kit_remove_buff_tag(b, u->slot, "excu2:verdict");
}

static void excu2_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    double final_scale = sh_kit_bb(u, "attack@final_atk_scale", 2.8);
    if (u->alive && final_scale > 0.0) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, final_scale);
        o.is_skill = true;
        for (int32_t i = 0; i < a->track_count; i++) {
            int32_t es = a->track_slots[i];
            if (t5_valid(b, es) && b->units[es].id == a->track_ids[i] && b->units[es].alive) {
                sh_kit_deal_damage(b, u->slot, es, &o);
            }
        }
    }
    a->track_count = 0;
    a->count0 = 0;
    sh_kit_remove_buff_tag(b, u->slot, "excu2:verdict");
}

static void excu2_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)b; (void)u;
    T5Aux *a = (T5Aux *)ud;
    if (a) a->count0 = 0;
}

static void excu2_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)b; (void)u; (void)reason;
    T5Aux *a = (T5Aux *)ud;
    if (a) a->count0 = 0;
}

static void excu2_on_skill_start(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->unit_slot != a->unit_slot) return;
    ShUnit *u = &b->units[a->unit_slot];
    a->count0 = 0;
    ShSkillRuntime *sk = sh_kit_skill_rt(a->rt, a->unit_slot);
    if (!sk || sk->kind != SH_SK_AMMO) return;
    /* T2 铳弹共感: +ammo per Laterano op */
    int32_t n = 0;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t as = b->ally_slots[i];
        const ShUnit *al = &b->units[as];
        if (sh_kit_unit_up(al) && al->kind == SH_KIND_OP && al->player_idx == u->player_idx &&
            t5_is_laterano(a->rt, as)) {
            n++;
        }
    }
    int32_t max_st = (int32_t)sh_js_round(sh_kit_talent_bb(u, 1, "add_count_max_stack", 4.0));
    int32_t per = (int32_t)sh_js_round(sh_kit_talent_bb(u, 1, "add_count", 1.0));
    if (max_st < 1) max_st = 4;
    if (n > max_st) n = max_st;
    if (sk && sk->active && sk->kind == SH_SK_AMMO && n > 0 && per > 0) sk->ammo_left += n * per;
}

static void excu2_do_extra_attack(ShBattle *b, T5Aux *a, ShUnit *u) {
    if (!sh_kit_unit_up(u) || a->in_guard) return;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    if (us->flags & (SH_FLAG_STUN | SH_FLAG_FREEZE | SH_FLAG_SLEEP | SH_FLAG_DISARM)) return;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, false, true, false, foes, SH_MAX_ENEMIES);
    if (fn <= 0) return;
    a->in_guard = true;
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 1.0);
    o.is_attack = true;
    o.is_skill = sh_kit_skill_active(a->rt, u->slot);
    double self_heal = sh_kit_trait_bb(u, "value", 50.0);
    if (self_heal < 40.0) self_heal = 50.0;
    if (a->skill_num == 3 && o.is_skill) self_heal *= sh_kit_bb(u, "trait_ratio", 2.0);
    int32_t hits = 0;
    for (int32_t i = 0; i < fn; i++) {
        if (!b->units[foes[i]].alive) continue;
        if (a->skill_num == 3 && o.is_skill) t5_track_add(a, foes[i], b->units[foes[i]].id);
        sh_kit_deal_damage(b, u->slot, foes[i], &o);
        hits++;
    }
    if (hits > 0) {
        sh_prof_reaper_on_aoe_hit(b, u->slot, hits, self_heal);
        /* Extra attack grants 1 attack SP without consuming ammo */
        ShSkillRuntime *sk = sh_kit_skill_rt(a->rt, u->slot);
        if (sk && !sk->active && sk->sp_type == SH_SP_ATTACK) {
            sh_kit_grant_sp(a->rt, u->slot, 1.0, SH_SP_REASON_ATTACK);
        }
    }
    a->in_guard = false;
}

static void excu2_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->source_slot != a->unit_slot) return;
    if (t5_valid(b, hc->target_slot) && b->units[hc->target_slot].side == SH_SIDE_ENEMY) {
        if (!a->in_guard) a->count1++;
        if (a->skill_num == 3 && sh_kit_skill_active(a->rt, a->unit_slot)) {
            t5_track_add(a, hc->target_slot, b->units[hc->target_slot].id);
        }
    }
}

static void excu2_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    ShUnit *u = &b->units[a->unit_slot];
    if (!sh_kit_unit_up(u)) return;

    if (u->stat_attacks > a->last_attacks) {
        int32_t delta = u->stat_attacks - a->last_attacks;
        a->last_attacks = u->stat_attacks;
        int32_t hit_cnt = a->count1;
        a->count1 = 0;
        bool sk_on = sh_kit_skill_active(a->rt, u->slot);
        double prob0 = sh_kit_talent_bb(u, 0, "prob", 0.20);
        double prob_add = sh_kit_talent_bb(u, 0, "prob_add", 0.02);
        double base_heal = sh_kit_trait_bb(u, "value", 50.0);
        if (base_heal < 40.0) base_heal = 50.0;
        double self_heal = base_heal * ((a->skill_num == 3 && sk_on) ? sh_kit_bb(u, "trait_ratio", 2.0) : 1.0);
        int32_t foes[SH_MAX_ENEMIES];
        int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, false, true, false, foes, SH_MAX_ENEMIES);
        if (hit_cnt <= 0) hit_cnt = fn;

        for (int32_t k = 0; k < delta; k++) {
            int32_t h_this = (delta > 1) ? ((hit_cnt + delta - 1) / delta) : hit_cnt;
            if (h_this > 0) sh_prof_reaper_on_aoe_hit(b, u->slot, h_this, self_heal);
            if (sk_on) {
                a->count0++;
                if (a->skill_num == 3) {
                    for (int32_t i = 0; i < fn; i++) {
                        t5_track_add(a, foes[i], b->units[foes[i]].id);
                    }
                    double per_atk = sh_kit_bb(u, "attack@atk", 0.05);
                    int32_t max_st = (int32_t)sh_js_round(sh_kit_bb(u, "attack@max_stack_cnt", 30.0));
                    if (per_atk > 0.0) {
                        ShKitBuffSpec bs;
                        memset(&bs, 0, sizeof(bs));
                        bs.atk_pct = per_atk;
                        bs.refresh = SH_REFRESH_STACK;
                        bs.max_stacks = max_st > 0 ? max_st : 30;
                        bs.duration = INFINITY;
                        sh_kit_add_buff(b, u->slot, u->slot, "excu2:verdict", &bs);
                    }
                }
            }
            /* T1 受选之人: extra attack chance */
            double p = prob0 + (sk_on ? prob_add * (double)a->count0 : 0.0);
            if (p > 1.0) p = 1.0;
            if (p > 0.0 && sh_rng_chance(&b->rng, p)) {
                excu2_do_extra_attack(b, a, u);
            }
        }
    }
}

static bool kit_5_01_excu2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T5Aux *a = t5_aux_alloc(ctx);
    if (!a) return false;
    a->skill_num = t5_skill_num(ctx, 2, "skchr_excu2_1", "skchr_excu2_2", "skchr_excu2_3");

    /* Reaper profile: hits all ground enemies in range */
    if (u->ally_idx >= 0 && b->ally_ranges) {
        ShAttackProfile *p = &b->ally_ranges[u->ally_idx].profile;
        p->all_in_range = true;
        p->ground_only = true;
        p->can_hit_fly = false;
    }

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    if (a->skill_num == 1) {
        int32_t ammo = (int32_t)sh_js_round(sh_kit_bb(u, "attack@trigger_time", 8.0));
        sb.atk_pct = sh_kit_bb(u, "atk", 0.5);
        sb.def_ignore_flat = sh_kit_bb(u, "def_penetrate_fixed", 200.0);
        sb.range_extend = 1.0;
        sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                sh_kit_bb(u, "sp_cost", 5.0), sh_kit_bb(u, "init_sp", 0.0),
                                ammo > 0 ? ammo : 8, &sb, excu2_s2_start, excu2_s2_end, NULL, a);
    } else if (a->skill_num == 3) {
        int32_t ammo = (int32_t)sh_js_round(sh_kit_bb(u, "attack@trigger_time", 16.0));
        sb.atk_pct = sh_kit_bb(u, "atk", 1.0);
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", 0.5), t5_base_bat(b, u), false);
        sb.range_extend = 1.0;
        ShSkillRuntime *sk = sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_ATTACK,
                                sh_kit_bb(u, "sp_cost", 16.0), sh_kit_bb(u, "init_sp", 0.0),
                                ammo > 0 ? ammo : 16, &sb, excu2_s3_start, excu2_s3_end, NULL, a);
        t5_set_trig_range(sk, T5_GRID_2_5, 7);
    } else {
        int32_t ammo = (int32_t)sh_js_round(sh_kit_bb(u, "attack@trigger_time", 12.0));
        sb.atk_pct = sh_kit_bb(u, "atk", 0.5);
        sb.def_pct = sh_kit_bb(u, "def", 0.35);
        sb.block_cnt = sh_kit_bb(u, "block_cnt", 1.0);
        sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                sh_kit_bb(u, "sp_cost", 12.0), sh_kit_bb(u, "init_sp", 0.0),
                                ammo > 0 ? ammo : 12, &sb, excu2_s2_start, excu2_s2_end, NULL, a);
        t5_hook(ctx, SH_HOOK_HIT, excu2_s2_melee_dodge, a, 20, false);
    }

    t5_hook(ctx, SH_HOOK_SKILL_START, excu2_on_skill_start, a, 0, false);
    t5_hook(ctx, SH_HOOK_DAMAGED, excu2_on_damaged, a, 0, false);
    t5_hook(ctx, SH_HOOK_TICK, excu2_on_tick, a, 0, false);

    /* Module REA-Y (003): +12 ASPD with >= 2 enemies in range */
    if (t5_has_module_suffix(ctx, "003") || sh_kit_module_bb(u, "attack_speed", 0.0) > 0.0) {
        ShTraitModSpec tm;
        memset(&tm, 0, sizeof(tm));
        tm.kind = SH_TRAIT_MOD_CROWD_ASPD;
        tm.value = sh_kit_module_bb(u, "attack_speed", 12.0);
        tm.count = 2;
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }
    return true;
}

/* =========================================================================
 * 5_02: Titi (缇缇, char_4056_titi)
 * ========================================================================= */

static double titi_t0_scale(const T5Aux *a, const ShUnit *u) {
    if (a->skill_num == 2 && sh_kit_skill_active(a->rt, u->slot)) {
        return sh_kit_bb(u, "talent_scale", 2.0);
    }
    return 1.0;
}

static void titi_track_sleep(T5Aux *a, const ShBattle *b, int32_t eslot) {
    if (!a || !t5_valid(b, eslot)) return;
    int32_t eid = b->units[eslot].id;
    int32_t free_idx = -1;
    for (int32_t i = 0; i < T5_MAX_TRACK; i++) {
        if (a->sleeps[i].active && a->sleeps[i].slot == eslot && a->sleeps[i].id == eid) return;
        if (free_idx < 0 && !a->sleeps[i].active) free_idx = i;
    }
    if (free_idx >= 0) {
        a->sleeps[free_idx].active = true;
        a->sleeps[free_idx].slot = eslot;
        a->sleeps[free_idx].id = eid;
        a->sleeps[free_idx].sleep_since = b->time;
    }
}

static void titi_chain_sleep(ShBattle *b, T5Aux *a, ShUnit *u, int32_t from_slot) {
    if (!t5_valid(b, from_slot)) return;
    const ShUnit *from = &b->units[from_slot];
    double radius = sh_kit_bb(u, "range_radius", 1.5);
    double chain_sleep = sh_kit_bb(u, "sleep", 5.0);
    int32_t chain_n = (int32_t)sh_js_round(sh_kit_bb(u, "max_target", 1.0));
    if (chain_n < 1) chain_n = 1;

    int32_t cands[SH_MAX_ENEMIES];
    int32_t cn = sh_kit_enemies_in_radius(b, u->slot, from->x, from->y, radius,
                                          true, false, false, cands, SH_MAX_ENEMIES);
    /* Filter non-sleeping, non-self, sort by highest taunt -> nearest -> spawn_seq */
    int32_t filt[SH_MAX_ENEMIES];
    int32_t fn = 0;
    for (int32_t i = 0; i < cn; i++) {
        int32_t s = cands[i];
        if (s == from_slot) continue;
        ShUnit *e = &b->units[s];
        if (!e->alive || (sh_unit_stats_fast(b, e)->flags & SH_FLAG_SLEEP)) continue;
        filt[fn++] = s;
    }
    for (int32_t i = 1; i < fn; i++) {
        int32_t key = filt[i];
        ShUnit *ek = &b->units[key];
        double tk = sh_unit_stats_fast(b, ek)->taunt;
        double dk = sh_hypot_fast(ek->x - from->x, ek->y - from->y);
        int32_t j = i - 1;
        while (j >= 0) {
            ShUnit *ej = &b->units[filt[j]];
            double tj = sh_unit_stats_fast(b, ej)->taunt;
            double dj = sh_hypot_fast(ej->x - from->x, ej->y - from->y);
            bool better = (tk > tj + 1e-9) ||
                          (fabs(tk - tj) <= 1e-9 && (dk < dj - 1e-9 ||
                           (fabs(dk - dj) <= 1e-9 && ek->spawn_seq < ej->spawn_seq)));
            if (!better) break;
            filt[j + 1] = filt[j];
            j--;
        }
        filt[j + 1] = key;
    }
    int32_t applied = 0;
    for (int32_t i = 0; i < fn && applied < chain_n; i++) {
        if (sh_kit_apply_status(b, filt[i], u->slot, SH_STATUS_SLEEP, chain_sleep, 0.0)) {
            titi_track_sleep(a, b, filt[i]);
            applied++;
        }
    }
}

static void titi_apply_ward(ShBattle *b, ShUnit *src, ShUnit *ally) {
    bool entered = !(sh_unit_stats_fast(b, ally)->flags & SH_FLAG_SLEEP);
    ShKitBuffSpec bs;
    memset(&bs, 0, sizeof(bs));
    bs.flags = SH_FLAG_SLEEP;
    bs.duration = INFINITY;
    bs.visible = true;
    sh_kit_add_buff(b, ally->slot, src->slot, "titi:ward", &bs);
    t5_release_blocked(b, ally);
    if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_STATUS_APPLIED)) {
        ShHookCtx sc;
        sh_hook_ctx_init(&sc);
        sc.source_slot = src->slot;
        sc.target_slot = ally->slot;
        sc.status = SH_STATUS_SLEEP;
        sc.duration = INFINITY;
        sc.entered = entered;
        sh_hooks_emit(b->hooks, b, SH_HOOK_STATUS_APPLIED, &sc);
    }
}

static void titi_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_save_profile(a, b, u);
    if (u->ally_idx >= 0 && b->ally_ranges) b->ally_ranges[u->ally_idx].profile.no_attack = true;

    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, true, true, allies, SH_MAX_ALLIES);
    int32_t best = -1;
    double best_ratio = 2.0;
    for (int32_t i = 0; i < an; i++) {
        ShUnit *al = &b->units[allies[i]];
        if (!(al->hp > 0.0)) continue;
        double r = t5_hp_ratio(b, al);
        if (best < 0 || r < best_ratio - 1e-9 ||
            (fabs(r - best_ratio) <= 1e-9 && (al->deploy_seq > b->units[best].deploy_seq ||
             (al->deploy_seq == b->units[best].deploy_seq && al->id < b->units[best].id)))) {
            best = allies[i];
            best_ratio = r;
        }
    }
    a->pair_slot = best;
    a->pair_id = best >= 0 ? b->units[best].id : 0;
    titi_apply_ward(b, u, u);
    if (best >= 0) titi_apply_ward(b, u, &b->units[best]);
    a->acc1 = SH_KIT_AURA_INTERVAL;
}

static void titi_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    a->acc1 += dt;
    if (a->acc1 + 1e-9 < SH_KIT_AURA_INTERVAL) return;
    a->acc1 = 0.0;

    int32_t wards[2] = { u->slot, a->pair_slot };
    for (int32_t w = 0; w < 2; w++) {
        int32_t ws = wards[w];
        if (!t5_valid(b, ws)) continue;
        if (w == 1 && b->units[ws].id != a->pair_id) continue;
        ShUnit *wa = &b->units[ws];
        if (!sh_kit_unit_up(wa) || !sh_kit_has_buff(b, ws, "titi:ward")) continue;
        int32_t foes[SH_MAX_ENEMIES];
        int32_t fn = sh_kit_enemies_in_radius(b, u->slot, wa->x, wa->y, SH_KIT_RING1_RADIUS,
                                              true, false, false, foes, SH_MAX_ENEMIES);
        for (int32_t i = 0; i < fn; i++) {
            sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_SLEEP, SH_KIT_AURA_DURATION, 0.0);
        }
    }
}

static void titi_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_restore_profile(a, b, u);
    sh_kit_remove_buff_tag(b, u->slot, "titi:ward");
    if (t5_valid(b, a->pair_slot) && b->units[a->pair_slot].id == a->pair_id) {
        sh_kit_remove_buff_tag(b, a->pair_slot, "titi:ward");
    }
    a->pair_slot = -1;
}

static void titi_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason; (void)u;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t as = b->ally_slots[i];
        int32_t bidx = sh_unit_find_buff(b, &b->units[as], sh_key_hash("titi:allySleep"));
        if (bidx >= 0 && b->buff_pool[b->units[as].buff_ids[bidx]].source_uid == a->unit_slot) {
            sh_unit_remove_buff_idx(b, &b->units[as], bidx);
        }
    }
}

static void titi_on_status(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc) return;
    if (hc->status == SH_STATUS_SLEEP && t5_valid(b, hc->target_slot) &&
        b->units[hc->target_slot].side == SH_SIDE_ENEMY) {
        titi_track_sleep(a, b, hc->target_slot);
    }
}

static void titi_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->source_slot != a->unit_slot || a->in_guard) return;
    if (hc->dmg_type == SH_DMG_ELEMENTAL) return;
    if (!t5_valid(b, hc->target_slot) || b->units[hc->target_slot].side != SH_SIDE_ENEMY) return;
    ShUnit *u = &b->units[a->unit_slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (!e->alive) return;

    /* T1 (b): +extra_atk_scale arts vs non-moving enemies */
    if (t5_is_still(b, e)) {
        double ex = sh_kit_talent_bb(u, 0, "extra_atk_scale", 0.15) * titi_t0_scale(a, u);
        if (ex > 0.0) {
            a->in_guard = true;
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, ex);
            o.is_talent = true;
            sh_kit_deal_damage(b, u->slot, e->slot, &o);
            a->in_guard = false;
        }
    }
    /* S1 / S3 sleep application on hit */
    if (e->alive && sh_kit_skill_active(a->rt, u->slot) &&
        !(sh_unit_stats_fast(b, e)->flags & SH_FLAG_SLEEP)) {
        if (a->skill_num == 1) {
            double prob = sh_kit_bb(u, "attack@prob", 0.35);
            double dur = sh_kit_bb(u, "attack@sleep", 5.0);
            if (prob > 0.0 && sh_rng_chance(&b->rng, prob)) {
                sh_kit_apply_status(b, e->slot, u->slot, SH_STATUS_SLEEP, dur, 0.0);
            }
        } else if (a->skill_num == 3) {
            double dur = sh_kit_bb(u, "attack@sleep", sh_kit_bb(u, "sleep", 5.0));
            if (sh_kit_apply_status(b, e->slot, u->slot, SH_STATUS_SLEEP, dur, 0.0)) {
                titi_track_sleep(a, b, e->slot);
            }
        }
    }
}

static void titi_on_kill(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || a->skill_num != 3) return;
    int32_t vs = hc->unit_slot >= 0 ? hc->unit_slot : hc->target_slot;
    if (!t5_valid(b, vs) || b->units[vs].side != SH_SIDE_ENEMY) return;
    ShUnit *u = &b->units[a->unit_slot];
    for (int32_t i = 0; i < T5_MAX_TRACK; i++) {
        if (a->sleeps[i].active && a->sleeps[i].slot == vs && a->sleeps[i].id == b->units[vs].id) {
            a->sleeps[i].active = false;
            if (sh_kit_skill_active(a->rt, u->slot) && sh_kit_unit_up(u)) {
                titi_chain_sleep(b, a, u, vs);
            }
            break;
        }
    }
}

static void titi_on_fatal(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->prevented || a->skill_num != 3) return;
    int32_t as = hc->unit_slot >= 0 ? hc->unit_slot : hc->target_slot;
    if (!t5_valid(b, as) || as == a->unit_slot) return;
    ShUnit *al = &b->units[as];
    ShUnit *u = &b->units[a->unit_slot];
    if (al->side != SH_SIDE_ALLY || al->kind != SH_KIND_OP) return;

    int32_t gidx = sh_unit_find_buff(b, al, sh_key_hash("titi:allySleep"));
    if (gidx >= 0) {
        if (b->buff_pool[al->buff_ids[gidx]].source_uid == u->slot) hc->prevented = true;
        return;
    }
    if (!sh_kit_skill_active(a->rt, u->slot) || !sh_kit_unit_up(u)) return;
    if (!t5_unit_in_range(b, u, al)) return;
    hc->prevented = true;
    al->hp = 1.0;
    ShKitBuffSpec bs;
    memset(&bs, 0, sizeof(bs));
    bs.flags = SH_FLAG_SLEEP;
    bs.duration = INFINITY;
    bs.visible = true;
    sh_kit_add_buff(b, as, u->slot, "titi:allySleep", &bs);
}

static void titi_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    ShUnit *u = &b->units[a->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    double dt = (hc && hc->dt > 0.0) ? hc->dt : b->dt;

    /* T1 (c): sleeping enemies take damage_atk_scale * ATK arts/s */
    a->acc0 += dt;
    if (a->acc0 + 1e-9 >= 1.0) {
        a->acc0 -= 1.0;
        double dscale = sh_kit_talent_bb(u, 0, "damage_atk_scale", 0.30) * titi_t0_scale(a, u);
        if (dscale > 0.0) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, dscale);
            o.is_talent = true;
            a->in_guard = true;
            for (int32_t i = 0; i < b->enemy_count; i++) {
                int32_t es = b->enemy_slots[i];
                ShUnit *e = &b->units[es];
                if (e->alive && !e->hidden && (sh_unit_stats_fast(b, e)->flags & SH_FLAG_SLEEP)) {
                    sh_kit_deal_damage(b, u->slot, es, &o);
                }
            }
            a->in_guard = false;
        }
    }

    /* S3: wake-up burst chain + check titi:allySleep full-HP release */
    if (a->skill_num == 3) {
        double min_s = sh_kit_bb(u, "min_atk_scale", 1.0);
        double max_s = sh_kit_bb(u, "max_atk_scale", 3.0);
        double chain_sleep = sh_kit_bb(u, "sleep", 5.0);
        if (chain_sleep < 0.1) chain_sleep = 0.1;

        for (int32_t i = 0; i < T5_MAX_TRACK; i++) {
            T5SleepEntry *se = &a->sleeps[i];
            if (!se->active) continue;
            if (!t5_valid(b, se->slot) || b->units[se->slot].id != se->id || !b->units[se->slot].alive) {
                se->active = false;
                continue;
            }
            ShUnit *e = &b->units[se->slot];
            if (sh_unit_stats_fast(b, e)->flags & SH_FLAG_SLEEP) continue;
            double slept = b->time - se->sleep_since;
            se->active = false;
            if (!sh_kit_skill_active(a->rt, u->slot)) continue;
            double frac = slept / chain_sleep;
            if (frac < 0.0) frac = 0.0;
            if (frac > 1.0) frac = 1.0;
            double scale = min_s + (max_s - min_s) * frac;
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, scale);
            o.is_skill = true;
            a->in_guard = true;
            sh_kit_deal_damage(b, u->slot, e->slot, &o);
            a->in_guard = false;
            titi_chain_sleep(b, a, u, e->slot);
        }

        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t as = b->ally_slots[i];
            ShUnit *al = &b->units[as];
            if (!al->alive) continue;
            int32_t bidx = sh_unit_find_buff(b, al, sh_key_hash("titi:allySleep"));
            if (bidx >= 0 && b->buff_pool[al->buff_ids[bidx]].source_uid == u->slot) {
                if (al->hp >= sh_unit_stats_fast(b, al)->max_hp - 1e-6) {
                    sh_unit_remove_buff_idx(b, al, bidx);
                }
            }
        }
    }
}

static bool titi_t2_filter(const ShBattle *b, const ShUnit *src, const ShUnit *target, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!a || target->kind != SH_KIND_OP) return false;
    if (!t5_is_sargon_minos(a->rt, target->slot)) return false;
    double thr = sh_kit_talent_bb(src, 1, "hp_ratio", 0.5);
    const ShUnitStats *ts = sh_unit_stats_fast(b, (ShUnit *)(uintptr_t)target);
    return ts->max_hp > 0.0 && (target->hp / ts->max_hp) > thr;
}

static bool kit_5_02_titi(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T5Aux *a = t5_aux_alloc(ctx);
    if (!a) return false;
    a->skill_num = t5_skill_num(ctx, 3, "skchr_titi_1", "skchr_titi_2", "skchr_titi_3");

    /* Trait: can target and damage sleeping enemies */
    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.hit_sleep = true;
    }

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    sb.atk_pct = sh_kit_bb(u, "atk", 0.8);
    if (a->skill_num == 1) {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 30.0), sh_kit_bb(u, "init_sp", 15.0),
                                    sh_kit_bb(u, "duration", 25.0), &sb, NULL, NULL, NULL, a);
    } else if (a->skill_num == 2) {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 30.0), sh_kit_bb(u, "init_sp", 15.0),
                                    sh_kit_bb(u, "duration", 20.0), &sb,
                                    titi_s2_start, titi_s2_end, titi_s2_tick, a);
    } else {
        double mt = sh_kit_bb(u, "attack@max_target", 2.0);
        if (mt > 1.0) sb.max_targets = mt - 1.0;
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 40.0), sh_kit_bb(u, "init_sp", 25.0),
                                    sh_kit_bb(u, "duration", 25.0), &sb,
                                    NULL, titi_s3_end, NULL, a);
        t5_hook(ctx, SH_HOOK_STATUS_APPLIED, titi_on_status, a, 0, false);
        t5_hook(ctx, SH_HOOK_KILL, titi_on_kill, a, 0, false);
        t5_hook(ctx, SH_HOOK_FATAL, titi_on_fatal, a, 5, false);
    }

    /* T2 勇气的报偿: Sargon/Minos ops > 50% HP get +20 ASPD */
    ShKitAuraCfg acfg;
    memset(&acfg, 0, sizeof(acfg));
    acfg.key = "titi:vigor";
    acfg.target_side = SH_SIDE_ALLY;
    acfg.area = SH_AURA_AREA_GLOBAL;
    acfg.include_self = true;
    acfg.ops_only = true;
    acfg.spec.aspd = sh_kit_talent_bb(u, 1, "attack_speed", 20.0);
    acfg.filter_fn = titi_t2_filter;
    acfg.user_ctx = a;
    sh_kit_register_aura(ctx->rt, u->slot, &acfg);

    t5_hook(ctx, SH_HOOK_DAMAGED, titi_on_damaged, a, 0, false);
    t5_hook(ctx, SH_HOOK_TICK, titi_on_tick, a, 0, false);
    return true;
}

/* =========================================================================
 * 5_03: Blaze the Igniting Spark (烛煌, char_1040_blaze2)
 * ========================================================================= */

static void blaze2_s1_zone_pulse(ShBattle *b, int32_t caster_slot, double x, double y,
                                 double radius, int32_t pulse_idx, void *ud) {
    (void)x; (void)y; (void)pulse_idx;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !t5_valid(b, caster_slot)) return;
    double cx = x, cy = y;
    if (t5_valid(b, a->pair_slot) && b->units[a->pair_slot].id == a->pair_id &&
        sh_kit_unit_up(&b->units[a->pair_slot])) {
        cx = b->units[a->pair_slot].x;
        cy = b->units[a->pair_slot].y;
    }
    ShUnit *u = &b->units[caster_slot];
    double atk_scale = sh_kit_bb(u, "atk_scale", 1.0);
    double emul = sh_kit_bb(u, "element_multiplier", 0.25);
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_radius(b, caster_slot, cx, cy, radius, true, false, false, foes, SH_MAX_ENEMIES);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, atk_scale);
    o.is_skill = true;
    o.elem_id = SH_ELEM_BURN;
    o.elem_ratio_of_dealt = emul;
    for (int32_t i = 0; i < fn; i++) {
        sh_kit_deal_damage(b, caster_slot, foes[i], &o);
    }
}

static void blaze2_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, true, allies, SH_MAX_ALLIES);
    int32_t best = -1;
    double best_hp = -1.0;
    for (int32_t i = 0; i < an; i++) {
        ShUnit *al = &b->units[allies[i]];
        double mhp = sh_unit_stats_fast(b, al)->max_hp;
        if (best < 0 || mhp > best_hp + 1e-9 || (fabs(mhp - best_hp) <= 1e-9 && al->id < b->units[best].id)) {
            best = allies[i];
            best_hp = mhp;
        }
    }
    if (best < 0) return;
    a->pair_slot = best;
    a->pair_id = b->units[best].id;
    ShKitZoneCfg zc;
    memset(&zc, 0, sizeof(zc));
    zc.x = b->units[best].x;
    zc.y = b->units[best].y;
    zc.radius = sh_kit_bb(u, "range_radius", 1.5);
    zc.duration = sh_kit_bb(u, "max_duration", 20.0);
    zc.interval = sh_kit_bb(u, "interval", 1.0);
    zc.on_pulse = blaze2_s1_zone_pulse;
    zc.user_ctx = a;
    sh_kit_register_zone(a->rt, u->slot, &zc);
}

static void blaze2_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_save_range(a, b, u);
    t5_set_range(b, u, T5_GRID_X_2, 21);
    memset(a->tile_bits, 0, sizeof(a->tile_bits));
    a->acc1 = 0.0;
    a->acc2 = 0.0;
}

static void blaze2_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_restore_range(a, b, u);
    memset(a->tile_bits, 0, sizeof(a->tile_bits));
}

static void blaze2_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    a->acc0 = 0.0;
    t5_save_range(a, b, u);
    t5_set_range(b, u, T5_GRID_4_11, 13);
    t5_save_profile(a, b, u);
    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.splash_radius = T5_BLAZE_S3_SPLASH;
    }
}

static void blaze2_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_restore_range(a, b, u);
    t5_restore_profile(a, b, u);
}

static void blaze2_on_elem_burst(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->elem_id != SH_ELEM_BURN) return;
    ShUnit *u = &b->units[a->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    int32_t ts = hc->target_slot;
    if (t5_valid(b, ts) && b->units[ts].side == SH_SIDE_ENEMY) {
        /* T1 熔点引爆 */
        double es = sh_kit_talent_bb(u, 0, "ep_damage_scale", 3.5);
        if (es > 0.0 && b->units[ts].alive) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ELEMENTAL, es);
            o.bypass_dodge = true;
            o.is_talent = true;
            sh_kit_deal_damage(b, u->slot, ts, &o);
        }
        if (!a->flag0) { /* not downed */
            double hpr = sh_kit_talent_bb(u, 0, "hp_ratio", 0.12);
            if (hpr > 0.0) sh_kit_heal(b, u->slot, u->slot, sh_unit_stats_fast(b, u)->max_hp * hpr, false, 0.0, false);
        }
        double melt_atk = sh_kit_module_bb(u, "atk", 0.0);
        double melt_dur = sh_kit_module_bb(u, "duration", 0.0);
        if (melt_atk > 0.0 && melt_dur > 0.0) {
            ShKitBuffSpec bs;
            memset(&bs, 0, sizeof(bs));
            bs.atk_pct = melt_atk;
            sh_kit_add_timed_buff(b, u->slot, u->slot, "blaze2:meltAtk", melt_dur, &bs);
        }
    }
    /* S3: burn bursts refill ammo up to max */
    if (a->skill_num == 3) {
        ShSkillRuntime *sk = sh_kit_skill_rt(a->rt, u->slot);
        if (sk && sk->active && sk->kind == SH_SK_AMMO) {
            int32_t rec = (int32_t)sh_js_round(sh_kit_bb(u, "ammo_recover", 3.0));
            int32_t room = sk->ammo_max - sk->ammo_left;
            if (rec > room) rec = room;
            if (rec > 0) sh_skill_rt_add_ammo(sk, rec);
        }
    }
}

static void blaze2_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->source_slot != a->unit_slot || a->in_guard) return;
    if (a->skill_num != 3 || !sh_kit_skill_active(a->rt, a->unit_slot)) return;
    if (!t5_valid(b, hc->target_slot) || b->units[hc->target_slot].side != SH_SIDE_ENEMY) return;
    ShUnit *u = &b->units[a->unit_slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (t5_enemy_in_burst(b, e, SH_STATUS_BURN_BURST)) {
        double sc = sh_kit_bb(u, "attack@atk_scale", 1.0);
        if (sc > 0.0) {
            a->in_guard = true;
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ELEMENTAL, sc);
            o.bypass_dodge = true;
            o.is_skill = true;
            sh_kit_deal_damage(b, u->slot, e->slot, &o);
            a->in_guard = false;
        }
    }
}

static void blaze2_on_fatal(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->prevented) return;
    int32_t us = hc->unit_slot >= 0 ? hc->unit_slot : hc->target_slot;
    if (us != a->unit_slot || a->flag0) return; /* already downed */
    ShUnit *u = &b->units[a->unit_slot];
    hc->prevented = true;
    a->flag0 = true; /* downed */
    a->flag1 = true; /* downed this hit */
    u->hp = 1.0;
    sh_kit_force_end_skill(a->rt, u->slot, SH_SK_END_WITHDRAWN);
    t5_release_blocked(b, u);
    ShKitBuffSpec bs;
    memset(&bs, 0, sizeof(bs));
    bs.shield = sh_kit_talent_bb(u, 1, "dynamic", 6000.0);
    bs.flags = SH_FLAG_DISARM | SH_FLAG_NO_HEAL;
    bs.hp_regen_ratio = sh_kit_talent_bb(u, 1, "hp_recovery_per_sec_by_max_hp_ratio", 0.03);
    bs.block_cnt = -99.0;
    bs.duration = INFINITY;
    bs.visible = true;
    sh_kit_add_buff(b, u->slot, u->slot, "blaze2:downed", &bs);
}

static void blaze2_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc) return;
    ShUnit *u = &b->units[a->unit_slot];

    /* S2: record burning tile under attacked enemy */
    if (a->skill_num == 2 && hc->source_slot == u->slot && sh_kit_skill_active(a->rt, u->slot) &&
        t5_valid(b, hc->target_slot) && b->units[hc->target_slot].side == SH_SIDE_ENEMY) {
        int32_t r = sh_js_round_i32(b->units[hc->target_slot].y);
        int32_t c = sh_js_round_i32(b->units[hc->target_slot].x);
        if (sh_grid_in_bounds(r, c)) {
            int32_t k = r * SH_COLS + c;
            a->tile_bits[k >> 6] |= (UINT64_C(1) << (k & 63));
        }
    }

    /* Module 003: downed retaliation arts + burn */
    if (hc->target_slot == u->slot && a->flag0) {
        if (a->flag1) { a->flag1 = false; return; }
        if (a->in_guard || !t5_valid(b, hc->source_slot)) return;
        ShUnit *src = &b->units[hc->source_slot];
        double rscale = sh_kit_module_bb(u, "damage_scale", 0.0);
        double eratio = sh_kit_module_bb(u, "ep_damage_ratio", 0.0);
        if (rscale > 0.0 && src->side == SH_SIDE_ENEMY && src->alive) {
            a->in_guard = true;
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, rscale);
            o.is_talent = true;
            o.elem_id = (eratio > 0.0) ? SH_ELEM_BURN : -1;
            o.elem_ratio_of_dealt = eratio;
            sh_kit_deal_damage(b, u->slot, src->slot, &o);
            a->in_guard = false;
        }
    }
}

static void blaze2_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    ShUnit *u = &b->units[a->unit_slot];
    double dt = (hc && hc->dt > 0.0) ? hc->dt : b->dt;
    if (!sh_kit_unit_up(u)) return;

    if (u->deploy_seq != a->deploy_seq) {
        a->deploy_seq = u->deploy_seq;
        a->flag0 = false;
        a->flag1 = false;
    }

    /* Check downed revival at full HP */
    if (a->flag0) {
        if (u->hp >= sh_unit_stats_fast(b, u)->max_hp - 1e-6) {
            a->flag0 = false;
            sh_kit_remove_buff_tag(b, u->slot, "blaze2:downed");
            double stun_dur = sh_kit_talent_bb(u, 1, "stun", 3.0);
            int32_t foes[SH_MAX_ENEMIES];
            int32_t fn = sh_kit_enemies_in_radius(b, u->slot, u->x, u->y, T5_BLAZE_NEARBY_RADIUS,
                                                  true, false, false, foes, SH_MAX_ENEMIES);
            for (int32_t i = 0; i < fn; i++) {
                sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_STUN, stun_dur, 0.0);
            }
            double rally_sp = sh_kit_module_bb(u, "sp", 0.0);
            if (rally_sp > 0.0) sh_kit_grant_sp(a->rt, u->slot, rally_sp, SH_SP_REASON_GRANT);
        }
    }

    /* S3: 3% max HP/s drain while active */
    if (a->skill_num == 3 && sh_kit_skill_active(a->rt, u->slot)) {
        double lose = sh_kit_bb(u, "lose_hp_scale", 0.03);
        if (lose > 0.0) {
            a->acc0 += dt;
            int32_t g = 0;
            while (a->acc0 + 1e-9 >= 1.0 && u->alive && g++ < 8) {
                a->acc0 -= 1.0;
                sh_deal_hp_lose(b, u->slot, u->slot, sh_unit_stats_fast(b, u)->max_hp * lose);
            }
        }
    }

    /* S2: HP cost on attack + burning tiles */
    if (a->skill_num == 2 && sh_kit_skill_active(a->rt, u->slot)) {
        if (u->stat_attacks > a->last_attacks) {
            int32_t delta = u->stat_attacks - a->last_attacks;
            a->last_attacks = u->stat_attacks;
            double hpr = sh_kit_bb(u, "attack@hp_ratio", 0.03);
            if (hpr > 0.0) {
                sh_deal_hp_lose(b, u->slot, u->slot, sh_unit_stats_fast(b, u)->max_hp * hpr * (double)delta);
            }
            int32_t foes[8];
            int32_t fn = sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 3, true, false, foes);
            for (int32_t i = 0; i < fn; i++) {
                int32_t r = sh_js_round_i32(b->units[foes[i]].y);
                int32_t c = sh_js_round_i32(b->units[foes[i]].x);
                if (sh_grid_in_bounds(r, c)) {
                    int32_t k = r * SH_COLS + c;
                    a->tile_bits[k >> 6] |= (UINT64_C(1) << (k & 63));
                }
            }
        }
        a->acc1 += dt;
        if (a->acc1 + 1e-9 >= SH_KIT_AURA_INTERVAL) {
            a->acc1 = 0.0;
            a->acc2 += SH_KIT_AURA_INTERVAL;
            bool dmg_tick = (a->acc2 + 1e-9 >= 1.0);
            if (dmg_tick) a->acc2 -= 1.0;
            double mmul = 1.0 + sh_kit_bb(u, "move_speed", -0.5);
            if (mmul < 0.0) mmul = 0.0;
            double ascale = sh_kit_bb(u, "atk_scale", 0.8);
            double escale = sh_kit_bb(u, "element_damage_scale", 0.25);
            for (int32_t i = 0; i < b->enemy_count; i++) {
                int32_t es = b->enemy_slots[i];
                ShUnit *e = &b->units[es];
                if (!e->alive || e->hidden || sh_unit_is_flying_fast(b, e)) continue;
                int32_t r = sh_js_round_i32(e->y), c = sh_js_round_i32(e->x);
                if (!sh_grid_in_bounds(r, c)) continue;
                int32_t k = r * SH_COLS + c;
                if (!(a->tile_bits[k >> 6] & (UINT64_C(1) << (k & 63)))) continue;
                ShKitBuffSpec slow;
                memset(&slow, 0, sizeof(slow));
                slow.move_mul = mmul;
                if (mmul == 0.0) slow.zero_move_mul = true;
                sh_kit_add_timed_buff(b, es, u->slot, "blaze2:ground", SH_KIT_AURA_DURATION, &slow);
                if (dmg_tick && ascale > 0.0) {
                    ShKitDmgOpts o;
                    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, ascale);
                    o.is_skill = true;
                    o.elem_id = SH_ELEM_BURN;
                    o.elem_ratio_of_dealt = escale;
                    sh_kit_deal_damage(b, u->slot, es, &o);
                }
            }
        }
    } else {
        a->last_attacks = u->stat_attacks;
    }
}

static bool kit_5_03_blaze2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T5Aux *a = t5_aux_alloc(ctx);
    if (!a) return false;
    a->skill_num = t5_skill_num(ctx, 3, "skchr_blaze2_1", "skchr_blaze2_2", "skchr_blaze2_3");

    if (a->skill_num == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                   sh_kit_bb(u, "sp_cost", 20.0), sh_kit_bb(u, "init_sp", 10.0),
                                   false, blaze2_s1_start, NULL, a);
    } else if (a->skill_num == 2) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb(u, "atk", 0.6);
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", 0.9), t5_base_bat(b, u), false);
        sb.max_targets = sh_kit_bb(u, "attack@max_target", 3.0) - 1.0;
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 30.0), sh_kit_bb(u, "init_sp", 15.0),
                                    t5_dur(u, 25.0), &sb,
                                    blaze2_s2_start, blaze2_s2_end, NULL, a);
    } else {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb(u, "atk", 0.8);
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", -1.3), t5_base_bat(b, u), false);
        int32_t ammo = (int32_t)sh_js_round(sh_kit_bb(u, "attack@trigger_time", 18.0));
        sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                sh_kit_bb(u, "sp_cost", 35.0), sh_kit_bb(u, "init_sp", 20.0),
                                ammo > 0 ? ammo : 18, &sb, blaze2_s3_start, blaze2_s3_end, NULL, a);
        t5_hook(ctx, SH_HOOK_HIT, blaze2_on_hit, a, 0, false);
    }

    t5_hook(ctx, SH_HOOK_ELEMENT_BURST, blaze2_on_elem_burst, a, 0, false);
    t5_hook(ctx, SH_HOOK_FATAL, blaze2_on_fatal, a, -50, false);
    t5_hook(ctx, SH_HOOK_DAMAGED, blaze2_on_damaged, a, 0, false);
    t5_hook(ctx, SH_HOOK_TICK, blaze2_on_tick, a, 0, false);

    /* Module PRI-X (burst damage up) & PRI-Y (burst SP up) */
    double bmul = sh_kit_trait_bb(u, "damage_scale", ctx->golden ? 1.15 : 0.0);
    if (bmul > 1.0) {
        ShTraitModSpec tm;
        memset(&tm, 0, sizeof(tm));
        tm.kind = SH_TRAIT_MOD_BURST_DMG_UP;
        tm.value = bmul;
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }
    double bsp = sh_kit_module_bb(u, "sp_recovery_per_sec", t5_has_module_suffix(ctx, "003") ? 0.2 : 0.0);
    if (bsp > 0.0) {
        ShTraitModSpec tm;
        memset(&tm, 0, sizeof(tm));
        tm.kind = SH_TRAIT_MOD_BURST_SP_UP;
        tm.value = bsp;
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }
    return true;
}

/* =========================================================================
 * 5_04: Warfarin (华法琳, char_171_bldsk)
 * ========================================================================= */

static void bldsk_before_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->source_slot != a->unit_slot) return;
    if (a->skill_num != 1) return;
    ShUnit *u = &b->units[a->unit_slot];
    ShSkillRuntime *sk = sh_kit_skill_rt(a->rt, u->slot);
    if (!sk || sk->charges < 1 || sk->pending_attack) return;
    if (sh_unit_stats_fast(b, u)->flags & (SH_FLAG_STUN | SH_FLAG_SILENCE)) return;
    int32_t ts = hc->target_slot;
    if (!t5_valid(b, ts) || b->units[ts].side != SH_SIDE_ALLY) return;
    if (!(t5_hp_ratio(b, &b->units[ts]) < SH_KIT_HALF_HP - 1e-9)) return;
    if (sh_skill_rt_cast(sk, b, u)) {
        a->count0 = ts;
        if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_SKILL_START)) {
            ShHookCtx sc;
            sh_hook_ctx_init(&sc);
            sc.unit_slot = u->slot;
            sc.source_slot = u->slot;
            sh_hooks_emit(b->hooks, b, SH_HOOK_SKILL_START, &sc);
        }
    }
}

static void bldsk_on_heal(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->source_slot != a->unit_slot) return;
    if (a->count0 < 0 || hc->target_slot != a->count0 || !t5_valid(b, hc->target_slot)) return;
    a->count0 = -1;
    ShUnit *u = &b->units[a->unit_slot];
    ShUnit *tg = &b->units[hc->target_slot];
    double ratio = sh_kit_bb(u, "hp_ratio", 0.35);
    if (ratio > 0.0) {
        const ShUnitStats *us = sh_unit_stats_fast(b, u);
        const ShUnitStats *ts = sh_unit_stats_fast(b, tg);
        double hmul = (us->healing_dealt_mul > 0.0 ? us->healing_dealt_mul : 1.0) *
                      (ts->healing_taken_mul > 0.0 ? ts->healing_taken_mul : 1.0);
        hc->amount += ts->max_hp * ratio * hmul;
    }
}

static void bldsk_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    double dur = t5_dur(u, 15.0);
    double atk_p = sh_kit_bb(u, "atk", 0.60);
    ShKitBuffSpec pb;
    memset(&pb, 0, sizeof(pb));
    pb.atk_pct = atk_p;
    pb.visible = true;
    sh_kit_add_timed_buff(b, u->slot, u->slot, "bldsk:plasma", dur + 1e-6, &pb);
    a->track_count = 0;
    a->track_slots[a->track_count] = u->slot;
    a->track_ids[a->track_count++] = u->id;

    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, true, false, allies, SH_MAX_ALLIES);
    if (an > 0) {
        int32_t pick = sh_kit_pick_random_target(b, allies, an);
        if (pick >= 0) {
            sh_kit_add_timed_buff(b, pick, u->slot, "bldsk:plasma", dur + 1e-6, &pb);
            a->track_slots[a->track_count] = pick;
            a->track_ids[a->track_count++] = b->units[pick].id;
        }
    }
    a->acc0 = 0.0;
}

static void bldsk_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || a->skill_num != 2 || a->track_count <= 0) return;
    double dt = (hc && hc->dt > 0.0) ? hc->dt : b->dt;
    ShUnit *u = &b->units[a->unit_slot];
    double iv = sh_kit_bb(u, "interval", 1.0);
    if (iv < 0.1) iv = 0.1;
    double hpr = sh_kit_bb(u, "hp_ratio", 0.03);
    a->acc0 += dt;
    if (a->acc0 + 1e-9 < iv) return;
    a->acc0 -= iv;
    int32_t alive_any = 0;
    for (int32_t i = 0; i < a->track_count; i++) {
        int32_t ts = a->track_slots[i];
        if (!t5_valid(b, ts) || b->units[ts].id != a->track_ids[i] || !b->units[ts].alive) continue;
        if (!sh_kit_has_buff(b, ts, "bldsk:plasma")) continue;
        alive_any++;
        if (hpr > 0.0) {
            double loss = sh_unit_stats_fast(b, &b->units[ts])->max_hp * hpr;
            sh_deal_hp_lose(b, -1, ts, loss);
        }
    }
    if (alive_any == 0) a->track_count = 0;
}

static void bldsk_on_kill(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc) return;
    ShUnit *u = &b->units[a->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    int32_t vs = hc->unit_slot >= 0 ? hc->unit_slot : hc->target_slot;
    if (!t5_valid(b, vs) || b->units[vs].side != SH_SIDE_ENEMY) return;
    if (!t5_unit_in_range(b, u, &b->units[vs])) return;

    /* T1 血液样本回收 */
    double sp_self = sh_kit_talent_bb(u, 0, "bldsk_t_1[self].sp", 2.0);
    double sp_rand = sh_kit_talent_bb(u, 0, "bldsk_t_1[rand].sp", 2.0);
    if (sp_self > 0.0) sh_kit_grant_sp(a->rt, u->slot, sp_self, SH_SP_REASON_GRANT);

    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, true, false, allies, SH_MAX_ALLIES);
    int32_t elig[SH_MAX_ALLIES];
    int32_t en = 0;
    for (int32_t i = 0; i < an; i++) {
        int32_t as = allies[i];
        ShSkillRuntime *ask = sh_kit_skill_rt(a->rt, as);
        if (ask) {
            if (ask->kind == SH_SK_PASSIVE) continue;
            bool timed = (ask->kind == SH_SK_DURATION || ask->kind == SH_SK_AMMO);
            if (ask->active && timed) continue;
            elig[en++] = as;
        } else if (b->units[as].has_skill) {
            elig[en++] = as;
        }
    }
    if (en > 0 && sp_rand > 0.0) {
        int32_t pick = sh_kit_pick_random_target(b, elig, en);
        if (pick >= 0) sh_kit_grant_sp(a->rt, pick, sp_rand, SH_SP_REASON_GRANT);
    }
}

static bool kit_5_04_bldsk(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T5Aux *a = t5_aux_alloc(ctx);
    if (!a) return false;
    a->skill_num = t5_skill_num(ctx, 1, "skchr_bldsk_1", "skchr_bldsk_2", NULL);
    a->count0 = -1;

    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.is_heal = true;
    }

    if (a->skill_num == 2) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
                                   sh_kit_bb(u, "sp_cost", 30.0), sh_kit_bb(u, "init_sp", 15.0),
                                   false, bldsk_s2_start, NULL, a);
        t5_hook(ctx, SH_HOOK_TICK, bldsk_on_tick, a, 0, false);
    } else {
        int32_t ch = (int32_t)sh_js_round(sh_kit_bb(u, "max_charges", ctx->golden ? 3.0 : 2.0));
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_NEVER, SH_SP_ATTACK,
                                   sh_kit_bb(u, "sp_cost", 4.0), sh_kit_bb(u, "init_sp", 0.0),
                                   ch > 1 ? ch : 2, true, NULL, NULL, NULL, a);
        t5_hook(ctx, SH_HOOK_BEFORE_ATTACK, bldsk_before_attack, a, 5, false);
        t5_hook(ctx, SH_HOOK_HEAL, bldsk_on_heal, a, 10, false);
    }

    t5_hook(ctx, SH_HOOK_KILL, bldsk_on_kill, a, 0, false);

    /* Module PHY-X: heals on allies <= 50% HP * 1.15 */
    double hmul = sh_kit_trait_bb(u, "heal_scale", ctx->golden ? 1.15 : 0.0);
    if (hmul > 1.0) {
        ShTraitModSpec tm;
        memset(&tm, 0, sizeof(tm));
        tm.kind = SH_TRAIT_MOD_LOW_HP_HEAL_UP;
        tm.value = hmul;
        tm.secondary = sh_kit_trait_bb(u, "hp_ratio", SH_KIT_HALF_HP);
        tm.flag_a = true; /* <= */
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }
    return true;
}

/* =========================================================================
 * 5_05: Ulpianus (乌尔比安, char_4145_ulpia)
 * ========================================================================= */

static void ulpia_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    /* Forward anchor range (3-2: 4 tiles ahead) */
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, T5_GRID_3_2, 4, false, true, false, foes, SH_MAX_ENEMIES);
    if (fn <= 0) return;
    sh_kit_sort_targets(b, u->slot, foes, fn, SH_SORT_NEAREST_GOAL);

    int32_t main_s = -1;
    for (int32_t i = 0; i < fn; i++) {
        if (!t5_unit_in_range(b, u, &b->units[foes[i]]) && b->units[foes[i]].blocked_by < 0) { main_s = foes[i]; break; }
    }
    if (main_s < 0) {
        for (int32_t i = 0; i < fn; i++) {
            if (b->units[foes[i]].blocked_by < 0) { main_s = foes[i]; break; }
        }
    }
    if (main_s < 0) main_s = foes[0];

    ShUnit *main_e = &b->units[main_s];
    int32_t near[SH_MAX_ENEMIES];
    int32_t nn = sh_kit_enemies_in_radius(b, u->slot, main_e->x, main_e->y, SH_KIT_RING1_RADIUS,
                                          false, true, false, near, SH_MAX_ENEMIES);
    /* Sort near by distance to main_e (tie-break spawn_seq), keeping main_s first */
    for (int32_t i = 1; i < nn; i++) {
        int32_t key = near[i];
        double kd = (key == main_s) ? -1.0 : sh_hypot_fast(b->units[key].x - main_e->x, b->units[key].y - main_e->y);
        int32_t j = i - 1;
        while (j >= 0) {
            int32_t cur = near[j];
            double cd = (cur == main_s) ? -1.0 : sh_hypot_fast(b->units[cur].x - main_e->x, b->units[cur].y - main_e->y);
            if (cd < kd - 1e-9 || (fabs(cd - kd) <= 1e-9 && b->units[cur].spawn_seq <= b->units[key].spawn_seq)) break;
            near[j + 1] = cur;
            j--;
        }
        near[j + 1] = key;
    }
    int32_t max_t = (int32_t)sh_js_round(sh_kit_bb(u, "max_target", 2.0));
    if (max_t < 1) max_t = 2;
    int32_t force = (int32_t)sh_js_round(sh_kit_bb(u, "force", 1.0));
    double ascale = sh_kit_bb(u, "atk_scale", 2.4);

    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, ascale);
    o.is_skill = true;
    int32_t done = 0;
    /* Main target first */
    sh_kit_pull_to_front(b, u->slot, main_s, force);
    if (main_e->alive) sh_kit_deal_damage(b, u->slot, main_s, &o);
    done++;
    for (int32_t i = 0; i < nn && done < max_t; i++) {
        if (near[i] == main_s) continue;
        sh_kit_pull_to_front(b, u->slot, near[i], force);
        if (b->units[near[i]].alive) sh_kit_deal_damage(b, u->slot, near[i], &o);
        done++;
    }
}

static void ulpia_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    const ShGrid *g = sh_battle_grid_ro(b);
    int32_t dr = 0, dc = 0;
    sh_dir_vec((ShDir)u->dir, &dr, &dc);

    int32_t stop = 0;
    if (u->blocking_count == 0) {
        for (int32_t d = 1; d <= 6; d++) {
            int32_t r = u->tile_r + dr * d;
            int32_t c = u->tile_c + dc * d;
            if (!g || !sh_grid_in_rect(g, r, c) || g->obstacle[r * SH_COLS + c] != 0u) break;
            stop = d;
            int32_t hit_e = 0;
            for (int32_t i = 0; i < b->enemy_count; i++) {
                const ShUnit *e = &b->units[b->enemy_slots[i]];
                if (sh_kit_can_target_enemy(b, u, e, true, false, false) && sh_body_on_tile(e, r, c)) {
                    hit_e = 1;
                    break;
                }
            }
            if (hit_e) break;
        }
    }
    int32_t sr = u->tile_r + dr * stop;
    int32_t sc = u->tile_c + dc * stop;
    double radius = sh_kit_bb(u, "projectile_range", 1.5);
    double ascale = sh_kit_bb(u, "atk_scale", 1.35);
    double stun_dur = sh_kit_bb(u, "stun", 6.0);

    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_radius(b, u->slot, (double)sc, (double)sr, radius,
                                          true, false, false, foes, SH_MAX_ENEMIES);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, ascale);
    o.is_skill = true;
    for (int32_t i = 0; i < fn; i++) {
        sh_kit_deal_damage(b, u->slot, foes[i], &o);
        if (b->units[foes[i]].alive && stun_dur > 0.0) {
            sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_STUN, stun_dur, 0.0);
        }
    }
    if (!u->alive) return;

    a->has_home = false;
    a->marker_slot = -1;
    if (stop == 0) {
        t5_move_redeploy_ally(a->rt, b, u, u->tile_r, u->tile_c, false);
        return;
    }

    int32_t dest_r = -1, dest_c = -1;
    int32_t cand[2][2] = { { sr, sc }, { u->tile_r + dr * (stop + 1), u->tile_c + dc * (stop + 1) } };
    for (int32_t k = 0; k < 2; k++) {
        if ((cand[k][0] != u->tile_r || cand[k][1] != u->tile_c) &&
            t5_on_own_board(b, u, cand[k][0], cand[k][1]) &&
            t5_tile_free_melee(b, cand[k][0], cand[k][1])) {
            dest_r = cand[k][0];
            dest_c = cand[k][1];
            break;
        }
    }
    if (dest_r < 0) {
        t5_move_redeploy_ally(a->rt, b, u, u->tile_r, u->tile_c, false);
        return;
    }

    int32_t hr = u->tile_r, hc = u->tile_c;
    if (!t5_move_redeploy_ally(a->rt, b, u, dest_r, dest_c, false) || !u->alive) return;
    u->down_at_home = true;
    a->has_home = true;
    a->home_r = hr;
    a->home_c = hc;

    ShTokenSpec mspec;
    sh_token_spec_init(&mspec, SH_TOK_INERT_MARKER);
    mspec.untargetable = true;
    mspec.ground = true;
    mspec.profile.no_attack = true;
    int32_t mslot = sh_kit_spawn_token(a->rt, u->slot, "token_10039_ulpia_block", hr, hc, (ShDir)u->dir, &mspec);
    a->marker_slot = mslot;
    a->marker_id = (mslot >= 0) ? b->units[mslot].id : 0;
}

static void ulpia_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    if (u->alive) u->down_at_home = false;
    if (!a->has_home) return;
    a->has_home = false;
    if (t5_valid(b, a->marker_slot) && b->units[a->marker_slot].id == a->marker_id &&
        b->units[a->marker_slot].alive) {
        sh_token_retreat(&a->rt->tokens, b, a->marker_slot, true);
    }
    a->marker_slot = -1;
    if (u->alive && u->deployed) {
        t5_move_redeploy_ally(a->rt, b, u, a->home_r, a->home_c, true);
    }
}

static void ulpia_grant_blood_stack(ShBattle *b, T5Aux *a, ShUnit *u) {
    int32_t max_st = (int32_t)sh_js_round(sh_kit_talent_bb(u, 1, "max_stack_cnt", 9.0));
    if (max_st < 1) max_st = 9;
    ShKitBuffSpec bs;
    memset(&bs, 0, sizeof(bs));
    bs.hp_flat = sh_kit_talent_bb(u, 1, "max_hp", 120.0);
    bs.atk_flat = sh_kit_talent_bb(u, 1, "atk", 30.0);
    bs.refresh = SH_REFRESH_STACK;
    bs.max_stacks = max_st;
    bs.duration = INFINITY;
    sh_kit_add_buff(b, u->slot, u->slot, "ulpia:blood", &bs);

    int32_t thr = (int32_t)sh_js_round(sh_kit_talent_bb(u, 1, "add_block_cnt_stack_cnt", 0.0));
    if (thr > 0 && sh_kit_buff_stacks(b, u->slot, "ulpia:blood") >= thr) {
        ShKitBuffSpec bb2;
        memset(&bb2, 0, sizeof(bb2));
        bb2.block_cnt = sh_kit_talent_bb(u, 1, "block_cnt", 1.0);
        bb2.duration = INFINITY;
        sh_kit_add_buff(b, u->slot, u->slot, "ulpia:bloodBlock", &bb2);
    }

    double shp = sh_kit_talent_bb(u, 1, "ulpia_t_1[abyssal].max_hp", 60.0);
    double satk = sh_kit_talent_bb(u, 1, "ulpia_t_1[abyssal].atk", 15.0);
    if (shp > 0.0 || satk > 0.0) {
        ShKitBuffSpec sh;
        memset(&sh, 0, sizeof(sh));
        sh.hp_flat = shp;
        sh.atk_flat = satk;
        sh.refresh = SH_REFRESH_STACK;
        sh.max_stacks = (int32_t)sh_js_round(sh_kit_talent_bb(u, 1, "ulpia_t_1[abyssal].max_stack_cnt", 9.0));
        if (sh.max_stacks < 1) sh.max_stacks = 9;
        sh.duration = INFINITY;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t as = b->ally_slots[i];
            if (as != u->slot && b->units[as].kind == SH_KIND_OP && sh_kit_unit_up(&b->units[as]) &&
                t5_is_abyssal(a->rt, as)) {
                sh_kit_add_buff(b, as, u->slot, "ulpia:bloodShare", &sh);
            }
        }
    }
}

static void ulpia_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->target_slot != a->unit_slot || !(hc->amount > 0.0)) return;
    if (hc->dmg_type == SH_DMG_ELEMENTAL) return;
    ShUnit *u = &b->units[a->unit_slot];
    if (!sh_kit_unit_up(u) || !(u->hp > 0.0)) return;
    /* T1 本性的坚守 */
    double thr = sh_kit_talent_bb(u, 0, "hp_ratio", 0.5);
    double v = (t5_hp_ratio(b, u) < thr) ? sh_kit_talent_bb(u, 0, "value2", 160.0)
                                         : sh_kit_talent_bb(u, 0, "value1", 100.0);
    if (a->skill_num == 2 && sh_kit_skill_active(a->rt, u->slot)) {
        v *= sh_kit_bb(u, "talent_scale", 1.5);
    }
    if (v > 0.0) sh_kit_heal(b, u->slot, u->slot, v, false, 0.0, false);
}

static void ulpia_on_kill(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc) return;
    ShUnit *u = &b->units[a->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    int32_t vs = hc->unit_slot >= 0 ? hc->unit_slot : hc->target_slot;
    if (!t5_valid(b, vs) || b->units[vs].side != SH_SIDE_ENEMY) return;
    int32_t ks = hc->source_slot >= 0 ? hc->source_slot : hc->credit_slot;
    bool hunter_kill = (sh_kit_talent_bb(u, 1, "add_block_cnt_stack_cnt", 0.0) > 0.0) &&
                       t5_valid(b, ks) && b->units[ks].kind == SH_KIND_OP && t5_is_abyssal(a->rt, ks);
    if (ks == u->slot || hunter_kill) {
        ulpia_grant_blood_stack(b, a, u);
    }
}

static void ulpia_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->source_slot != a->unit_slot) return;
    if (!t5_valid(b, hc->target_slot) || b->units[hc->target_slot].side != SH_SIDE_ENEMY) return;
    if (b->units[hc->target_slot].blocked_by >= 0) {
        double bscale = sh_kit_trait_bb(&b->units[a->unit_slot], "damage_scale", 1.0);
        if (bscale > 0.0 && bscale != 1.0) hc->mul *= bscale;
    }
}

static bool kit_5_05_ulpia(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T5Aux *a = t5_aux_alloc(ctx);
    if (!a) return false;
    a->skill_num = t5_skill_num(ctx, 3, "skchr_ulpia_1", "skchr_ulpia_2", "skchr_ulpia_3");

    if (a->skill_num == 1) {
        ShSkillRuntime *sk = sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_CUSTOM_RANGE, SH_SP_TIME,
                                   sh_kit_bb(u, "sp_cost", 12.0), sh_kit_bb(u, "init_sp", 6.0),
                                   false, ulpia_s1_start, NULL, a);
        t5_set_trig_range(sk, T5_GRID_3_2, 4);
    } else if (a->skill_num == 2) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb(u, "atk", 1.2);
        sb.hp_pct = sh_kit_bb(u, "max_hp", 0.8);
        sb.block_cnt = sh_kit_bb(u, "block_cnt", 1.0);
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                  sh_kit_bb(u, "sp_cost", 40.0), sh_kit_bb(u, "init_sp", 0.0),
                                  0.0, &sb, NULL, NULL, NULL, a);
    } else {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.hp_pct = sh_kit_bb(u, "max_hp", 1.2);
        sb.atk_pct = sh_kit_bb(u, "atk", 1.8);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_CUSTOM_RANGE, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 30.0), sh_kit_bb(u, "init_sp", 15.0),
                                    t5_dur(u, 25.0), &sb,
                                    ulpia_s3_start, ulpia_s3_end, NULL, a);
        if (sk) sk->manual = true;
        t5_set_trig_range(sk, T5_GRID_6_1, 7);
    }

    t5_hook(ctx, SH_HOOK_DAMAGED, ulpia_on_damaged, a, 0, false);
    t5_hook(ctx, SH_HOOK_KILL, ulpia_on_kill, a, 0, false);
    t5_hook(ctx, SH_HOOK_HIT, ulpia_on_hit, a, 0, false);

    double hscale = sh_kit_trait_bb(u, "heal_scale", ctx->golden ? 1.2 : 0.0);
    if (hscale > 0.0) {
        ShKitBuffSpec ms;
        memset(&ms, 0, sizeof(ms));
        ms.healing_taken_mul = hscale;
        t5_perm_buff(b, u->slot, "ulpia:module", &ms);
    }
    return true;
}

/* =========================================================================
 * 5_06: Entelechia (隐德来希, char_4010_etlchi)
 * ========================================================================= */

static bool etlchi_is_my_candle(const T5Aux *a, const ShBattle *b, int32_t slot, int32_t *out_orig) {
    if (!a || !t5_valid(b, slot)) return false;
    int32_t id = b->units[slot].id;
    for (int32_t i = 0; i < T5_MAX_CANDLES; i++) {
        if (a->candles[i].active && a->candles[i].candle_slot == slot && a->candles[i].candle_id == id) {
            if (out_orig) *out_orig = a->candles[i].orig_slot;
            return true;
        }
    }
    return false;
}

#define T5_ETLCHI_DOT_CAP 64

typedef struct T5EtlchiDot {
    bool active;
    const ShBattle *battle;
    int32_t owner_slot;
    int32_t owner_id;
    int32_t target_slot;
    int32_t target_id;
    int32_t last_tick;
    double time_left;
    double acc;
    double interval;
    double dot_amt;
} T5EtlchiDot;

static T5EtlchiDot g_t5_etlchi_dots[T5_ETLCHI_DOT_CAP];

static void etlchi_dot_apply(const ShBattle *b, const ShUnit *u, const ShUnit *e,
                             double dot_amt, double dot_dur, double iv) {
    if (!b || !u || !e || !(dot_amt > 0.0) || !(dot_dur > 0.0)) return;
    if (!(iv > 0.0)) iv = 1.0;
    int32_t free_idx = -1;
    int32_t stale_idx = -1;
    for (int32_t i = 0; i < T5_ETLCHI_DOT_CAP; i++) {
        T5EtlchiDot *d = &g_t5_etlchi_dots[i];
        if (d->active && d->battle == b && b->tick_count < d->last_tick) {
            d->active = false;
        }
        if (d->active && d->battle == b && d->owner_slot == u->slot && d->owner_id == u->id &&
            d->target_slot == e->slot && d->target_id == e->id) {
            d->time_left = dot_dur;
            d->interval = iv;
            d->dot_amt = dot_amt;
            d->last_tick = b->tick_count;
            return;
        }
        if (!d->active && free_idx < 0) free_idx = i;
        else if (d->active && d->battle != b && stale_idx < 0) stale_idx = i;
    }
    int32_t idx = (free_idx >= 0) ? free_idx : stale_idx;
    if (idx < 0) return;
    T5EtlchiDot *d = &g_t5_etlchi_dots[idx];
    d->active = true;
    d->battle = b;
    d->owner_slot = u->slot;
    d->owner_id = u->id;
    d->target_slot = e->slot;
    d->target_id = e->id;
    d->last_tick = b->tick_count;
    d->time_left = dot_dur;
    d->acc = 0.0;
    d->interval = iv;
    d->dot_amt = dot_amt;
}

static void etlchi_s1_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    double sc = sh_kit_bb(u, "atk_scale", 1.5);
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, false, true, false, foes, SH_MAX_ENEMIES);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
    o.is_attack = true;
    o.is_skill = true;
    double base_heal = sh_kit_trait_bb(u, "value", 50.0);
    if (base_heal < 40.0) base_heal = 50.0;
    for (int32_t h = 0; h < 2; h++) {
        int32_t hits = 0;
        for (int32_t i = 0; i < fn; i++) {
            if (!b->units[foes[i]].alive) continue;
            sh_kit_deal_damage(b, u->slot, foes[i], &o);
            hits++;
        }
        if (hits > 0) sh_prof_reaper_on_aoe_hit(b, u->slot, hits, base_heal);
    }
    a->last_attacks = u->stat_attacks + 1;
    a->count1 = 0;
}

static void etlchi_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_save_profile(a, b, u);
    if (u->ally_idx >= 0 && b->ally_ranges) b->ally_ranges[u->ally_idx].profile.no_attack = true;

    int32_t best = -1, best_cnt = -1;
    double best_dist = 1e9;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t as = b->ally_slots[i];
        if (as == u->slot) continue;
        ShUnit *al = &b->units[as];
        if (!sh_kit_unit_up(al) || !al->ground || !(al->hp > 0.0) || al->player_idx != u->player_idx) continue;
        int32_t tmp[SH_MAX_ENEMIES];
        int32_t cnt = sh_kit_enemies_in_radius(b, u->slot, al->x, al->y, SH_KIT_RING1_RADIUS,
                                               true, false, false, tmp, SH_MAX_ENEMIES);
        double d = sh_hypot_fast(al->x - u->x, al->y - u->y);
        if (best < 0 || cnt > best_cnt || (cnt == best_cnt && (d < best_dist - 1e-9 ||
            (fabs(d - best_dist) <= 1e-9 && al->id < b->units[best].id)))) {
            best = as;
            best_cnt = cnt;
            best_dist = d;
        }
    }
    a->pair_slot = best;
    a->pair_id = best >= 0 ? b->units[best].id : 0;
    a->acc0 = 0.0;
}

static void etlchi_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    double iv = sh_kit_bb(u, "interval", 0.5);
    if (iv < 0.1) iv = 0.1;
    double sc = sh_kit_bb(u, "atk_scale", 0.9);
    a->acc0 += dt;
    int32_t g = 0;
    while (a->acc0 + 1e-9 >= iv && g++ < 8) {
        a->acc0 -= iv;
        int32_t carriers[2] = { u->slot, a->pair_slot };
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc);
        o.is_skill = true;
        for (int32_t c = 0; c < 2; c++) {
            int32_t cs = carriers[c];
            if (!t5_valid(b, cs)) continue;
            if (c == 1 && b->units[cs].id != a->pair_id) continue;
            ShUnit *ca = &b->units[cs];
            if (!sh_kit_unit_up(ca)) continue;
            bool air = (sh_unit_stats_fast(b, ca)->flags & SH_FLAG_LIFTOFF) != 0u;
            int32_t foes[SH_MAX_ENEMIES];
            int32_t fn = sh_kit_enemies_in_radius(b, u->slot, ca->x, ca->y, SH_KIT_RING1_RADIUS,
                                                  air, !air, false, foes, SH_MAX_ENEMIES);
            a->in_guard = true;
            for (int32_t i = 0; i < fn; i++) {
                sh_kit_deal_damage(b, u->slot, foes[i], &o);
            }
            a->in_guard = false;
        }
    }
}

static void etlchi_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_restore_profile(a, b, u);
    a->pair_slot = -1;
}

static void etlchi_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_save_range(a, b, u);
    t5_set_range(b, u, T5_GRID_2_5, 7);
    memset(a->candles, 0, sizeof(a->candles));

    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, false, true, false, foes, SH_MAX_ENEMIES);
    /* Filter non-boss, non-candle ground enemies, sort by highest HP */
    int32_t picks[SH_MAX_ENEMIES];
    int32_t pn = 0;
    for (int32_t i = 0; i < fn; i++) {
        ShUnit *e = &b->units[foes[i]];
        if (!e->alive || e->is_boss || sh_unit_is_flying_fast(b, e) || etlchi_is_my_candle(a, b, foes[i], NULL)) continue;
        picks[pn++] = foes[i];
    }
    sh_kit_sort_targets(b, u->slot, picks, pn, SH_SORT_HIGHEST_HP);
    int32_t n_candles = (int32_t)sh_js_round(sh_kit_bb(u, "attack@max_target", 3.0));
    if (n_candles < 1) n_candles = 3;
    if (n_candles > T5_MAX_CANDLES) n_candles = T5_MAX_CANDLES;
    if (pn > n_candles) pn = n_candles;

    double hp_sc = sh_kit_bb(u, "attack@max_hp_scale", 0.6);
    double def_sc = sh_kit_bb(u, "attack@def_scale", 1.0);
    double res_sc = sh_kit_bb(u, "attack@magic_resistance_scale", 1.0);

    for (int32_t i = 0; i < pn; i++) {
        ShUnit *e = &b->units[picks[i]];
        const ShUnitStats *es = sh_unit_stats_fast(b, e);
        ShSpawnEntry sp;
        memset(&sp, 0, sizeof(sp));
        sp.time = b->time;
        sp.player_idx = e->player_idx;
        sp.x = e->x;
        sp.y = e->y;
        sp.motion = SH_MOTION_GROUND;
        sp.is_boss = false;
        sp.precounted = false;
        sp.block_weight = 1;
        sp.lpr = 0;
        sp.base.max_hp = (e->hp * hp_sc > 1.0) ? (e->hp * hp_sc) : 1.0;
        sp.base.atk = 0.0;
        sp.base.def = es->def * def_sc;
        sp.base.res = es->res * res_sc;
        sp.base.aspd = 100.0;
        sp.base.bat = 1.0;
        sp.base.move_speed = 0.0;
        sp.base.mass_level = es->mass_level;
        sp.profile.no_attack = true;
        sp.profile.elem_id = -1;
        sp.route.leg_count = 1;
        sp.route.legs[0].type = SH_LEG_WAIT;
        sp.route.legs[0].r = (int16_t)sh_js_round_i32(e->y);
        sp.route.legs[0].c = (int16_t)sh_js_round_i32(e->x);
        sp.route.legs[0].wait_time = 99999.0;

        int32_t sidx = sh_battle_add_spawn(b, &sp);
        if (sidx >= 0) {
            a->candles[i].active = true;
            a->candles[i].candle_slot = -1;
            a->candles[i].candle_id = 0;
            a->candles[i].orig_slot = picks[i];
            a->candles[i].orig_id = e->id;
            a->candles[i].spawn_idx = sidx;
        }
    }
}

static void etlchi_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_restore_range(a, b, u);
    for (int32_t i = 0; i < T5_MAX_CANDLES; i++) {
        if (!a->candles[i].active) continue;
        int32_t cs = a->candles[i].candle_slot;
        if (t5_valid(b, cs) && b->units[cs].id == a->candles[i].candle_id && b->units[cs].alive) {
            sh_battle_kill_unit(b, cs, -1);
        }
        a->candles[i].active = false;
    }
}

static void etlchi_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc) return;
    if (!etlchi_is_my_candle(a, b, hc->target_slot, NULL)) return;
    if (hc->source_slot != a->unit_slot) {
        hc->cancel = true;
        return;
    }
    if (hc->dmg_type != SH_DMG_PHYS && hc->dmg_type != SH_DMG_ARTS) return;
    ShUnit *u = &b->units[a->unit_slot];
    const ShUnitStats *ss = sh_unit_stats_fast(b, u);
    const ShUnitStats *ts = sh_unit_stats_fast(b, &b->units[hc->target_slot]);
    double mit = sh_mitigate(hc->amount * hc->mul, hc->dmg_type, ts->def, ts->res,
                             hc->def_ign_flat + ss->def_ignore_flat, hc->def_ign_pct + ss->def_ignore_pct,
                             hc->res_ign_flat + ss->res_ignore_flat, hc->res_ign_pct + ss->res_ignore_pct, 0.0);
    double floor_dmg = ss->atk * T5_CANDLE_MIN_ATK;
    if (mit < floor_dmg) {
        hc->dmg_type = SH_DMG_TRUE;
        hc->amount = floor_dmg;
        hc->mul = 1.0;
    }
}

static void etlchi_on_elem_or_status(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc) return;
    if (etlchi_is_my_candle(a, b, hc->target_slot, NULL) && hc->source_slot != a->unit_slot) {
        hc->cancel = true;
    }
}

static void etlchi_apply_t1_steal(ShBattle *b, T5Aux *a, ShUnit *u, ShUnit *e) {
    if (!e || !e->alive || etlchi_is_my_candle(a, b, e->slot, NULL)) return;
    double steal = sh_kit_talent_bb(u, 0, "attack@steal_hp", 75.0);
    double cap = sh_kit_talent_bb(u, 0, "attack@steal_hp_max", 1350.0);
    double cur = a->timer0; /* stolen total */
    double room = cap - cur;
    const ShUnitStats *es = sh_unit_stats_fast(b, e);
    double avail = floor(es->max_hp - 1.0);
    double n = steal;
    if (room < n) n = room;
    if (avail < n) n = avail;
    if (n > 0.0 && !(e->is_boss && b->cfg.has_shared_boss)) {
        a->timer0 = cur + n;
        double hp0 = e->hp;
        char skey[40];
        snprintf(skey, sizeof(skey), "etlchi:steal:%d", u->id);
        int32_t bidx = sh_unit_find_buff(b, e, sh_key_hash(skey));
        double lost = (bidx >= 0 ? b->buff_pool[e->buff_ids[bidx]].value : 0.0) + n;
        ShKitBuffSpec deb;
        memset(&deb, 0, sizeof(deb));
        deb.hp_flat = -lost;
        deb.value = lost;
        deb.refresh = SH_REFRESH_REPLACE;
        deb.duration = INFINITY;
        sh_kit_add_buff(b, e->slot, u->slot, skey, &deb);
        const ShUnitStats *es2 = sh_unit_stats(b, e);
        if (e->alive && e->hp > es2->max_hp) e->hp = es2->max_hp;
        if (e->alive && e->hp > hp0) e->hp = hp0;

        ShKitBuffSpec gain;
        memset(&gain, 0, sizeof(gain));
        gain.hp_flat = a->timer0;
        gain.duration = INFINITY;
        sh_kit_add_buff(b, u->slot, u->slot, "etlchi:gain", &gain);
    }
    /* Track enemy for timed arts DoT (default 5s, 200 arts/s, refresh: extend) */
    double dot = sh_kit_talent_bb(u, 0, "magic_value", 200.0);
    double dot_dur = sh_kit_talent_bb(u, 0, "dot_duration", 5.0);
    double iv = sh_kit_talent_bb(u, 0, "interval", 1.0);
    if (dot > 0.0 && dot_dur > 0.0) {
        etlchi_dot_apply(b, u, e, dot, dot_dur, iv);
    }
}

static void etlchi_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc) return;
    ShUnit *u = &b->units[a->unit_slot];

    /* Candle damage mirror to original */
    int32_t orig_s = -1;
    if (etlchi_is_my_candle(a, b, hc->target_slot, &orig_s) && hc->amount > 0.0 &&
        hc->dmg_type != SH_DMG_ELEMENTAL) {
        if (t5_valid(b, orig_s) && b->units[orig_s].alive) {
            sh_deal_hp_lose(b, u->slot, orig_s, hc->amount);
        }
    }

    /* T1 萃血 on hitting enemy (skip DoT/skill self-reentry and elemental) */
    if (!a->in_guard && hc->source_slot == u->slot && hc->dmg_type != SH_DMG_ELEMENTAL &&
        t5_valid(b, hc->target_slot) && b->units[hc->target_slot].side == SH_SIDE_ENEMY && sh_kit_unit_up(u)) {
        a->count1++;
        etlchi_apply_t1_steal(b, a, u, &b->units[hc->target_slot]);
    }

    /* T2 重盈: once below 25% HP */
    if (hc->target_slot == u->slot && !a->flag0 && sh_kit_unit_up(u) && u->hp > 0.0) {
        double thr = sh_kit_talent_bb(u, 1, "hp_ratio", 0.25);
        if (t5_hp_ratio(b, u) < thr) {
            a->flag0 = true;
            double heal_r = sh_kit_talent_bb(u, 1, "etlchi_t_2[heal].hp_ratio", 0.50);
            sh_kit_heal(b, u->slot, u->slot, sh_unit_stats_fast(b, u)->max_hp * heal_r, false, 0.0, false);
            double dr = sh_kit_talent_bb(u, 1, "damage_resistance", 0.10);
            if (dr > 0.0) {
                ShKitBuffSpec bs;
                memset(&bs, 0, sizeof(bs));
                bs.phys_taken_mul = 1.0 - dr;
                bs.duration = INFINITY;
                sh_kit_add_buff(b, u->slot, u->slot, "etlchi:reborn", &bs);
            }
        }
    }
}

static void etlchi_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    ShUnit *u = &b->units[a->unit_slot];
    double dt = (hc && hc->dt > 0.0) ? hc->dt : b->dt;

    if (u->deploy_seq != a->deploy_seq) {
        a->deploy_seq = u->deploy_seq;
        a->timer0 = 0.0;
        a->flag0 = false;
    }

    /* Bind newly spawned candle units & kill candles whose original died */
    for (int32_t i = 0; i < T5_MAX_CANDLES; i++) {
        T5CandleLink *cl = &a->candles[i];
        if (!cl->active) continue;
        if (cl->candle_slot < 0) {
            for (int32_t j = 0; j < b->enemy_count; j++) {
                int32_t es = b->enemy_slots[j];
                if (b->units[es].spawn_idx == cl->spawn_idx && b->units[es].alive) {
                    cl->candle_slot = es;
                    cl->candle_id = b->units[es].id;
                    b->units[es].no_leak = true;
                    b->units[es].in_total = false;
                    ShKitBuffSpec cb;
                    memset(&cb, 0, sizeof(cb));
                    cb.flags = SH_FLAG_UNBLOCKABLE | SH_FLAG_NO_MOVE;
                    cb.duration = INFINITY;
                    sh_kit_add_buff(b, es, u->slot, "etlchi:candle", &cb);
                    break;
                }
            }
        }
        if (cl->candle_slot >= 0) {
            bool orig_alive = t5_valid(b, cl->orig_slot) && b->units[cl->orig_slot].id == cl->orig_id &&
                              b->units[cl->orig_slot].alive;
            bool cand_alive = t5_valid(b, cl->candle_slot) && b->units[cl->candle_slot].id == cl->candle_id &&
                              b->units[cl->candle_slot].alive;
            if (!orig_alive && cand_alive) {
                sh_battle_kill_unit(b, cl->candle_slot, -1);
                cl->active = false;
            } else if (!cand_alive) {
                cl->active = false;
            }
        }
    }

    /* T1 timed arts DoT (dot_duration=5s, interval=1s, refresh: extend) — runs even if etlchi is knocked out */
    a->in_guard = true;
    for (int32_t i = 0; i < T5_ETLCHI_DOT_CAP; i++) {
        T5EtlchiDot *d = &g_t5_etlchi_dots[i];
        if (!d->active || d->battle != b || d->owner_slot != u->slot || d->owner_id != u->id) continue;
        if (b->tick_count < d->last_tick) { d->active = false; continue; }
        d->last_tick = b->tick_count;
        int32_t es = d->target_slot;
        if (!t5_valid(b, es) || b->units[es].id != d->target_id || !b->units[es].alive) {
            d->active = false;
            continue;
        }
        d->time_left -= dt;
        d->acc += dt;
        if (d->acc + 1e-9 >= d->interval) {
            d->acc -= d->interval;
            if (d->acc < 0.0) d->acc = 0.0;
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 1.0);
            o.flat_amount = d->dot_amt;
            o.is_talent = true;
            o.is_dot = true;
            sh_kit_deal_damage(b, u->slot, es, &o);
        }
        if (d->time_left <= 1e-9 || !b->units[es].alive) {
            d->active = false;
        }
    }
    a->in_guard = false;

    if (!sh_kit_unit_up(u)) return;

    /* T2 check for native enemy attacks */
    if (!a->flag0 && u->hp > 0.0 && t5_hp_ratio(b, u) < sh_kit_talent_bb(u, 1, "hp_ratio", 0.25)) {
        a->flag0 = true;
        double heal_r = sh_kit_talent_bb(u, 1, "etlchi_t_2[heal].hp_ratio", 0.50);
        sh_kit_heal(b, u->slot, u->slot, sh_unit_stats_fast(b, u)->max_hp * heal_r, false, 0.0, false);
        double dr = sh_kit_talent_bb(u, 1, "damage_resistance", 0.10);
        if (dr > 0.0) {
            ShKitBuffSpec bs;
            memset(&bs, 0, sizeof(bs));
            bs.phys_taken_mul = 1.0 - dr;
            bs.duration = INFINITY;
            sh_kit_add_buff(b, u->slot, u->slot, "etlchi:reborn", &bs);
        }
    }

    /* Native attack bridge for reaper heal */
    if (u->stat_attacks > a->last_attacks) {
        int32_t delta = u->stat_attacks - a->last_attacks;
        a->last_attacks = u->stat_attacks;
        int32_t hit_cnt = a->count1;
        a->count1 = 0;
        double base_heal = sh_kit_trait_bb(u, "value", 50.0);
        if (base_heal < 40.0) base_heal = 50.0;
        if (hit_cnt <= 0) {
            int32_t foes[SH_MAX_ENEMIES];
            hit_cnt = sh_kit_enemies_in_range(b, u->slot, NULL, 0, false, true, false, foes, SH_MAX_ENEMIES);
        }
        for (int32_t k = 0; k < delta; k++) {
            int32_t h_this = (delta > 1) ? ((hit_cnt + delta - 1) / delta) : hit_cnt;
            if (h_this > 0) sh_prof_reaper_on_aoe_hit(b, u->slot, h_this, base_heal);
        }
    }
}

static bool kit_5_06_etlchi(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T5Aux *a = t5_aux_alloc(ctx);
    if (!a) return false;
    a->skill_num = t5_skill_num(ctx, 3, "skchr_etlchi_1", "skchr_etlchi_2", "skchr_etlchi_3");

    if (u->ally_idx >= 0 && b->ally_ranges) {
        ShAttackProfile *p = &b->ally_ranges[u->ally_idx].profile;
        p->all_in_range = true;
        p->ground_only = true;
        p->can_hit_fly = false;
    }

    if (a->skill_num == 1) {
        int32_t ch = (int32_t)sh_js_round(sh_kit_bb(u, "max_charge_time", sh_kit_bb(u, "max_charges", 1.0)));
        if (ch > 1) {
            sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                       sh_kit_bb(u, "sp_cost", 4.0), sh_kit_bb(u, "init_sp", 0.0),
                                       ch, true, NULL, NULL, etlchi_s1_attack, a);
        } else {
            sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                       sh_kit_bb(u, "sp_cost", 4.0), sh_kit_bb(u, "init_sp", 0.0),
                                       true, NULL, etlchi_s1_attack, a);
        }
    } else if (a->skill_num == 2) {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 25.0), sh_kit_bb(u, "init_sp", 15.0),
                                    t5_dur(u, 20.0), NULL,
                                    etlchi_s2_start, etlchi_s2_end, etlchi_s2_tick, a);
    } else {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb(u, "atk", 0.6);
        sb.aspd = sh_kit_bb(u, "attack_speed", 100.0);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 35.0), sh_kit_bb(u, "init_sp", 20.0),
                                    t5_dur(u, 20.0), &sb,
                                    etlchi_s3_start, etlchi_s3_end, NULL, a);
        t5_set_trig_range(sk, T5_GRID_2_5, 7);
        t5_hook(ctx, SH_HOOK_HIT, etlchi_on_hit, a, -20, false);
        t5_hook(ctx, SH_HOOK_ELEMENT_HIT, etlchi_on_elem_or_status, a, 0, false);
        t5_hook(ctx, SH_HOOK_BEFORE_STATUS, etlchi_on_elem_or_status, a, 0, false);
    }

    t5_hook(ctx, SH_HOOK_DAMAGED, etlchi_on_damaged, a, 0, false);
    t5_hook(ctx, SH_HOOK_TICK, etlchi_on_tick, a, 0, false);

    if (t5_has_module_suffix(ctx, "003") || sh_kit_module_bb(u, "attack_speed", 0.0) > 0.0) {
        ShTraitModSpec tm;
        memset(&tm, 0, sizeof(tm));
        tm.kind = SH_TRAIT_MOD_CROWD_ASPD;
        tm.value = 12.0;
        tm.count = 2;
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }
    return true;
}

/* =========================================================================
 * 5_07: Surtr (史尔特尔, char_350_surtr)
 * ========================================================================= */

static void surtr_s1_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)io_no_ammo;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    int32_t tgt[1];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, tgt) <= 0) return;
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sh_kit_bb(u, "atk_scale", 2.6));
    o.is_attack = true;
    o.is_skill = true;
    sh_kit_deal_damage(b, u->slot, tgt[0], &o);
    if (!b->units[tgt[0]].alive && sk) {
        sh_kit_grant_sp(a->rt, u->slot, sk->sp_cost, SH_SP_REASON_GRANT);
    }
}

static void surtr_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    a->timer0 = 0.0;
    a->acc0 = 0.0;
    /* Full heal ignoring no_heal / heal_free */
    sh_kit_heal(b, u->slot, u->slot, sh_unit_stats_fast(b, u)->max_hp, false, 0.0, true);
}

static void surtr_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    double peak = sh_kit_bb(u, "hp_ratio", 0.20);
    if (!(peak > 0.0)) return;
    double iv = sh_kit_bb(u, "interval", 0.2);
    if (iv < 0.05) iv = 0.05;
    double ramp = sh_kit_bb(u, "duration", 60.0);
    if (!(ramp > 0.0)) ramp = 60.0;
    if (ramp < 0.1) ramp = 0.1;

    a->timer0 += dt;
    a->acc0 += dt;
    int32_t g = 0;
    while (a->acc0 + 1e-9 >= iv && u->alive && g++ < 16) {
        a->acc0 -= iv;
        double frac = a->timer0 / ramp;
        if (frac > 1.0) frac = 1.0;
        double rate = peak * frac;
        if (rate > 0.0) {
            double loss = sh_unit_stats_fast(b, u)->max_hp * rate * iv;
            if (a->flag0 && u->hp - loss < 1.0) {
                u->hp = 1.0;
            } else {
                sh_deal_hp_lose(b, u->slot, u->slot, loss);
            }
        }
    }
}

static void surtr_ember_withdraw(ShBattle *b, uint32_t sched_id, int32_t fire_count, void *ud) {
    (void)sched_id; (void)fire_count;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    ShUnit *u = &b->units[a->unit_slot];
    if (u->alive && u->deploy_seq == a->count0) {
        a->flag0 = false;
        sh_kit_retreat_self(a->rt, b, u->slot, -1.0);
    }
}

static void surtr_on_fatal(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->prevented) return;
    int32_t us = hc->unit_slot >= 0 ? hc->unit_slot : hc->target_slot;
    if (us != a->unit_slot) return;
    ShUnit *u = &b->units[a->unit_slot];
    hc->prevented = true;
    u->hp = 1.0;
    if (a->flag0) return;
    a->flag0 = true;
    a->count0 = u->deploy_seq;
    double wait = sh_kit_talent_bb(u, 1, "surtr_t_2[withdraw].interval", 8.0);
    ShKitBuffSpec bs;
    memset(&bs, 0, sizeof(bs));
    bs.flags = SH_FLAG_NO_HEAL | SH_FLAG_HEAL_FREE;
    bs.aspd = sh_kit_talent_bb(u, 1, "surtr_t_2[withdraw].attack_speed", 0.0);
    bs.duration = INFINITY;
    bs.visible = true;
    sh_kit_add_buff(b, u->slot, u->slot, "surtr:ember", &bs);
    if (b->hooks) {
        sh_sched_after(b->hooks, b->time, wait, surtr_ember_withdraw, a, u->slot, false);
    }
}

static void surtr_s2_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->source_slot != a->unit_slot) return;
    if (a->skill_num != 2 || !sh_kit_skill_active(a->rt, a->unit_slot)) return;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, a->unit_slot, NULL, 0, false, true, false, foes, SH_MAX_ENEMIES);
    if (fn == 1) {
        double solo = sh_kit_bb(&b->units[a->unit_slot], "attack@surtr_s_2[critical].atk_scale", 1.4);
        if (solo > 1.0) hc->amount *= solo;
    }
}

static void surtr_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    ShUnit *u = &b->units[a->unit_slot];
    if (u->deploy_seq != a->deploy_seq) {
        a->deploy_seq = u->deploy_seq;
        a->flag0 = false;
    }
    if (a->flag0 && u->alive && u->hp < 1.0) u->hp = 1.0;
}

static bool kit_5_07_surtr(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T5Aux *a = t5_aux_alloc(ctx);
    if (!a) return false;
    a->skill_num = t5_skill_num(ctx, 3, "skchr_surtr_1", "skchr_surtr_2", "skchr_surtr_3");

    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.dmg_type = SH_DMG_ARTS;
    }

    if (a->skill_num == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                   sh_kit_bb(u, "sp_cost", 4.0), sh_kit_bb(u, "init_sp", 0.0),
                                   true, NULL, surtr_s1_attack, a);
    } else if (a->skill_num == 2) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb(u, "atk", 1.0);
        sb.range_extend = sh_kit_bb(u, "ability_range_forward_extend", 1.0);
        sb.max_targets = sh_kit_bb(u, "attack@max_target", 2.0) - 1.0;
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 18.0), sh_kit_bb(u, "init_sp", 9.0),
                                    sh_kit_bb(u, "duration", 18.0), &sb, NULL, NULL, NULL, a);
        t5_set_trig_range(sk, T5_GRID_SURTR_S2, 3);
        t5_hook(ctx, SH_HOOK_HIT, surtr_s2_hit, a, 0, false);
    } else {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb(u, "atk", 2.8);
        double mhp = sh_kit_bb(u, "max_hp", 5000.0);
        if (fabs(mhp) > 5.0) sb.hp_flat = mhp;
        else sb.hp_pct = mhp;
        sb.range_extend = sh_kit_bb(u, "ability_range_forward_extend", 2.0);
        sb.max_targets = sh_kit_bb(u, "attack@max_target", 3.0) - 1.0;
        ShSkillRuntime *sk = sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
                                  sh_kit_bb(u, "sp_cost", 5.0), sh_kit_bb(u, "init_sp", 0.0),
                                  0.0, &sb, surtr_s3_start, NULL, surtr_s3_tick, a);
        t5_set_trig_range(sk, T5_GRID_3_2, 4);
    }

    /* T1 熔火: permanent ignore 20 RES */
    ShKitBuffSpec t1b;
    memset(&t1b, 0, sizeof(t1b));
    t1b.res_ignore_flat = sh_kit_talent_bb(u, 0, "magic_resist_penetrate_fixed", 20.0);
    t5_perm_buff(b, u->slot, "surtr:magma", &t1b);

    t5_hook(ctx, SH_HOOK_FATAL, surtr_on_fatal, a, -60, false);
    t5_hook(ctx, SH_HOOK_TICK, surtr_on_tick, a, 0, false);

    /* Module AFT-X (+8 ASPD when unblocked) / AFT-Y (10% arts fragile on blocked) */
    double mod_aspd = sh_kit_trait_bb(u, "attack_speed", ctx->golden ? 8.0 : 0.0);
    if (mod_aspd > 0.0) {
        ShTraitModSpec tm;
        memset(&tm, 0, sizeof(tm));
        tm.kind = SH_TRAIT_MOD_UNBLOCKED_ASPD;
        tm.value = mod_aspd;
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }
    double mod_frag = sh_kit_trait_bb(u, "damage_scale", t5_has_module_suffix(ctx, "003") ? 1.1 : 1.0) - 1.0;
    if (mod_frag > 0.0) {
        ShTraitModSpec tm;
        memset(&tm, 0, sizeof(tm));
        tm.kind = SH_TRAIT_MOD_BLOCK_FRAGILE;
        tm.value = mod_frag;
        tm.status_id = SH_STATUS_ARTS_FRAGILE;
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }
    return true;
}

/* =========================================================================
 * 5_08: Horn (号角, char_4039_horn)
 * ========================================================================= */

static void horn_s1_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    int32_t tgt[1];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, tgt) <= 0) return;
    ShUnit *e = &b->units[tgt[0]];
    double ascale = sh_kit_bb(u, "atk_scale", 2.2);
    bool ranged = (sh_prof_fortress_mode(b, u) == SH_FORTRESS_RANGED_ARTILLERY);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, ascale);
    o.is_attack = true;
    o.is_skill = true;
    if (ranged) {
        double pr = sh_kit_bb(u, "projectile_range", 1.7);
        double pd = sh_kit_bb(u, "projectile_delay_time", 6.0);
        sh_kit_deal_splash(b, u->slot, e->x, e->y, pr, &o, false, true, 0, NULL);
        for (int32_t i = 0; i < T5_MAX_FLARES; i++) {
            if (!a->flares[i].active) {
                a->flares[i].active = true;
                a->flares[i].x = e->x;
                a->flares[i].y = e->y;
                a->flares[i].until = b->time + pd;
                break;
            }
        }
    } else {
        sh_kit_deal_damage(b, u->slot, e->slot, &o);
    }
}

static void horn_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)b; (void)u;
    T5Aux *a = (T5Aux *)ud;
    if (a) a->flag1 = false;
}

static void horn_s2_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)io_no_ammo;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !sk) return;
    int32_t shot = sk->ammo_max - sk->ammo_left + 1;
    bool over = ((double)shot > (double)sk->ammo_max * T5_HORN_S2_OVERLOAD_AT + 1e-9);
    a->flag1 = over;

    int32_t tgt[1];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, tgt) <= 0) return;
    ShUnit *e = &b->units[tgt[0]];
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sh_kit_bb(u, "attack@s2.atk_scale", 1.5));
    o.is_attack = true;
    o.is_skill = true;
    sh_kit_deal_splash(b, u->slot, e->x, e->y, 1.1, &o, false, true, 0, NULL);

    if (over) {
        double magic = sh_kit_bb(u, "attack@s2.magic_atk_scale", 1.2);
        if (magic > 0.0) {
            ShKitDmgOpts mo;
            sh_kit_dmg_opts_default(&mo, SH_DMG_ARTS, magic);
            mo.is_skill = true;
            mo.is_splash = true;
            sh_kit_deal_splash(b, u->slot, e->x, e->y, 1.1, &mo, false, true, 0, NULL);
        }
    }
}

static void horn_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)b; (void)u;
    T5Aux *a = (T5Aux *)ud;
    if (!a) return;
    a->timer0 = 0.0;
    a->acc0 = 0.0;
    a->flag1 = false;
}

static void horn_s3_overdrive(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    a->flag1 = true;
    double base_atk = sh_kit_bb(u, "atk", 0.5);
    double ov_atk = sh_kit_bb(u, "horn_s_3[overload_start].atk", 1.0);
    double delta = ov_atk - base_atk;
    if (fabs(delta) > 1e-9) {
        ShKitBuffSpec bs;
        memset(&bs, 0, sizeof(bs));
        bs.atk_pct = delta;
        bs.duration = INFINITY;
        bs.visible = true;
        sh_kit_add_buff(b, u->slot, u->slot, "horn:overload", &bs);
    }
}

static void horn_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    a->timer0 += dt;
    if (!a->flag1) return;
    double ov_peak = sh_kit_bb(u, "horn_s_3[overload_start].hp_ratio", 0.12);
    if (!(ov_peak > 0.0)) return;
    double ov_iv = sh_kit_bb(u, "horn_s_3[overload_start].interval", 0.2);
    if (ov_iv < 0.05) ov_iv = 0.05;
    double total = sk ? sk->duration : 24.0;
    double ov_ramp = sh_kit_bb(u, "horn_s_3[overload_start].damage_duration", total * 0.5);
    if (ov_ramp < 0.1) ov_ramp = 0.1;
    double main_dur = total - ov_ramp;

    a->acc0 += dt;
    int32_t g = 0;
    while (a->acc0 + 1e-9 >= ov_iv && u->alive && g++ < 16) {
        a->acc0 -= ov_iv;
        double frac = (a->timer0 - main_dur) / ov_ramp;
        if (frac < 0.0) frac = 0.0;
        if (frac > 1.0) frac = 1.0;
        double rate = ov_peak * frac;
        if (rate > 0.0) {
            sh_deal_hp_lose(b, u->slot, u->slot, sh_unit_stats_fast(b, u)->max_hp * rate * ov_iv);
        }
    }
}

static void horn_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    T5Aux *a = (T5Aux *)ud;
    if (a) a->flag1 = false;
    sh_kit_remove_buff_tag(b, u->slot, "horn:overload");
}

static void horn_on_fatal(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->prevented) return;
    int32_t us = hc->unit_slot >= 0 ? hc->unit_slot : hc->target_slot;
    if (us != a->unit_slot || a->flag0) return;
    ShUnit *u = &b->units[a->unit_slot];
    hc->prevented = true;
    a->flag0 = true; /* T2 血战 once per deployment */
    ShKitBuffSpec bs;
    memset(&bs, 0, sizeof(bs));
    bs.hp_mul = 1.0 - sh_kit_talent_bb(u, 1, "max_hp", 0.5);
    bs.aspd = sh_kit_talent_bb(u, 1, "attack_speed", 18.0);
    bs.def_pct = sh_kit_talent_bb(u, 1, "def", 0.18);
    bs.duration = INFINITY;
    bs.visible = true;
    sh_kit_add_buff(b, u->slot, u->slot, "horn:bloodBattle", &bs);
    if (u->hp < 1.0) u->hp = 1.0;
    sh_kit_heal(b, u->slot, u->slot, sh_unit_stats(b, u)->max_hp * sh_kit_talent_bb(u, 1, "hp_ratio", 1.0),
                false, 0.0, false);
}

static void horn_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->source_slot != a->unit_slot) return;
    if (!t5_valid(b, hc->target_slot) || b->units[hc->target_slot].side != SH_SIDE_ENEMY) return;
    if (b->units[hc->target_slot].blocked_by >= 0) {
        double mul = sh_kit_trait_bb(&b->units[a->unit_slot], "atk_scale", 1.0);
        if (mul > 1.0 && hc->dmg_type != SH_DMG_ELEMENTAL) hc->amount *= mul;
    }
}

static void horn_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    ShUnit *u = &b->units[a->unit_slot];
    if (u->deploy_seq != a->deploy_seq) {
        a->deploy_seq = u->deploy_seq;
        a->flag0 = false;
    }
    if (a->skill_num == 1) {
        double dt = (hc && hc->dt > 0.0) ? hc->dt : b->dt;
        a->acc1 += dt;
        if (a->acc1 + 1e-9 >= SH_KIT_AURA_INTERVAL) {
            a->acc1 = 0.0;
            double pr = sh_kit_bb(u, "projectile_range", 1.7);
            for (int32_t i = 0; i < T5_MAX_FLARES; i++) {
                if (!a->flares[i].active) continue;
                if (a->flares[i].until <= b->time + 1e-9) { a->flares[i].active = false; continue; }
                int32_t foes[SH_MAX_ENEMIES];
                int32_t fn = sh_kit_enemies_in_radius(b, u->slot, a->flares[i].x, a->flares[i].y, pr,
                                                      true, false, true, foes, SH_MAX_ENEMIES);
                for (int32_t j = 0; j < fn; j++) {
                    sh_kit_apply_status(b, foes[j], u->slot, SH_STATUS_REVEAL, SH_KIT_AURA_DURATION, 0.0);
                }
            }
        }
    }
}

static bool horn_t1_filter(const ShBattle *b, const ShUnit *src, const ShUnit *target, void *ud) {
    (void)src;
    T5Aux *a = (T5Aux *)ud;
    return a && t5_is_defender(b, a->rt, target->slot);
}

static bool kit_5_08_horn(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T5Aux *a = t5_aux_alloc(ctx);
    if (!a) return false;
    a->skill_num = t5_skill_num(ctx, 3, "skchr_horn_1", "skchr_horn_2", "skchr_horn_3");

    if (a->skill_num == 1) {
        int32_t ch = (int32_t)sh_js_round(sh_kit_bb(u, "max_charges", ctx->golden ? 2.0 : 1.0));
        if (ch > 1) {
            sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                       sh_kit_bb(u, "sp_cost", 10.0), sh_kit_bb(u, "init_sp", 0.0),
                                       ch, true, NULL, NULL, horn_s1_attack, a);
        } else {
            sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                       sh_kit_bb(u, "sp_cost", 10.0), sh_kit_bb(u, "init_sp", 0.0),
                                       true, NULL, horn_s1_attack, a);
        }
    } else if (a->skill_num == 2) {
        int32_t ammo = (int32_t)sh_js_round(sh_kit_bb(u, "attack@s2.trigger_time", 10.0));
        sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                sh_kit_bb(u, "sp_cost", 25.0), sh_kit_bb(u, "init_sp", 15.0),
                                ammo > 0 ? ammo : 10, NULL, horn_s2_start, NULL, horn_s2_attack, a);
    } else {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb(u, "atk", 0.5);
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", -1.2), t5_base_bat(b, u), false);
        sh_kit_setup_skill_overdrive(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                     sh_kit_bb(u, "sp_cost", 35.0), sh_kit_bb(u, "init_sp", 20.0),
                                     sh_kit_bb(u, "duration", 24.0), &sb,
                                     horn_s3_start, horn_s3_overdrive, horn_s3_end, horn_s3_tick, a);
    }

    /* T1 军事要塞: all Defenders ATK +20% */
    ShKitAuraCfg acfg;
    memset(&acfg, 0, sizeof(acfg));
    acfg.key = "horn:fortress";
    acfg.target_side = SH_SIDE_ALLY;
    acfg.area = SH_AURA_AREA_GLOBAL;
    acfg.include_self = true;
    acfg.ops_only = true;
    acfg.spec.atk_pct = sh_kit_talent_bb(u, 0, "atk", 0.20);
    acfg.filter_fn = horn_t1_filter;
    acfg.user_ctx = a;
    sh_kit_register_aura(ctx->rt, u->slot, &acfg);

    t5_hook(ctx, SH_HOOK_FATAL, horn_on_fatal, a, -40, false);
    t5_hook(ctx, SH_HOOK_HIT, horn_on_hit, a, 0, false);
    t5_hook(ctx, SH_HOOK_TICK, horn_on_tick, a, 0, false);

    /* Module FOR-Y: ASPD +10 while not blocking */
    double my_aspd = sh_kit_module_bb(u, "attack_speed", t5_has_module_suffix(ctx, "003") ? 10.0 : 0.0);
    if (my_aspd > 0.0) {
        ShTraitModSpec tm;
        memset(&tm, 0, sizeof(tm));
        tm.kind = SH_TRAIT_MOD_UNBLOCKED_ASPD;
        tm.value = my_aspd;
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }
    return true;
}

/* =========================================================================
 * 5_09: Civilight Eterna (魔王, char_4134_cetsyr)
 * ========================================================================= */

static void cetsyr_inspire_all(ShBattle *b, ShUnit *u) {
    double inspire = sh_kit_bb(u, "max_hp", 0.65);
    if (!(inspire > 0.0)) return;
    double hp = sh_unit_stats_fast(b, u)->max_hp * inspire;
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, true, false, allies, SH_MAX_ALLIES);
    for (int32_t i = 0; i < an; i++) {
        sh_kit_inspire_stat(b, allies[i], u->slot, SH_INSPIRE_HP, hp, SH_KIT_AURA_DURATION);
    }
}

static void cetsyr_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    a->bard.aura_ratio = sh_kit_bb(u, "attack@atk_to_hp_recovery_ratio", 0.20);
}

static void cetsyr_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    a->bard.aura_ratio = sh_kit_trait_bb(u, "attack@atk_to_hp_recovery_ratio", 0.10);
}

static void cetsyr_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    a->mote_count = a->count0 + 3;
    if (a->mote_count > 8) a->mote_count = 8;
    for (int32_t k = 0; k < a->mote_count; k++) a->mote_ready_at[k] = -1e9;
    a->acc0 = 0.0;
}

static void cetsyr_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    a->acc0 += dt;
    if (a->acc0 + 1e-9 >= SH_KIT_AURA_INTERVAL) {
        a->acc0 = 0.0;
        double atk_v = sh_unit_stats_fast(b, u)->atk * sh_kit_bb(u, "attack@atk", 0.65);
        if (atk_v > 0.0) {
            int32_t allies[SH_MAX_ALLIES];
            int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, true, false, allies, SH_MAX_ALLIES);
            for (int32_t i = 0; i < an; i++) {
                sh_kit_inspire_stat(b, allies[i], u->slot, SH_INSPIRE_ATK, atk_v, SH_KIT_AURA_DURATION);
            }
        }
    }
}

static void cetsyr_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    a->mote_count = a->count0;
}

static void cetsyr_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_save_range(a, b, u);
    t5_set_range(b, u, T5_GRID_X2_21, 21);
    a->bard.aura_ratio = sh_kit_bb(u, "attack@atk_to_hp_recovery_ratio", 0.65);
    a->acc0 = 0.0;
    a->acc1 = 0.0;
    cetsyr_inspire_all(b, u);
}

static void cetsyr_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    a->acc0 += dt;
    if (a->acc0 + 1e-9 >= SH_KIT_AURA_INTERVAL) {
        a->acc0 = 0.0;
        cetsyr_inspire_all(b, u);
    }
    double share_iv = sh_kit_bb(u, "attack@cetsyr_s_3[cal_hp_ratio].interval", 2.0);
    if (share_iv < 0.1) share_iv = 0.1;
    a->acc1 += dt;
    if (a->acc1 + 1e-9 >= share_iv) {
        a->acc1 -= share_iv;
        int32_t allies[SH_MAX_ALLIES];
        int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, false, allies, SH_MAX_ALLIES);
        if (an < 2) return;
        double sum_hp = 0.0, sum_max = 0.0;
        for (int32_t i = 0; i < an; i++) {
            ShUnit *al = &b->units[allies[i]];
            sum_hp += al->hp;
            sum_max += sh_unit_stats_fast(b, al)->max_hp;
        }
        if (!(sum_max > 0.0)) return;
        double ratio = fmin(1.0, sum_hp / sum_max);
        for (int32_t i = 0; i < an; i++) {
            ShUnit *al = &b->units[allies[i]];
            double mhp = sh_unit_stats_fast(b, al)->max_hp;
            double nhp = mhp * ratio;
            if (nhp < 1.0) nhp = 1.0;
            if (nhp > mhp) nhp = mhp;
            al->hp = nhp;
        }
    }
}

static void cetsyr_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    a->bard.aura_ratio = sh_kit_trait_bb(u, "attack@atk_to_hp_recovery_ratio", 0.10);
    t5_restore_range(a, b, u);
    uint32_t kh = sh_key_hash("inspire:hp");
    for (int32_t i = 0; i < b->ally_count; i++) {
        ShUnit *al = &b->units[b->ally_slots[i]];
        int32_t bi = sh_unit_find_buff(b, al, kh);
        if (bi >= 0 && b->buff_pool[al->buff_ids[bi]].source_uid == u->slot) {
            sh_unit_remove_buff_idx(b, al, bi);
        }
    }
}

static void cetsyr_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc) return;
    ShUnit *u = &b->units[a->unit_slot];
    if (u->removed) return;
    if (!t5_valid(b, hc->target_slot) || b->units[hc->target_slot].side != SH_SIDE_ALLY) return;
    if (b->units[hc->target_slot].player_idx != u->player_idx) return;
    if (!t5_valid(b, hc->source_slot) || b->units[hc->source_slot].side != SH_SIDE_ENEMY) return;
    if (!sh_csys_unit_has_enemy_tag(b, hc->source_slot, T5_ETAG_SARKAZ)) return;
    if (!sh_kit_is_leader(b, a->rt, u, SH_KIT_ST_FLAG_LEADER_TAG0)) return;
    double dr = sh_kit_talent_bb(u, 1, "damage_resistance", 0.10);
    if (dr > 0.0) hc->mul *= (1.0 - dr);
}

static void cetsyr_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    ShUnit *u = &b->units[a->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    double dt = (hc && hc->dt > 0.0) ? hc->dt : b->dt;

    if (u->deploy_seq != a->deploy_seq) {
        a->deploy_seq = u->deploy_seq;
        for (int32_t k = 0; k < 8; k++) a->mote_ready_at[k] = 0.0;
    }

    /* Bard regen aura + mote 1.5x multiplier */
    a->bard.acc += dt;
    if (a->bard.acc + 1e-9 >= a->bard.interval) {
        a->bard.acc = 0.0;
        double base_regen = sh_unit_stats_fast(b, u)->atk * a->bard.aura_ratio;
        double mote_mul = sh_kit_talent_bb(u, 0, "attack@trait_mul", 1.5);
        int32_t allies[SH_MAX_ALLIES];
        int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, false, allies, SH_MAX_ALLIES);
        for (int32_t i = 0; i < an; i++) {
            double v = base_regen;
            if (sh_kit_has_buff(b, allies[i], "cetsyr:mote")) v *= mote_mul;
            ShKitBuffSpec rb;
            memset(&rb, 0, sizeof(rb));
            rb.hp_regen = v;
            sh_kit_add_timed_buff(b, allies[i], u->slot, "bard:regen", a->bard.buff_dur, &rb);
        }
    }

    /* T1 过往尘埃: orbiting motes collision + module check every 0.25s */
    a->acc2 += dt;
    if (a->acc2 + 1e-9 >= SH_KIT_AURA_INTERVAL) {
        a->acc2 = 0.0;
        int32_t cnt = a->mote_count;
        double orbit = sh_kit_talent_bb(u, 0, "range_radius", 1.15);
        double spd = sh_kit_talent_bb(u, 0, "dynamic_spd", 30.0) * T5_PI / 180.0;
        double cd = sh_kit_talent_bb(u, 0, "cooldown", 6.0);
        double dur = sh_kit_talent_bb(u, 0, "talent_duration", 6.0);
        bool keep = sh_kit_skill_active(a->rt, u->slot);
        double reach = orbit + T5_MOTE_HIT_RADIUS + 0.01;

        int32_t cands[SH_MAX_ALLIES];
        int32_t cn = sh_kit_allies_in_radius(b, u->slot, u->x, u->y, reach, true, true, cands, SH_MAX_ALLIES);
        if (cnt > 0 && cn > 0) {
            int32_t fr = 0, fc = 0, lr = 0, lc = 0;
            sh_dir_vec((ShDir)u->dir, &fr, &fc);
            sh_rotate_offset(1, 0, (ShDir)u->dir, &lr, &lc);
            double t = b->time - u->deployed_at;
            for (int32_t k = 0; k < cnt; k++) {
                if (a->mote_ready_at[k] > b->time + 1e-9) continue;
                double ang = spd * t + (2.0 * T5_PI * (double)k) / (double)cnt;
                double ca = sh_cos(ang), sa = sh_sin(ang);
                double mx = u->x + orbit * ((double)fc * ca + (double)lc * sa);
                double my = u->y + orbit * ((double)fr * ca + (double)lr * sa);
                int32_t hit = -1;
                double hd = INFINITY;
                for (int32_t j = 0; j < cn; j++) {
                    if (sh_kit_has_buff(b, cands[j], "cetsyr:mote")) continue;
                    double d = sh_hypot_fast(b->units[cands[j]].x - mx, b->units[cands[j]].y - my);
                    if (d <= T5_MOTE_HIT_RADIUS + 1e-9 && d < hd) { hd = d; hit = cands[j]; }
                }
                if (hit >= 0) {
                    ShKitBuffSpec mb;
                    memset(&mb, 0, sizeof(mb));
                    mb.visible = true;
                    sh_kit_add_timed_buff(b, hit, u->slot, "cetsyr:mote", dur, &mb);
                    if (!keep) a->mote_ready_at[k] = b->time + cd;
                }
            }
        }

        /* Module: >= 2 other ops in range -> ATK +8% */
        ShOpKitState *st = sh_kit_state(a->rt, u->slot);
        double mod_atk = sh_kit_module_bb(u, "atk", (st && st->golden) ? 0.08 : 0.0);
        if (mod_atk > 0.0) {
            int32_t need = (int32_t)sh_js_round(sh_kit_module_bb(u, "cnt", 2.0));
            int32_t others[SH_MAX_ALLIES];
            int32_t on = sh_kit_allies_in_range(b, u->slot, NULL, 0, true, true, others, SH_MAX_ALLIES);
            if (on >= need) {
                ShKitBuffSpec mb;
                memset(&mb, 0, sizeof(mb));
                mb.atk_pct = mod_atk;
                sh_kit_add_timed_buff(b, u->slot, u->slot, "cetsyr:module", SH_KIT_AURA_DURATION, &mb);
            }
        }
    }
}

static bool kit_5_09_cetsyr(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T5Aux *a = t5_aux_alloc(ctx);
    if (!a) return false;
    a->skill_num = t5_skill_num(ctx, 3, "skchr_cetsyr_1", "skchr_cetsyr_2", "skchr_cetsyr_3");
    ctx->st->flags |= SH_KIT_ST_FLAG_LEADER_TAG0 | SH_KIT_ST_FLAG_NO_INSPIRE;

    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.no_attack = true;
    }

    sh_bard_init(&a->bard, sh_kit_trait_bb(u, "attack@atk_to_hp_recovery_ratio", 0.10));
    a->mote_count = (int32_t)sh_js_round(sh_kit_talent_bb(u, 0, "cnt", 3.0));
    if (a->mote_count < 0) a->mote_count = 0;
    if (a->mote_count > 8) a->mote_count = 8;
    a->count0 = a->mote_count;

    if (a->skill_num == 1) {
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
                                  sh_kit_bb(u, "sp_cost", 35.0), sh_kit_bb(u, "init_sp", 0.0),
                                  0.0, NULL, cetsyr_s1_start, cetsyr_s1_end, NULL, a);
    } else if (a->skill_num == 2) {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 35.0), sh_kit_bb(u, "init_sp", 15.0),
                                    t5_dur(u, 20.0), NULL,
                                    cetsyr_s2_start, cetsyr_s2_end, cetsyr_s2_tick, a);
    } else {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 45.0), sh_kit_bb(u, "init_sp", 25.0),
                                    sh_kit_bb(u, "duration", 30.0), NULL,
                                    cetsyr_s3_start, cetsyr_s3_end, cetsyr_s3_tick, a);
    }

    t5_hook(ctx, SH_HOOK_HIT, cetsyr_on_hit, a, 0, false);
    t5_hook(ctx, SH_HOOK_TICK, cetsyr_on_tick, a, 0, false);
    return true;
}

/* =========================================================================
 * 5_10: Suzuran (铃兰, char_358_lisa)
 * ========================================================================= */

static void lisa_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_save_profile(a, b, u);
    if (u->ally_idx >= 0 && b->ally_ranges) b->ally_ranges[u->ally_idx].profile.no_attack = true;
    a->acc0 = SH_KIT_AURA_INTERVAL;
    a->acc1 = 0.0;
}

static void lisa_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    a->acc0 += dt;
    if (a->acc0 + 1e-9 >= SH_KIT_AURA_INTERVAL) {
        a->acc0 = 0.0;
        int32_t foes[SH_MAX_ENEMIES];
        int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
        for (int32_t i = 0; i < fn; i++) {
            sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_SLUGGISH, SH_KIT_AURA_DURATION, 0.0);
        }
    }
    a->acc1 += dt;
    if (a->acc1 + 1e-9 >= 1.0) {
        a->acc1 -= 1.0;
        double hratio = sh_kit_bb(u, "attack@atk_to_hp_recovery_ratio", 0.11);
        if (hratio > 0.0) {
            double v = sh_unit_stats_fast(b, u)->atk * hratio;
            int32_t allies[SH_MAX_ALLIES];
            int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, false, allies, SH_MAX_ALLIES);
            ShKitBuffSpec fb;
            memset(&fb, 0, sizeof(fb));
            fb.hp_regen = v;
            for (int32_t i = 0; i < an; i++) {
                sh_kit_add_timed_buff(b, allies[i], u->slot, "lisa:fox", 1.25, &fb);
            }
        }
    }
}

static void lisa_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_restore_profile(a, b, u);
    for (int32_t i = 0; i < b->ally_count; i++) {
        sh_kit_remove_buff_tag(b, b->ally_slots[i], "lisa:fox");
    }
}

static void lisa_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    ShUnit *u = &b->units[a->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    double dt = (hc && hc->dt > 0.0) ? hc->dt : b->dt;

    /* Normal Decel Binder sluggish on native attack */
    if (u->stat_attacks > a->last_attacks) {
        a->last_attacks = u->stat_attacks;
        int32_t tgt[2];
        int32_t tn = sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL,
                                           (a->skill_num == 2 && sh_kit_skill_active(a->rt, u->slot)) ? 2 : 1,
                                           true, false, tgt);
        for (int32_t i = 0; i < tn; i++) {
            sh_kit_apply_status(b, tgt[i], u->slot, SH_STATUS_SLUGGISH, 0.8, 0.0);
        }
    }

    a->acc2 += dt;
    if (a->acc2 + 1e-9 >= SH_KIT_AURA_INTERVAL) {
        a->acc2 = 0.0;
        int32_t foes[SH_MAX_ENEMIES];
        int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);

        /* T2 画地为牢: sluggish enemies in range get fragile */
        double fragile = sh_kit_talent_bb(u, 1, "damage_scale", 1.20) - 1.0;
        if (fragile > 0.0) {
            double boost = (a->skill_num == 3 && sh_kit_skill_active(a->rt, u->slot))
                           ? sh_kit_bb(u, "scale_delta_to_one", 2.0) : 1.0;
            double v = fragile * boost;
            for (int32_t i = 0; i < fn; i++) {
                if (t5_enemy_has_status(b, &b->units[foes[i]], SH_STATUS_SLUGGISH)) {
                    sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_FRAGILE, SH_KIT_AURA_DURATION, v);
                }
            }
        }

        /* Module: +0.2 SP/s with an enemy in range */
        ShOpKitState *st = sh_kit_state(a->rt, u->slot);
        double msp = sh_kit_module_bb(u, "sp_recovery_per_sec", (st && st->golden) ? 0.2 : 0.0);
        if (msp > 0.0 && fn > 0) {
            ShKitBuffSpec mb;
            memset(&mb, 0, sizeof(mb));
            mb.sp_recovery_flat = msp;
            sh_kit_add_timed_buff(b, u->slot, u->slot, "lisa:module", SH_KIT_AURA_DURATION, &mb);
        }
    }
}

static bool lisa_t1_filter(const ShBattle *b, const ShUnit *src, const ShUnit *target, void *ud) {
    (void)src;
    T5Aux *a = (T5Aux *)ud;
    return a && t5_is_supporter(b, a->rt, target->slot);
}

static bool kit_5_10_lisa(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T5Aux *a = t5_aux_alloc(ctx);
    if (!a) return false;
    a->skill_num = t5_skill_num(ctx, 3, "skchr_lisa_1", "skchr_lisa_2", "skchr_lisa_3");

    if (a->skill_num == 1) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb(u, "atk", 0.6);
        sb.aspd = sh_kit_bb(u, "attack_speed", 30.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 30.0), sh_kit_bb(u, "init_sp", 15.0),
                                    sh_kit_bb(u, "duration", 30.0), &sb, NULL, NULL, NULL, a);
    } else if (a->skill_num == 2) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb(u, "atk", 0.5);
        sb.max_targets = sh_kit_bb(u, "attack@max_target", 2.0) - 1.0;
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                  sh_kit_bb(u, "sp_cost", 50.0), sh_kit_bb(u, "init_sp", 0.0),
                                  0.0, &sb, NULL, NULL, NULL, a);
    } else {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.range_extend = 1.0;
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 50.0), sh_kit_bb(u, "init_sp", 30.0),
                                    sh_kit_bb(u, "duration", 29.0), &sb,
                                    lisa_s3_start, lisa_s3_end, lisa_s3_tick, a);
        t5_set_trig_range(sk, T5_GRID_LISA_S3, 23);
    }

    /* T1 技力光环·辅助: Supporters +0.4 SP/s (strongest wins) */
    sh_kit_register_sp_aura(ctx->rt, u->slot, sh_kit_talent_bb(u, 0, "sp_recovery_per_sec", 0.4),
                            lisa_t1_filter, a);
    t5_hook(ctx, SH_HOOK_TICK, lisa_on_tick, a, 0, false);
    return true;
}

/* =========================================================================
 * 5_11: Saria (塞雷娅, char_202_demkni)
 * ========================================================================= */

static const int32_t T5_GRID_SARIA_S2[42] = {
     2, -1,  2, 0,  2, 1,
     1, -2,  1, -1, 1, 0,  1, 1,  1, 2,
     0, -2,  0, -1, 0, 0,  0, 1,  0, 2,
    -1, -2, -1, -1, -1, 0, -1, 1, -1, 2,
    -2, -1, -2, 0, -2, 1
};

static const int32_t T5_GRID_SARIA_S3[50] = {
     3,  0,
     2, -1,  2, 0,  2, 1,
     1, -2,  1, -1, 1, 0,  1, 1,  1, 2,
     0, -3,  0, -2, 0, -1, 0, 0,  0, 1,  0, 2,  0, 3,
    -1, -2, -1, -1, -1, 0, -1, 1, -1, 2,
    -2, -1, -2, 0, -2, 1,
    -3,  0
};

static void demkni_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    double amt = us->atk * sh_kit_bb(u, "heal_scale", 1.8);
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, SH_KIT_GRID_NINE, 9, false, false, allies, SH_MAX_ALLIES);
    int32_t best = -1;
    double best_r = 2.0;
    for (int32_t i = 0; i < an; i++) {
        int32_t as = allies[i];
        ShUnit *al = &b->units[as];
        if (!sh_kit_unit_up(al) || al->kind == SH_KIND_DEVICE) continue;
        const ShUnitStats *s = sh_unit_stats_fast(b, al);
        if (as != u->slot && (s->flags & (SH_FLAG_NO_HEAL | SH_FLAG_HEAL_FREE))) continue;
        double r = (s->max_hp > 0.0) ? (al->hp / s->max_hp) : 1.0;
        if (r > SH_KIT_HALF_HP + 1e-9) continue;
        if (best < 0 || r < best_r - 1e-9) { best = as; best_r = r; }
    }
    if (best >= 0) {
        sh_kit_heal(b, u->slot, best, amt, false, 0.0, false);
        u->stat_attacks++;
        if (us->interval > u->atk_cd) u->atk_cd = us->interval;
    }
}

static void demkni_heal_injured_in_grid(ShBattle *b, ShUnit *u, const int32_t *grid, int32_t grid_cnt, double amt) {
    if (!b || !u || !(amt > 0.0)) return;
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, grid, grid_cnt, false, false, allies, SH_MAX_ALLIES);
    for (int32_t i = 0; i < an; i++) {
        int32_t as = allies[i];
        ShUnit *al = &b->units[as];
        if (!sh_kit_unit_up(al) || al->kind == SH_KIND_DEVICE) continue;
        const ShUnitStats *s = sh_unit_stats_fast(b, al);
        if (as != u->slot && (s->flags & (SH_FLAG_NO_HEAL | SH_FLAG_HEAL_FREE))) continue;
        if (al->hp < s->max_hp - 1e-6) {
            sh_kit_heal(b, u->slot, as, amt, false, 0.0, false);
        }
    }
}

static void demkni_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    double amt = sh_unit_stats_fast(b, u)->atk * sh_kit_bb(u, "heal_scale", 1.4);
    demkni_heal_injured_in_grid(b, u, T5_GRID_SARIA_S2, 21, amt);
}

static void demkni_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)b; (void)u;
    T5Aux *a = (T5Aux *)ud;
    if (!a) return;
    a->acc0 = SH_KIT_AURA_INTERVAL;
    a->acc1 = 0.0;
}

static void demkni_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    a->acc0 += dt;
    if (a->acc0 + 1e-9 >= SH_KIT_AURA_INTERVAL) {
        a->acc0 = 0.0;
        ShKitBuffSpec cb;
        memset(&cb, 0, sizeof(cb));
        cb.arts_taken_mul = sh_kit_bb(u, "demkni_s_3.damage_scale", 1.55);
        double mm = 1.0 + sh_kit_bb(u, "demkni_s_3.move_speed", -0.60);
        if (mm < 0.0) mm = 0.0;
        cb.move_mul = mm;
        if (mm == 0.0) cb.zero_move_mul = true;
        cb.visible = true;
        int32_t foes[SH_MAX_ENEMIES];
        int32_t fn = sh_kit_enemies_in_range(b, u->slot, T5_GRID_SARIA_S3, 25, true, false, false, foes, SH_MAX_ENEMIES);
        for (int32_t i = 0; i < fn; i++) {
            sh_kit_add_timed_buff(b, foes[i], u->slot, "saria:calcify", SH_KIT_AURA_DURATION, &cb);
        }
    }
    a->acc1 += dt;
    if (a->acc1 + 1e-9 >= 1.0) {
        a->acc1 -= 1.0;
        double amt = sh_unit_stats_fast(b, u)->atk * sh_kit_bb(u, "attack@heal_scale", 0.35);
        if (amt > 0.0) {
            demkni_heal_injured_in_grid(b, u, T5_GRID_SARIA_S3, 25, amt);
        }
    }
}

static void demkni_on_heal(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->source_slot != a->unit_slot || !(hc->amount > 0.0)) return;
    ShUnit *u = &b->units[a->unit_slot];
    double sp = sh_kit_talent_bb(u, 1, "sp", 1.0);
    if (sp > 0.0 && t5_valid(b, hc->target_slot)) {
        sh_kit_grant_sp(a->rt, hc->target_slot, sp, SH_SP_REASON_GRANT);
    }
}

static void demkni_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    ShUnit *u = &b->units[a->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    double dt = (hc && hc->dt > 0.0) ? hc->dt : b->dt;

    /* T1 莱茵充能护服: every 20s +5% ATK / +4% DEF (max 5) */
    a->acc2 += dt;
    if (a->acc2 + 1e-9 >= 1.0) {
        a->acc2 -= 1.0;
        double iv = sh_kit_talent_bb(u, 0, "interval", 20.0);
        if (iv < 1.0) iv = 20.0;
        int32_t max_st = (int32_t)sh_js_round(sh_kit_talent_bb(u, 0, "max_stack_cnt", 5.0));
        if (max_st < 1) max_st = 5;
        int32_t n = (int32_t)floor((b->time - u->deployed_at + 1e-6) / iv);
        if (n > max_st) n = max_st;
        if (n > 0 && sh_kit_buff_stacks(b, u->slot, "saria:suit") != n) {
            ShKitBuffSpec sb;
            memset(&sb, 0, sizeof(sb));
            sb.atk_pct = sh_kit_talent_bb(u, 0, "atk", 0.05);
            sb.def_pct = sh_kit_talent_bb(u, 0, "def", 0.04);
            sb.stacks = n;
            sb.max_stacks = max_st;
            sb.refresh = SH_REFRESH_REPLACE;
            sb.duration = INFINITY;
            sh_kit_add_buff(b, u->slot, u->slot, "saria:suit", &sb);
        }
    }

    /* S1 / S2 auto-cast: skip unhealable allies (noHeal / healFree) so SP is never wasted */
    if (a->skill_num == 1 || a->skill_num == 2) {
        ShSkillRuntime *sk = sh_kit_skill_rt(a->rt, u->slot);
        const ShUnitStats *us = sh_unit_stats_fast(b, u);
        if (sk && sk->charges >= 1 && !sk->active && !sk->pending_attack &&
            !(us->flags & (SH_FLAG_STUN | SH_FLAG_SILENCE)) &&
            (sk->activations == 0 || b->time - sk->last_start_at >= us->interval - 1e-9)) {
            if (a->skill_num == 1 || a->skill_num == 2) {
                const int32_t *grid = (a->skill_num == 1) ? SH_KIT_GRID_NINE : T5_GRID_SARIA_S2;
                int32_t gcnt = (a->skill_num == 1) ? 9 : 21;
                int32_t allies[SH_MAX_ALLIES];
                int32_t an = sh_kit_allies_in_range(b, u->slot, grid, gcnt, false, false, allies, SH_MAX_ALLIES);
                bool found = false;
                for (int32_t i = 0; i < an; i++) {
                    int32_t as = allies[i];
                    ShUnit *al = &b->units[as];
                    if (!sh_kit_unit_up(al) || al->kind == SH_KIND_DEVICE) continue;
                    const ShUnitStats *s = sh_unit_stats_fast(b, al);
                    if (as != u->slot && (s->flags & (SH_FLAG_NO_HEAL | SH_FLAG_HEAL_FREE))) continue;
                    if (a->skill_num == 1) {
                        double r = (s->max_hp > 0.0) ? (al->hp / s->max_hp) : 1.0;
                        if (r <= SH_KIT_HALF_HP + 1e-9) { found = true; break; }
                    } else {
                        if (al->hp < s->max_hp - 1e-6) { found = true; break; }
                    }
                }
                if (found && sh_skill_rt_cast(sk, b, u)) {
                    if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_SKILL_START)) {
                        ShHookCtx sc;
                        sh_hook_ctx_init(&sc);
                        sc.unit_slot = u->slot;
                        sc.source_slot = u->slot;
                        sh_hooks_emit(b->hooks, b, SH_HOOK_SKILL_START, &sc);
                    }
                }
            }
        }
    }
}

static bool kit_5_11_demkni(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T5Aux *a = t5_aux_alloc(ctx);
    if (!a) return false;
    a->skill_num = t5_skill_num(ctx, 2, "skchr_demkni_1", "skchr_demkni_2", "skchr_demkni_3");

    if (a->skill_num == 1) {
        int32_t ch = (int32_t)sh_js_round(sh_kit_bb(u, "ct",
            sh_kit_bb(u, "max_charge_time", sh_kit_bb(u, "max_charges", ctx->golden ? 3.0 : 2.0))));
        ShSkillRuntime *sk = (ch > 1)
            ? sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_NEVER, SH_SP_TIME,
                                         sh_kit_bb(u, "sp_cost", 4.0), sh_kit_bb(u, "init_sp", 0.0),
                                         ch, false, demkni_s1_start, NULL, NULL, a)
            : sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_NEVER, SH_SP_TIME,
                                         sh_kit_bb(u, "sp_cost", 4.0), sh_kit_bb(u, "init_sp", 0.0),
                                         false, demkni_s1_start, NULL, a);
        if (sk) {
            sk->ally_hp_threshold = SH_KIT_HALF_HP;
            t5_set_trig_range(sk, SH_KIT_GRID_NINE, 9);
        }
    } else if (a->skill_num == 3) {
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_TAKE_DAMAGE, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 80.0), sh_kit_bb(u, "init_sp", 50.0),
                                    sh_kit_bb(u, "duration", 30.0), NULL,
                                    demkni_s3_start, NULL, demkni_s3_tick, a);
        if (sk) sk->manual = true;
    } else {
        ShSkillRuntime *sk = sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_NEVER, SH_SP_TIME,
                                                        sh_kit_bb(u, "sp_cost", 7.0), sh_kit_bb(u, "init_sp", 0.0),
                                                        false, demkni_s2_start, NULL, a);
        if (sk) {
            sk->ally_hp_threshold = 1.0;
            t5_set_trig_range(sk, T5_GRID_SARIA_S2, 21);
        }
    }

    t5_hook(ctx, SH_HOOK_HEAL, demkni_on_heal, a, -10, false);
    t5_hook(ctx, SH_HOOK_TICK, demkni_on_tick, a, 0, false);

    /* Module GUA-X (low HP heal * 1.15) & GUA-Y (-15% dmg taken) */
    double hmul = sh_kit_trait_bb(u, "heal_scale", ctx->golden ? 1.15 : 0.0);
    if (hmul > 1.0) {
        ShTraitModSpec tm;
        memset(&tm, 0, sizeof(tm));
        tm.kind = SH_TRAIT_MOD_LOW_HP_HEAL_UP;
        tm.value = hmul;
        tm.secondary = sh_kit_trait_bb(u, "hp_ratio", SH_KIT_HALF_HP);
        tm.flag_a = false;
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }
    double dr = sh_kit_trait_bb(u, "damage_resistance", t5_has_module_suffix(ctx, "003") ? 0.15 : 0.0);
    if (dr > 0.0) {
        ShKitBuffSpec yb;
        memset(&yb, 0, sizeof(yb));
        yb.dmg_taken_mul = 1.0 - dr;
        t5_perm_buff(b, u->slot, "saria:moduleY", &yb);
    }
    return true;
}

/* =========================================================================
 * 5_12: Dusk (夕, char_2015_dusk)
 * ========================================================================= */

static int32_t dusk_summon_freeling(ShBattle *b, T5Aux *a, ShUnit *u, int32_t r, int32_t c) {
    double dur = sh_kit_talent_bb(u, 1, "attack@tokenduration", 25.0);
    /* If one is already standing, move/refresh it */
    if (t5_valid(b, a->marker_slot) && b->units[a->marker_slot].id == a->marker_id &&
        sh_kit_unit_up(&b->units[a->marker_slot])) {
        ShUnit *tk = &b->units[a->marker_slot];
        if (tk->tile_r != r || tk->tile_c != c) {
            if (!t5_tile_free_melee(b, r, c) || !t5_relocate_ally(b, tk, r, c)) return -1;
        }
        a->timer0 = b->time + dur;
        return a->marker_slot;
    }
    if (!t5_tile_free_melee(b, r, c)) return -1;
    ShTokenSpec spec;
    if (!sh_token_spec_from_official_id(&spec, "token_10015_dusk_drgn")) {
        sh_token_spec_init(&spec, SH_TOK_SUMMON_MELEE);
    }
    spec.life_sec = 0.0; /* managed by duskUntil timer0 so refresh works */
    int32_t ts = sh_kit_spawn_token(a->rt, u->slot, "token_10015_dusk_drgn", r, c, (ShDir)u->dir, &spec);
    if (ts >= 0) {
        a->marker_slot = ts;
        a->marker_id = b->units[ts].id;
        a->timer0 = b->time + dur;
    }
    return ts;
}

static void dusk_try_summon_on_target(ShBattle *b, T5Aux *a, ShUnit *u, int32_t target_slot) {
    if (!t5_valid(b, target_slot) || b->units[target_slot].side != SH_SIDE_ENEMY) return;
    if (u->deploy_seq != a->deploy_seq) {
        a->deploy_seq = u->deploy_seq;
        a->flag0 = false;
    }
    bool want_t2 = !a->flag0;
    bool want_s3 = (a->skill_num == 3 && sh_kit_skill_active(a->rt, u->slot));
    if (!want_t2 && !want_s3) return;
    if (want_t2) a->flag0 = true;
    int32_t r = sh_js_round_i32(b->units[target_slot].y);
    int32_t c = sh_js_round_i32(b->units[target_slot].x);
    dusk_summon_freeling(b, a, u, r, c);
}

static void dusk_s1_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    int32_t tgt[1];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, tgt) <= 0) return;
    ShUnit *e = &b->units[tgt[0]];
    double ex = e->x, ey = e->y;
    dusk_try_summon_on_target(b, a, u, tgt[0]);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sh_kit_bb(u, "atk_scale", 1.8));
    o.is_attack = true;
    o.is_skill = true;
    sh_kit_deal_splash(b, u->slot, ex, ey, T5_DUSK_SPLASH_RADIUS, &o, true, false, 0, NULL);
}

static void dusk_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_save_profile(a, b, u);
    t5_save_range(a, b, u);
    t5_set_range(b, u, T5_GRID_3_3, 12);
    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.all_in_range = true;
        b->ally_ranges[u->ally_idx].profile.splash_radius = 0.0;
    }
}

static void dusk_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_restore_profile(a, b, u);
    t5_restore_range(a, b, u);
}

static void dusk_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_save_profile(a, b, u);
    t5_save_range(a, b, u);
    t5_set_range(b, u, T5_GRID_3_15, 18);
    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.splash_radius = T5_DUSK_SPLASH_RADIUS;
    }
}

static void dusk_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_restore_profile(a, b, u);
    t5_restore_range(a, b, u);
}

static void dusk_grant_realm(ShBattle *b, ShUnit *u) {
    int32_t max_st = (int32_t)sh_js_round(sh_kit_talent_bb(u, 0, "max_stack_cnt", 15.0));
    if (max_st < 1) max_st = 15;
    ShKitBuffSpec bs;
    memset(&bs, 0, sizeof(bs));
    bs.atk_pct = sh_kit_talent_bb(u, 0, "atk", 0.02);
    bs.refresh = SH_REFRESH_STACK;
    bs.max_stacks = max_st;
    bs.duration = INFINITY;
    sh_kit_add_buff(b, u->slot, u->slot, "dusk:realm", &bs);
}

static void dusk_on_kill(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc) return;
    ShUnit *u = &b->units[a->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    int32_t ks = hc->source_slot >= 0 ? hc->source_slot : hc->credit_slot;
    bool mine = (ks == u->slot) ||
                (t5_valid(b, ks) && b->units[ks].kind == SH_KIND_TOKEN && b->units[ks].owner_slot == u->slot);
    if (mine) dusk_grant_realm(b, u);
}

static void dusk_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->source_slot != a->unit_slot) return;
    if (a->skill_num == 2 && sh_kit_skill_active(a->rt, a->unit_slot) && hc->dmg_type == SH_DMG_ARTS &&
        t5_valid(b, hc->target_slot) && b->units[hc->target_slot].side == SH_SIDE_ENEMY) {
        ShUnit *u = &b->units[a->unit_slot];
        double cut = sh_kit_bb(u, "hp_ratio", SH_KIT_HALF_HP);
        double mul = sh_kit_bb(u, "damage_scale", 1.3);
        if (t5_hp_ratio(b, &b->units[hc->target_slot]) < cut && mul > 1.0) hc->mul *= mul;
    }
}

static void dusk_on_before_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->source_slot != a->unit_slot) return;
    if (a->skill_num != 3 || !sh_kit_skill_active(a->rt, a->unit_slot)) return;
    if (!t5_valid(b, hc->target_slot) || b->units[hc->target_slot].blocked_by < 0) return;
    int32_t tgt[1];
    if (sh_kit_pick_n_targets(b, a->unit_slot, NULL, 0, SH_SORT_UNBLOCKED_FIRST, 1, true, false, tgt) > 0 &&
        b->units[tgt[0]].blocked_by < 0) {
        hc->target_slot = tgt[0];
    }
}

static void dusk_on_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->source_slot != a->unit_slot) return;
    ShUnit *u = &b->units[a->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    a->last_attacks = u->stat_attacks;
    dusk_try_summon_on_target(b, a, u, hc->target_slot);
}

static void dusk_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->unit_slot != a->unit_slot) return;
    a->deploy_seq = b->units[a->unit_slot].deploy_seq;
    a->flag0 = false;
}

static void dusk_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    ShUnit *u = &b->units[a->unit_slot];

    /* Expire 小自在 after 25s */
    if (t5_valid(b, a->marker_slot) && b->units[a->marker_slot].id == a->marker_id &&
        b->units[a->marker_slot].alive && b->time >= a->timer0 - 1e-9) {
        sh_token_retreat(&a->rt->tokens, b, a->marker_slot, true);
        a->marker_slot = -1;
    }

    if (!sh_kit_unit_up(u)) return;
    if (u->deploy_seq != a->deploy_seq) {
        a->deploy_seq = u->deploy_seq;
        a->flag0 = false; /* T2 点睛 reset */
    }
}

static bool kit_5_12_dusk(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T5Aux *a = t5_aux_alloc(ctx);
    if (!a) return false;
    a->skill_num = t5_skill_num(ctx, 1, "skchr_dusk_1", "skchr_dusk_2", "skchr_dusk_3");

    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.dmg_type = SH_DMG_ARTS;
        if (b->ally_ranges[u->ally_idx].profile.splash_radius <= 0.0) {
            b->ally_ranges[u->ally_idx].profile.splash_radius = 1.1;
        }
    }

    if (a->skill_num == 2) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb(u, "atk", 0.5);
        sb.aspd = sh_kit_bb(u, "attack_speed", 30.0);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 35.0), sh_kit_bb(u, "init_sp", 20.0),
                                    t5_dur(u, 25.0), &sb,
                                    dusk_s2_start, dusk_s2_end, NULL, a);
        t5_set_trig_range(sk, T5_GRID_3_3, 12);
        t5_hook(ctx, SH_HOOK_HIT, dusk_on_hit, a, 0, false);
    } else if (a->skill_num == 3) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb(u, "atk", 0.7);
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", 0.4), t5_base_bat(b, u), false);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 50.0), sh_kit_bb(u, "init_sp", 30.0),
                                    t5_dur(u, 30.0), &sb,
                                    dusk_s3_start, dusk_s3_end, NULL, a);
        t5_set_trig_range(sk, T5_GRID_3_15, 18);
        t5_hook(ctx, SH_HOOK_BEFORE_ATTACK, dusk_on_before_attack, a, 10, false);
    } else {
        int32_t ch = (int32_t)sh_js_round(sh_kit_bb(u, "max_charges", sh_kit_bb(u, "cnt", 2.0)));
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                   sh_kit_bb(u, "sp_cost", 7.0), sh_kit_bb(u, "init_sp", 0.0),
                                   ch > 1 ? ch : 2, true, NULL, NULL, dusk_s1_attack, a);
    }

    t5_hook(ctx, SH_HOOK_DEPLOY, dusk_on_deploy, a, 0, false);
    t5_hook(ctx, SH_HOOK_ATTACK, dusk_on_attack, a, 0, false);
    t5_hook(ctx, SH_HOOK_KILL, dusk_on_kill, a, 0, false);
    t5_hook(ctx, SH_HOOK_SUMMON_KILL, dusk_on_kill, a, 0, false);
    t5_hook(ctx, SH_HOOK_TICK, dusk_on_tick, a, 0, false);

    /* Module SPC-X: exact 10-tile range expand (adds [0, 3] only) */
    if (ctx->golden || t5_has_module_suffix(ctx, "002")) {
        ShTraitModSpec tm;
        memset(&tm, 0, sizeof(tm));
        tm.kind = SH_TRAIT_MOD_RANGE_EXPAND;
        tm.custom_range_rc = T5_GRID_3_1;
        tm.custom_range_count = 10;
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }
    return true;
}

/* =========================================================================
 * 5_13: Specter the Unchained (归溟幽灵鲨, char_1023_ghost2)
 * ========================================================================= */

static void ghost2_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, SH_KIT_GRID_NINE, 9, true, true, allies, SH_MAX_ALLIES);
    int32_t best = -1;
    double best_r = 2.0;
    for (int32_t i = 0; i < an; i++) {
        ShUnit *al = &b->units[allies[i]];
        if (!(al->hp > 0.0)) continue;
        double r = t5_hp_ratio(b, al);
        if (best < 0 || r < best_r - 1e-9 || (fabs(r - best_r) <= 1e-9 && al->id < b->units[best].id)) {
            best = allies[i];
            best_r = r;
        }
    }
    if (best < 0) return;
    ShUnit *t = &b->units[best];
    double mine = t5_hp_ratio(b, u);
    double theirs = t5_hp_ratio(b, t);
    double umhp = sh_unit_stats_fast(b, u)->max_hp;
    double tmhp = sh_unit_stats_fast(b, t)->max_hp;
    u->hp = umhp * theirs;
    if (u->hp < 1.0) u->hp = 1.0;
    if (u->hp > umhp) u->hp = umhp;
    t->hp = tmhp * mine;
    if (t->hp < 1.0) t->hp = 1.0;
    if (t->hp > tmhp) t->hp = tmhp;
}

static void ghost2_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    if (reason == SH_SK_END_DEATH || reason == SH_SK_END_SUBSTITUTE || !sh_kit_unit_up(u) || a->doll.in_doll) return;
    sh_doll_on_fatal(&a->doll, b, u);
}

static void ghost2_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_save_profile(a, b, u);
    if (u->ally_idx >= 0 && b->ally_ranges) {
        int32_t bc = (int32_t)sh_unit_stats_fast(b, u)->block_cnt;
        b->ally_ranges[u->ally_idx].profile.max_targets = bc > 1 ? bc : 1;
    }
}

static void ghost2_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_restore_profile(a, b, u);
}

static void ghost2_on_fatal(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->prevented) return;
    int32_t us = hc->unit_slot >= 0 ? hc->unit_slot : hc->target_slot;
    if (us != a->unit_slot) return;
    ShUnit *u = &b->units[a->unit_slot];
    if (a->skill_num == 2 && sh_kit_skill_active(a->rt, u->slot)) {
        hc->prevented = true;
        u->hp = 1.0;
        return;
    }
    if (!a->doll.in_doll) {
        if (sh_doll_on_fatal(&a->doll, b, u)) {
            hc->prevented = true;
        }
    }
}

static void ghost2_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->source_slot != a->unit_slot || a->in_guard) return;
    if (hc->dmg_type != SH_DMG_PHYS) return;
    if (a->skill_num != 3 || !sh_kit_skill_active(a->rt, a->unit_slot)) return;
    if (!t5_valid(b, hc->target_slot) || b->units[hc->target_slot].side != SH_SIDE_ENEMY) return;
    ShUnit *u = &b->units[a->unit_slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (t5_hp_ratio(b, e) >= t5_hp_ratio(b, u) - 1e-9) {
        double ex = sh_kit_bb(u, "attack@atk_scale_ex", 1.0);
        if (ex > 0.0 && e->alive) {
            a->in_guard = true;
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, ex);
            o.is_skill = true;
            sh_kit_deal_damage(b, u->slot, e->slot, &o);
            a->in_guard = false;
        }
    } else if (u->alive) {
        double hpr = sh_kit_bb(u, "attack@hp_ratio", 0.05);
        if (hpr > 0.0) sh_deal_hp_lose(b, u->slot, u->slot, sh_unit_stats_fast(b, u)->max_hp * hpr);
    }
}

static void ghost2_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    ShUnit *u = &b->units[a->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    double dt = (hc && hc->dt > 0.0) ? hc->dt : b->dt;

    /* S2 undying floor */
    if (a->skill_num == 2 && sh_kit_skill_active(a->rt, u->slot) && u->hp < 1.0) {
        u->hp = 1.0;
    }

    sh_doll_tick(&a->doll, b, u, dt);

    /* T1 拥抱自我 & Modules while in doll form */
    bool fighting_doll = a->doll.in_doll && !a->doll.switching;
    a->acc0 += dt;
    if (a->acc0 + 1e-9 >= SH_KIT_AURA_INTERVAL) {
        a->acc0 = 0.0;
        if (fighting_doll) {
            double slow = sh_kit_talent_bb(u, 0, "move_speed", -0.40);
            double mm = 1.0 + slow;
            if (mm < 0.0) mm = 0.0;
            ShKitBuffSpec sb;
            memset(&sb, 0, sizeof(sb));
            sb.move_mul = mm;
            if (mm == 0.0) sb.zero_move_mul = true;
            int32_t foes[SH_MAX_ENEMIES];
            int32_t fn = sh_kit_enemies_in_range(b, u->slot, SH_KIT_GRID_NINE, 9, false, true, false, foes, SH_MAX_ENEMIES);
            for (int32_t i = 0; i < fn; i++) {
                sh_kit_add_timed_buff(b, foes[i], u->slot, "ghost2:embrace", SH_KIT_AURA_DURATION, &sb);
            }
        }
        if (a->doll.in_doll) {
            ShOpKitState *st = sh_kit_state(a->rt, u->slot);
            double matk = sh_kit_trait_bb(u, "atk", (st && st->golden) ? 0.15 : 0.0);
            if (matk > 0.0) {
                ShKitBuffSpec mb;
                memset(&mb, 0, sizeof(mb));
                mb.atk_pct = matk;
                sh_kit_add_timed_buff(b, u->slot, u->slot, "ghost2:module", SH_KIT_AURA_DURATION, &mb);
            }
            double mhp = sh_kit_trait_bb(u, "max_hp", 0.0);
            if (mhp > 0.0) {
                ShKitBuffSpec yb;
                memset(&yb, 0, sizeof(yb));
                yb.hp_pct = mhp;
                sh_kit_add_timed_buff(b, u->slot, u->slot, "ghost2:moduleY", SH_KIT_AURA_DURATION, &yb);
            }
        }
    }

    if (fighting_doll) {
        a->acc1 += dt;
        if (a->acc1 + 1e-9 >= 1.0) {
            a->acc1 -= 1.0;
            double sc = sh_kit_talent_bb(u, 0, "atk_scale", 0.40);
            if (sc > 0.0) {
                ShKitDmgOpts o;
                sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
                o.is_talent = true;
                sh_kit_deal_in_range(b, u->slot, SH_KIT_GRID_NINE, 9, &o, false, true, 0, NULL);
            }
        }
    } else {
        a->acc1 = 0.0;
    }
}

static bool kit_5_13_ghost2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T5Aux *a = t5_aux_alloc(ctx);
    if (!a) return false;
    a->skill_num = t5_skill_num(ctx, 2, "skchr_ghost2_1", "skchr_ghost2_2", "skchr_ghost2_3");

    sh_doll_init(&a->doll, SH_DOLL_SWAP_DEFAULT, 1.0, true);

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    if (a->skill_num == 1) {
        sb.atk_pct = sh_kit_bb(u, "atk", 0.6);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 30.0), sh_kit_bb(u, "init_sp", 15.0),
                                    sh_kit_bb(u, "duration", 20.0), &sb, ghost2_s1_start, NULL, NULL, a);
    } else if (a->skill_num == 3) {
        sb.atk_pct = sh_kit_bb(u, "atk", 1.8);
        sb.hp_pct = sh_kit_bb(u, "max_hp", 1.5);
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", 1.0), t5_base_bat(b, u), false);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 40.0), sh_kit_bb(u, "init_sp", 25.0),
                                    sh_kit_bb(u, "duration", 20.0), &sb, ghost2_s3_start, ghost2_s3_end, NULL, a);
        t5_hook(ctx, SH_HOOK_DAMAGED, ghost2_on_damaged, a, 0, false);
    } else {
        sb.atk_pct = sh_kit_bb(u, "atk", 0.6);
        sb.aspd = sh_kit_bb(u, "attack_speed", 40.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 35.0), sh_kit_bb(u, "init_sp", 20.0),
                                    sh_kit_bb(u, "duration", 17.0), &sb, NULL, ghost2_s2_end, NULL, a);
    }

    /* T2 阿戈尔的深邃: Abyssal Hunters permanent max HP +20% */
    double abyss_hp = sh_kit_talent_bb(u, 1, "max_hp", 0.20);
    if (abyss_hp > 0.0) {
        ShKitBuffSpec ab;
        memset(&ab, 0, sizeof(ab));
        ab.hp_pct = abyss_hp;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t as = b->ally_slots[i];
            if (b->units[as].kind == SH_KIND_OP && b->units[as].player_idx == u->player_idx &&
                t5_is_abyssal(ctx->rt, as)) {
                t5_perm_buff(b, as, "ghost2:abyss", &ab);
            }
        }
    }

    t5_hook(ctx, SH_HOOK_FATAL, ghost2_on_fatal, a, 10, false);
    t5_hook(ctx, SH_HOOK_TICK, ghost2_on_tick, a, 0, false);
    return true;
}

/* =========================================================================
 * 5_14: SilverAsh Alter (凛御银灰, char_1045_svash2)
 * ========================================================================= */

static T5WaitMod *svash2_wait_mod(T5Aux *a, const ShBattle *b, int32_t slot, bool create) {
    if (!a || !t5_valid(b, slot)) return NULL;
    int32_t id = b->units[slot].id;
    int32_t free_idx = -1;
    for (int32_t i = 0; i < T5_MAX_WAIT_MODS; i++) {
        if (a->wait_mods[i].active && a->wait_mods[i].slot == slot && a->wait_mods[i].id == id) {
            return &a->wait_mods[i];
        }
        if (free_idx < 0 && !a->wait_mods[i].active) free_idx = i;
    }
    if (!create || free_idx < 0) return NULL;
    T5WaitMod *wm = &a->wait_mods[free_idx];
    memset(wm, 0, sizeof(*wm));
    wm->active = true;
    wm->slot = slot;
    wm->id = id;
    return wm;
}

static void svash2_cut_cost(T5Aux *a, ShBattle *b, int32_t slot, double v) {
    if (!(v > 0.0) || !t5_valid(b, slot)) return;
    ShUnit *al = &b->units[slot];
    if (al->ally_idx < 0 || !b->ally_ranges) return;
    T5WaitMod *wm = svash2_wait_mod(a, b, slot, true);
    if (!wm) return;
    if (!wm->has_orig_cost) {
        wm->has_orig_cost = true;
        wm->orig_cost = b->ally_ranges[al->ally_idx].base.cost;
    }
    double nc = b->ally_ranges[al->ally_idx].base.cost - v;
    if (nc < 0.0) nc = 0.0;
    b->ally_ranges[al->ally_idx].base.cost = nc;
}

static int32_t svash2_pick_waiting(T5Aux *a, const ShBattle *b, const ShUnit *u,
                                   int32_t *out_left, int32_t *out_left_n) {
    double eye = a->timer0;
    int32_t right[SH_MAX_ALLIES], rn = 0;
    int32_t left[SH_MAX_ALLIES], ln = 0;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t as = b->ally_slots[i];
        if (as == u->slot) continue;
        const ShUnit *al = &b->units[as];
        if (al->kind != SH_KIND_OP || al->player_idx != u->player_idx || al->alive || al->removed) continue;
        const ShUnitBase *ub = sh_unit_base_ro(b, al);
        double cost = ub ? ub->cost : 15.0;
        if (cost >= eye) right[rn++] = as;
        else left[ln++] = as;
    }
    /* Sort right asc cost, left desc cost */
    for (int32_t i = 1; i < rn; i++) {
        int32_t k = right[i];
        double ck = sh_unit_base_ro(b, &b->units[k])->cost;
        int32_t j = i - 1;
        while (j >= 0 && (sh_unit_base_ro(b, &b->units[right[j]])->cost > ck)) {
            right[j + 1] = right[j]; j--;
        }
        right[j + 1] = k;
    }
    for (int32_t i = 1; i < ln; i++) {
        int32_t k = left[i];
        double ck = sh_unit_base_ro(b, &b->units[k])->cost;
        int32_t j = i - 1;
        while (j >= 0 && (sh_unit_base_ro(b, &b->units[left[j]])->cost < ck)) {
            left[j + 1] = left[j]; j--;
        }
        left[j + 1] = k;
    }
    if (out_left && out_left_n) {
        for (int32_t i = 0; i < ln; i++) out_left[i] = left[i];
        *out_left_n = ln;
    }
    for (int32_t i = 0; i < rn; i++) {
        if (t5_is_dps_class(b, a->rt, right[i])) return right[i];
    }
    if (rn > 0) return right[0];
    if (ln > 0) return left[0];
    return -1;
}

static void svash2_slash(ShBattle *b, ShUnit *caster, ShUnit *owner, double atk) {
    int32_t max_t = (int32_t)sh_js_round(sh_kit_bb(owner, "max_target", 6.0));
    if (max_t < 1) max_t = 6;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, caster->slot, T5_GRID_3_7, 16, true, false, true, foes, SH_MAX_ENEMIES);
    sh_kit_sort_targets(b, caster->slot, foes, fn, SH_SORT_NEAREST_GOAL);
    if (fn > max_t) fn = max_t;
    double scale = sh_kit_bb(owner, "atk_scale", 2.6);
    double cold_dur = sh_kit_bb(owner, "cold", 4.0);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 1.0);
    o.flat_amount = atk * scale;
    o.is_skill = true;
    for (int32_t i = 0; i < fn; i++) {
        sh_kit_deal_damage(b, caster->slot, foes[i], &o);
        if (b->units[foes[i]].alive && cold_dur > 0.0) {
            sh_kit_apply_status(b, foes[i], caster->slot, SH_STATUS_COLD, cold_dur, 0.0);
            sh_kit_apply_status(b, foes[i], caster->slot, SH_STATUS_REVEAL, cold_dur, 0.0);
        }
    }
}

static void svash2_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    sh_kit_add_dp(b, u->slot, sh_kit_bb(u, "cost", 12.0));
    int32_t pick = svash2_pick_waiting(a, b, u, NULL, NULL);
    if (pick >= 0) {
        svash2_cut_cost(a, b, pick, sh_kit_bb(u, "svash2_s_1[deck].cost", 4.0));
        T5WaitMod *wm = svash2_wait_mod(a, b, pick, true);
        if (wm) wm->pending_shield = sh_unit_stats_fast(b, u)->max_hp * sh_kit_bb(u, "svash2_s_1[deck].shield", 0.5);
    }
}

static void svash2_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    svash2_slash(b, u, u, sh_unit_stats_fast(b, u)->atk);
    int32_t left[SH_MAX_ALLIES], ln = 0;
    int32_t pick = svash2_pick_waiting(a, b, u, left, &ln);
    if (pick >= 0) svash2_cut_cost(a, b, pick, sh_kit_bb(u, "cost", 11.0));
    int32_t max_st = (int32_t)sh_js_round(sh_kit_bb(u, "max_stack_cnt", 2.0));
    if (max_st < 1) max_st = 2;
    for (int32_t i = 0; i < ln; i++) {
        T5WaitMod *wm = svash2_wait_mod(a, b, left[i], true);
        if (wm && wm->pending_casts < max_st) wm->pending_casts++;
    }
}

static void svash2_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_save_range(a, b, u);
    t5_set_range(b, u, T5_GRID_3_1, 10);
    t5_save_profile(a, b, u);
    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.can_hit_fly = true;
        b->ally_ranges[u->ally_idx].profile.ground_only = false;
        b->ally_ranges[u->ally_idx].profile.dmg_mul = sh_kit_bb(u, "bird_atk_scale", 1.5);
    }
    sh_kit_add_dp(b, u->slot, sh_kit_bb(u, "svash2_s_3[start_cost].cost", 6.0));
    a->acc0 = 0.0;
    a->acc1 = SH_KIT_AURA_INTERVAL;
    if (!a->flag0) {
        a->flag0 = true;
        /* Swap base costs of most and least expensive waiting ops */
        int32_t hi = -1, lo = -1;
        double hi_c = -1.0, lo_c = 1e9;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t as = b->ally_slots[i];
            if (as == u->slot) continue;
            ShUnit *al = &b->units[as];
            if (al->kind != SH_KIND_OP || al->player_idx != u->player_idx || al->alive || al->removed) continue;
            if (al->ally_idx < 0 || !b->ally_ranges) continue;
            double c = b->ally_ranges[al->ally_idx].base.cost;
            if (hi < 0 || c > hi_c + 1e-9 || (fabs(c - hi_c) <= 1e-9 && t5_is_dps_class(b, a->rt, as))) {
                hi = as; hi_c = c;
            }
            if (lo < 0 || c < lo_c - 1e-9) { lo = as; lo_c = c; }
        }
        if (hi >= 0 && lo >= 0 && hi != lo && fabs(hi_c - lo_c) > 1e-9) {
            b->ally_ranges[b->units[hi].ally_idx].base.cost = lo_c;
            b->ally_ranges[b->units[lo].ally_idx].base.cost = hi_c;
        }
    }
}

static void svash2_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    double iv = sh_kit_bb(u, "svash2_s_3[cost].interval", 2.0);
    if (iv < 0.1) iv = 0.1;
    a->acc0 += dt;
    int32_t g = 0;
    while (a->acc0 + 1e-9 >= iv && g++ < 8) {
        a->acc0 -= iv;
        sh_kit_add_dp(b, u->slot, sh_kit_bb(u, "svash2_s_3[cost].cost", 1.0));
    }
    a->acc1 += dt;
    if (a->acc1 + 1e-9 >= SH_KIT_AURA_INTERVAL) {
        a->acc1 = 0.0;
        int32_t foes[SH_MAX_ENEMIES];
        int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, true, foes, SH_MAX_ENEMIES);
        for (int32_t i = 0; i < fn; i++) {
            sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_REVEAL, SH_KIT_AURA_DURATION, 0.0);
        }
    }
    /* S3 line attack & fragile on native attack */
    if (u->stat_attacks > a->last_attacks) {
        a->last_attacks = u->stat_attacks;
        int32_t tgt[1];
        if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, tgt) > 0) {
            ShUnit *main_e = &b->units[tgt[0]];
            int32_t l0 = 0, fwd0 = 0;
            sh_to_local(sh_js_round_i32(main_e->y) - u->tile_r, sh_js_round_i32(main_e->x) - u->tile_c,
                        (ShDir)u->dir, &l0, &fwd0);
            double frag = sh_kit_bb(u, "damage_scale", 1.25) - 1.0;
            double fdur = sh_kit_bb(u, "weak[limit]", 2.0);
            if (frag > 0.0 && main_e->alive) sh_kit_apply_status(b, main_e->slot, u->slot, SH_STATUS_FRAGILE, fdur, frag);

            int32_t foes[SH_MAX_ENEMIES];
            int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sh_kit_bb(u, "bird_atk_scale", 1.5));
            o.is_skill = true;
            for (int32_t i = 0; i < fn; i++) {
                if (foes[i] == main_e->slot) continue;
                int32_t le = 0, fwde = 0;
                sh_to_local(sh_js_round_i32(b->units[foes[i]].y) - u->tile_r,
                            sh_js_round_i32(b->units[foes[i]].x) - u->tile_c, (ShDir)u->dir, &le, &fwde);
                if (le == l0) {
                    sh_kit_deal_damage(b, u->slot, foes[i], &o);
                    if (frag > 0.0 && b->units[foes[i]].alive) {
                        sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_FRAGILE, fdur, frag);
                    }
                }
            }
        }
    }
}

static void svash2_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_restore_range(a, b, u);
    t5_restore_profile(a, b, u);
}

static void svash2_gift_t1(ShBattle *b, T5Aux *a, ShUnit *owner, ShUnit *al) {
    double sp = sh_kit_talent_bb(owner, 0, "sp", 4.0);
    double atk = sh_kit_talent_bb(owner, 0, "atk", 0.0);
    if (sp > 0.0) sh_kit_grant_sp(a->rt, al->slot, sp, SH_SP_REASON_GRANT);
    if (atk > 0.0) {
        ShKitBuffSpec bs;
        memset(&bs, 0, sizeof(bs));
        bs.atk_pct = atk;
        bs.duration = INFINITY;
        sh_kit_add_buff(b, al->slot, owner->slot, "svash2:open", &bs);
    }
}

static bool svash2_is_left(const T5Aux *a, const ShBattle *b, const ShUnit *owner, const ShUnit *al) {
    if (!al || al->kind != SH_KIND_OP || al->player_idx != owner->player_idx) return false;
    if (al->slot == owner->slot) return true;
    const ShUnitBase *ub = sh_unit_base_ro(b, al);
    double cost = ub ? ub->cost : 15.0;
    return cost < a->timer0;
}

static void svash2_on_deploy(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || !t5_valid(b, hc->unit_slot)) return;
    ShUnit *owner = &b->units[a->unit_slot];
    ShUnit *al = &b->units[hc->unit_slot];
    if (al->kind != SH_KIND_OP || al->player_idx != owner->player_idx) return;

    if (!hc->initial && svash2_is_left(a, b, owner, al) && (al->slot == owner->slot || sh_kit_unit_up(owner))) {
        svash2_gift_t1(b, a, owner, al);
    }
    T5WaitMod *wm = svash2_wait_mod(a, b, al->slot, false);
    if (wm) {
        if (wm->has_orig_cost && al->ally_idx >= 0 && b->ally_ranges) {
            b->ally_ranges[al->ally_idx].base.cost = wm->orig_cost;
            wm->has_orig_cost = false;
        }
        if (!hc->initial && wm->pending_shield > 0.0) {
            sh_kit_add_shield(b, al->slot, owner->slot, "svash2:barrier", wm->pending_shield, INFINITY, 0u);
            wm->pending_shield = 0.0;
        }
        if (!hc->initial && wm->pending_casts > 0) {
            int32_t casts = wm->pending_casts;
            wm->pending_casts = 0;
            for (int32_t i = 0; i < casts; i++) {
                svash2_slash(b, al, owner, sh_unit_stats_fast(b, al)->atk);
            }
        }
    }
}

static void svash2_on_death(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || !t5_valid(b, hc->unit_slot)) return;
    ShUnit *owner = &b->units[a->unit_slot];
    ShUnit *al = &b->units[hc->unit_slot];
    double mul = sh_kit_talent_bb(owner, 0, "respawn_time", 0.8);
    if (!svash2_is_left(a, b, owner, al) || al->removed) return;
    if (!(al->slot == owner->slot || sh_kit_unit_up(owner))) return;
    if (isfinite(al->respawn_at) && mul > 0.0 && mul < 1.0) {
        al->respawn_at = al->death_at + (al->respawn_at - al->death_at) * mul;
    }
}

static void svash2_on_before_status(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc) return;
    if (hc->status == SH_STATUS_FREEZE && t5_valid(b, hc->target_slot) &&
        b->units[hc->target_slot].side == SH_SIDE_ALLY &&
        sh_kit_has_buff(b, hc->target_slot, "svash2:snow")) {
        hc->cancel = true;
    }
}

static bool svash2_t2_mods(const ShBattle *b, const ShUnit *src, const ShUnit *target,
                           ShKitBuffSpec *out, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!a || target->kind != SH_KIND_OP || !t5_is_kjerag(a->rt, target->slot)) return false;
    double after = sh_kit_talent_bb(src, 1, "interval", 15.0);
    double m = (b->time - src->deployed_at >= after - 1e-9) ? 2.0 : 1.0;
    out->def_flat = sh_kit_talent_bb(src, 1, "def", 60.0) * m;
    out->hp_regen_ratio = sh_kit_talent_bb(src, 1, "hp_recovery_per_sec_by_max_hp_ratio", 0.015) * m;
    return true;
}

static void svash2_apply_initial_t1(ShBattle *b, T5Aux *a) {
    if (!t5_aux_valid(a, b) || a->flag1) return;
    ShUnit *u = &b->units[a->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    a->flag1 = true;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t as = b->ally_slots[i];
        if (sh_kit_unit_up(&b->units[as]) && svash2_is_left(a, b, u, &b->units[as])) {
            svash2_gift_t1(b, a, u, &b->units[as]);
        }
    }
}

static void svash2_on_battle_start(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    T5Aux *a = (T5Aux *)ud;
    svash2_apply_initial_t1(b, a);
}

static bool kit_5_14_svash2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T5Aux *a = t5_aux_alloc(ctx);
    if (!a) return false;
    a->skill_num = t5_skill_num(ctx, 2, "skchr_svash2_1", "skchr_svash2_2", "skchr_svash2_3");
    a->timer0 = (a->skill_num == 1) ? 16.0 : ((a->skill_num == 3) ? 19.0 : 14.0); /* eyeCost */

    if (a->skill_num == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
                                   sh_kit_bb(u, "sp_cost", 20.0), sh_kit_bb(u, "init_sp", 10.0),
                                   false, svash2_s1_start, NULL, a);
    } else if (a->skill_num == 3) {
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 45.0), sh_kit_bb(u, "init_sp", 25.0),
                                    t5_dur(u, 48.0), NULL,
                                    svash2_s3_start, svash2_s3_end, svash2_s3_tick, a);
        t5_set_trig_range(sk, T5_GRID_3_1, 10);
    } else {
        int32_t ch = (int32_t)sh_js_round(sh_kit_bb(u, "max_charges", 2.0));
        ShSkillRuntime *sk = sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_CUSTOM_RANGE, SH_SP_TIME,
                                   sh_kit_bb(u, "sp_cost", 12.0), sh_kit_bb(u, "init_sp", 6.0),
                                   ch > 1 ? ch : 2, false, svash2_s2_start, NULL, NULL, a);
        if (sk) sk->manual = true;
        t5_set_trig_range(sk, T5_GRID_3_7, 16);
    }

    /* T1 initial grant to ops left of eye and self (defer to battleStart if battle has not started) */
    if (b->started && sh_kit_unit_up(u)) {
        svash2_apply_initial_t1(b, a);
    }
    t5_hook(ctx, SH_HOOK_BATTLE_START, svash2_on_battle_start, a, -20, false);

    /* Module CSR-X: cheapest other op gets -value base cost */
    double first_cut = fabs(sh_kit_module_bb(u, "value", t5_has_module_suffix(ctx, "002") ? 4.0 : 0.0));
    if (first_cut > 0.0) {
        int32_t cheap = -1;
        double cheap_c = 1e9;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t as = b->ally_slots[i];
            if (as == u->slot) continue;
            const ShUnit *al = &b->units[as];
            if (al->kind != SH_KIND_OP || al->player_idx != u->player_idx || al->removed) continue;
            const ShUnitBase *ub = sh_unit_base_ro(b, al);
            double c = ub ? ub->cost : 15.0;
            if (cheap < 0 || c < cheap_c - 1e-9 || (fabs(c - cheap_c) <= 1e-9 && al->id < b->units[cheap].id)) {
                cheap = as; cheap_c = c;
            }
        }
        if (cheap >= 0) svash2_cut_cost(a, b, cheap, first_cut);
    }

    /* T2 雪境先驱 aura */
    ShKitAuraCfg acfg;
    memset(&acfg, 0, sizeof(acfg));
    acfg.key = "svash2:snow";
    acfg.target_side = SH_SIDE_ALLY;
    acfg.area = SH_AURA_AREA_GLOBAL;
    acfg.include_self = true;
    acfg.ops_only = true;
    acfg.mods_fn = svash2_t2_mods;
    acfg.user_ctx = a;
    sh_kit_register_aura(ctx->rt, u->slot, &acfg);

    t5_hook(ctx, SH_HOOK_DEPLOY, svash2_on_deploy, a, 0, false);
    t5_hook(ctx, SH_HOOK_DEATH, svash2_on_death, a, 0, false);
    t5_hook(ctx, SH_HOOK_BEFORE_STATUS, svash2_on_before_status, a, 0, false);
    return true;
}

/* =========================================================================
 * 5_15: Thorns the Lodestar (引星棘刺, char_1039_thorn2)
 * ========================================================================= */

static double thorn2_extend(const ShBattle *b, const ShUnit *u) {
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, true, true, allies, SH_MAX_ALLIES);
    if (an <= 0) return 0.0;
    double ext = sh_kit_talent_bb(u, 0, "projectile_extend", 3.0);
    double mx = sh_kit_talent_bb(u, 0, "projectile_extend_max", 3.0);
    return ext < mx ? ext : mx;
}

static double thorn2_ramp(double base, double per, double mx, int32_t steps) {
    double v = base + per * (double)steps;
    return (mx < base) ? (v < mx ? mx : v) : (v > mx ? mx : v);
}

static T5AlchemyZone *thorn2_alloc_zone(T5Aux *a) {
    for (int32_t i = 0; i < T5_MAX_ZONES; i++) {
        if (!a->zones[i].active) {
            memset(&a->zones[i], 0, sizeof(T5AlchemyZone));
            a->zones[i].active = true;
            a->zones[i].anchor_slot = -1;
            a->zones[i].seq = (uint32_t)(++a->count0);
            return &a->zones[i];
        }
    }
    return NULL;
}

static void thorn2_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, false, allies, SH_MAX_ALLIES);
    int32_t best = -1;
    double best_r = 2.0;
    for (int32_t i = 0; i < an; i++) {
        ShUnit *al = &b->units[allies[i]];
        if (!(al->hp > 0.0)) continue;
        double r = t5_hp_ratio(b, al);
        if (best < 0 || r < best_r - 1e-9 ||
            (fabs(r - best_r) <= 1e-9 && (al->deploy_seq > b->units[best].deploy_seq ||
             (al->deploy_seq == b->units[best].deploy_seq && al->id < b->units[best].id)))) {
            best = allies[i];
            best_r = r;
        }
    }
    if (best < 0) return;
    T5AlchemyZone *z = thorn2_alloc_zone(a);
    if (!z) return;
    z->kind = 1;
    z->r = b->units[best].tile_r;
    z->c = b->units[best].tile_c;
    z->x = b->units[best].x;
    z->y = b->units[best].y;
    z->dur = sh_kit_bb(u, "projectile_delay_time", 6.0) + thorn2_extend(b, u);
}

static void thorn2_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
    sh_kit_sort_targets(b, u->slot, foes, fn, SH_SORT_NEAREST_GOAL);
    double tx = u->x, ty = u->y;
    bool found = false;
    for (int32_t i = 0; i < fn; i++) {
        if (!sh_unit_is_flying_fast(b, &b->units[foes[i]])) {
            tx = b->units[foes[i]].x; ty = b->units[foes[i]].y; found = true; break;
        }
    }
    if (!found && fn > 0) {
        tx = b->units[foes[0]].x; ty = b->units[foes[0]].y; found = true;
    }
    if (!found && u->ally_idx >= 0 && b->ally_ranges) {
        const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
        int32_t best_d = -1;
        for (int32_t i = 0; i < ar->range_key_count; i++) {
            int32_t k = ar->range_keys[i];
            int32_t r = k / SH_COLS, c = k % SH_COLS;
            int32_t lat = 0, d = 0;
            sh_to_local(r - u->tile_r, c - u->tile_c, (ShDir)u->dir, &lat, &d);
            if (lat == 0 && d > best_d) { best_d = d; tx = (double)c; ty = (double)r; found = true; }
        }
    }
    if (!found) return;
    T5AlchemyZone *z = thorn2_alloc_zone(a);
    if (!z) return;
    double speed = sh_kit_bb(u, "projectile_move_speed", 0.25);
    double dx = tx - u->x, dy = ty - u->y;
    double len = sh_hypot_fast(dx, dy);
    if (!(len > 1e-9)) len = 1.0;
    z->kind = 0;
    z->x = tx;
    z->y = ty;
    z->vx = (dx / len) * speed;
    z->vy = (dy / len) * speed;
    z->dur = sh_kit_bb(u, "projectile_delay_time", sh_kit_bb(u, "remaining_time", 15.0)) + thorn2_extend(b, u);
}

static void thorn2_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    int32_t ops[SH_MAX_ALLIES], on = 0;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t as = b->ally_slots[i];
        ShUnit *al = &b->units[as];
        if (sh_kit_unit_up(al) && al->kind == SH_KIND_OP && al->player_idx == u->player_idx && al->hp > 0.0) {
            ops[on++] = as;
        }
    }
    /* Sort by lowest block_cnt -> nearest -> lowest id */
    for (int32_t i = 1; i < on; i++) {
        int32_t k = ops[i];
        int32_t bk = sh_unit_stats_fast(b, &b->units[k])->block_cnt;
        double dk = sh_hypot_fast(b->units[k].x - u->x, b->units[k].y - u->y);
        int32_t j = i - 1;
        while (j >= 0) {
            int32_t bj = sh_unit_stats_fast(b, &b->units[ops[j]])->block_cnt;
            double dj = sh_hypot_fast(b->units[ops[j]].x - u->x, b->units[ops[j]].y - u->y);
            bool better = (bk < bj) || (bk == bj && (dk < dj - 1e-9 || (fabs(dk - dj) <= 1e-9 && b->units[k].id < b->units[ops[j]].id)));
            if (!better) break;
            ops[j + 1] = ops[j]; j--;
        }
        ops[j + 1] = k;
    }
    int32_t max_tok = (int32_t)sh_js_round(sh_kit_bb(u, "max_target_token", 3.0));
    if (max_tok < 1) max_tok = 3;
    if (on > max_tok) on = max_tok;
    double dur = sh_kit_bb(u, "projectile_delay_time", 19.0) + thorn2_extend(b, u);
    double iv = sh_kit_bb(u, "interval", 1.0);
    if (iv < 0.1) iv = 0.1;
    for (int32_t i = 0; i < on; i++) {
        T5AlchemyZone *z = thorn2_alloc_zone(a);
        if (!z) break;
        z->kind = 2;
        z->anchor_slot = ops[i];
        z->anchor_id = b->units[ops[i]].id;
        z->x = b->units[ops[i]].x;
        z->y = b->units[ops[i]].y;
        z->acc = iv - SH_KIT_AURA_INTERVAL;
        z->dur = dur;
    }
}

static void thorn2_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    ShUnit *u = &b->units[a->unit_slot];
    double dt = (hc && hc->dt > 0.0) ? hc->dt : b->dt;

    a->acc0 += dt;
    if (a->acc0 + 1e-9 < SH_KIT_AURA_INTERVAL) return;
    a->acc0 -= SH_KIT_AURA_INTERVAL;

    /* T2 视界: global ASPD aura (doubled on straight roads >= 6 tiles) */
    if (sh_kit_unit_up(u)) {
        int32_t cnt = (int32_t)sh_js_round(sh_kit_talent_bb(u, 1, "cnt", 6.0));
        double al_v = sh_kit_talent_bb(u, 1, "attack_speed_ally", 5.0);
        double al_x = sh_kit_talent_bb(u, 1, "attack_speed_ally_extra", 5.0);
        double foe_v = sh_kit_talent_bb(u, 1, "attack_speed_enemy", -5.0);
        double foe_x = sh_kit_talent_bb(u, 1, "attack_speed_enemy_extra", -5.0);
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t as = b->ally_slots[i];
            ShUnit *al = &b->units[as];
            if (!sh_kit_unit_up(al) || al->kind == SH_KIND_DEVICE || al->player_idx != u->player_idx) continue;
            double v = al_v + (t5_straight_run(b, al->tile_r, al->tile_c) >= cnt ? al_x : 0.0);
            if (fabs(v) > 1e-9) {
                ShKitBuffSpec vb;
                memset(&vb, 0, sizeof(vb));
                vb.aspd = v;
                sh_kit_add_timed_buff(b, as, u->slot, "thorn2:vision", SH_KIT_AURA_DURATION, &vb);
            }
        }
        for (int32_t i = 0; i < b->enemy_count; i++) {
            int32_t es = b->enemy_slots[i];
            ShUnit *e = &b->units[es];
            if (!e->alive || e->hidden) continue;
            double v = foe_v + (t5_straight_run(b, sh_js_round_i32(e->y), sh_js_round_i32(e->x)) >= cnt ? foe_x : 0.0);
            if (fabs(v) > 1e-9) {
                ShKitBuffSpec vb;
                memset(&vb, 0, sizeof(vb));
                vb.aspd = v;
                sh_kit_add_timed_buff(b, es, u->slot, "thorn2:vision", SH_KIT_AURA_DURATION, &vb);
            }
        }
    }

    /* Alchemy zones keep running even if Thorns2 leaves */
    int32_t active_zones = 0;
    double r0 = sh_kit_bb(u, "projectile_range", 1.1);
    double grow = sh_kit_bb(u, "value", 0.05);
    double heal_mul = sh_kit_bb(u, "heal_scale", 0.5);
    if (heal_mul < 0.0) heal_mul = 0.0;
    double s3_iv = sh_kit_bb(u, "interval", 1.0);
    if (s3_iv < 0.1) s3_iv = 0.1;
    int32_t s3_max_st = (int32_t)sh_js_round(sh_kit_bb(u, "max_stack_cnt", 15.0));

    int32_t sea_best_steps[SH_MAX_UNITS];
    bool has_sea = false;
    bool zone_burn[T5_MAX_ZONES];
    double zone_burn_sc[T5_MAX_ZONES];
    memset(zone_burn, 0, sizeof(zone_burn));

    for (int32_t i = 0; i < T5_MAX_ZONES; i++) {
        T5AlchemyZone *z = &a->zones[i];
        if (!z->active) continue;
        z->t += SH_KIT_AURA_INTERVAL;
        z->acc += SH_KIT_AURA_INTERVAL;

        if (z->kind == 1) { /* S1 guard */
            char kdef[48], kreg[48];
            snprintf(kdef, sizeof(kdef), "thorn2:b:%d:%u", u->id, z->seq);
            snprintf(kreg, sizeof(kreg), "thorn2:g:%d:%u", u->id, z->seq);
            double def_v = sh_kit_bb(u, "def", 60.0);
            bool reg_tick = (z->acc + 1e-9 >= 1.0);
            if (reg_tick) z->acc -= 1.0;
            double regen = sh_unit_stats_fast(b, u)->atk * sh_kit_bb(u, "hp_recovery_per_sec_ratio", 0.15);
            for (int32_t j = 0; j < b->ally_count; j++) {
                int32_t as = b->ally_slots[j];
                ShUnit *al = &b->units[as];
                if (!sh_kit_unit_up(al) || al->kind == SH_KIND_DEVICE || al->player_idx != u->player_idx) continue;
                if (abs(al->tile_r - z->r) <= 1 && abs(al->tile_c - z->c) <= 1) {
                    if (def_v > 0.0) {
                        ShKitBuffSpec db;
                        memset(&db, 0, sizeof(db));
                        db.def_flat = def_v;
                        sh_kit_add_timed_buff(b, as, u->slot, kdef, SH_KIT_AURA_DURATION, &db);
                    }
                    if (reg_tick && regen > 0.0) {
                        ShKitBuffSpec rb;
                        memset(&rb, 0, sizeof(rb));
                        rb.hp_regen = regen;
                        sh_kit_add_timed_buff(b, as, u->slot, kreg, 1.0 + 2.0 * b->dt, &rb);
                    }
                }
            }
        } else if (z->kind == 2) { /* S3 sea */
            if (!has_sea) {
                for (int32_t m = 0; m < b->unit_count; m++) sea_best_steps[m] = -1;
                has_sea = true;
            }
            if (t5_valid(b, z->anchor_slot) && b->units[z->anchor_slot].id == z->anchor_id &&
                sh_kit_unit_up(&b->units[z->anchor_slot])) {
                z->x = b->units[z->anchor_slot].x;
                z->y = b->units[z->anchor_slot].y;
            }
            int32_t steps = (int32_t)floor((z->t - SH_KIT_AURA_INTERVAL + 1e-9) / s3_iv);
            if (steps < 0) steps = 0;
            if (steps > s3_max_st) steps = s3_max_st;
            int32_t foes[SH_MAX_ENEMIES];
            int32_t fn = sh_kit_enemies_in_radius(b, u->slot, z->x, z->y, SH_KIT_RING1_RADIUS,
                                                  true, false, false, foes, SH_MAX_ENEMIES);
            for (int32_t j = 0; j < fn; j++) {
                if (steps > sea_best_steps[foes[j]]) sea_best_steps[foes[j]] = steps;
            }
            if (z->acc + 1e-9 >= s3_iv) {
                z->acc -= s3_iv;
                zone_burn[i] = true;
                zone_burn_sc[i] = thorn2_ramp(sh_kit_bb(u, "atk_scale", 0.4),
                                              sh_kit_bb(u, "atk_scale_per_interval", 0.04),
                                              sh_kit_bb(u, "max_atk_scale", 1.0), steps);
            }
        } else { /* S2 drifting alchemy unit */
            z->x += z->vx * SH_KIT_AURA_INTERVAL;
            z->y += z->vy * SH_KIT_AURA_INTERVAL;
            if (z->x < (double)b->cfg.rect.c0) z->x = (double)b->cfg.rect.c0;
            if (z->x > (double)b->cfg.rect.c1) z->x = (double)b->cfg.rect.c1;
            if (z->y < (double)b->cfg.rect.r0) z->y = (double)b->cfg.rect.r0;
            if (z->y > (double)b->cfg.rect.r1) z->y = (double)b->cfg.rect.r1;
            double r = r0 + grow * z->t;
            int32_t foes[SH_MAX_ENEMIES];
            int32_t fn = sh_kit_enemies_in_radius(b, u->slot, z->x, z->y, r, false, true, false, foes, SH_MAX_ENEMIES);
            ShKitBuffSpec rot;
            memset(&rot, 0, sizeof(rot));
            rot.healing_taken_mul = heal_mul;
            for (int32_t j = 0; j < fn; j++) {
                sh_kit_add_timed_buff(b, foes[j], u->slot, "thorn2:rot", SH_KIT_AURA_DURATION, &rot);
            }
            if (z->acc + 1e-9 >= 1.0) {
                z->acc -= 1.0;
                double sc = sh_kit_bb(u, "atk_scale", 1.4);
                ShKitDmgOpts o;
                sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, sc);
                o.is_skill = true;
                for (int32_t j = 0; j < fn; j++) sh_kit_deal_damage(b, u->slot, foes[j], &o);
                double regen = sh_unit_stats_fast(b, u)->atk * sh_kit_bb(u, "hp_recovery_per_sec_ratio_chr", 0.15);
                if (regen > 0.0) {
                    char kreg[48];
                    snprintf(kreg, sizeof(kreg), "thorn2:r:%d:%u", u->id, z->seq);
                    int32_t allies[SH_MAX_ALLIES];
                    int32_t an = sh_kit_allies_in_radius(b, u->slot, z->x, z->y, r, false, false, allies, SH_MAX_ALLIES);
                    ShKitBuffSpec rb;
                    memset(&rb, 0, sizeof(rb));
                    rb.hp_regen = regen;
                    for (int32_t j = 0; j < an; j++) {
                        sh_kit_add_timed_buff(b, allies[j], u->slot, kreg, 1.0 + 2.0 * b->dt, &rb);
                    }
                }
            }
        }

        if (z->t >= z->dur - 1e-9) z->active = false;
        else active_zones++;
    }

    /* Apply strongest S3 sea debuffs (non-stacking) before dealing S3 burn damage */
    if (has_sea) {
        for (int32_t j = 0; j < b->enemy_count; j++) {
            int32_t es = b->enemy_slots[j];
            int32_t st = sea_best_steps[es];
            if (st < 0 || !b->units[es].alive) continue;
            ShKitBuffSpec sb;
            memset(&sb, 0, sizeof(sb));
            sb.atk_pct = thorn2_ramp(sh_kit_bb(u, "atk", -0.15), sh_kit_bb(u, "atk_per_interval", -0.01), sh_kit_bb(u, "max_atk", -0.30), st);
            sb.def_pct = thorn2_ramp(sh_kit_bb(u, "def", -0.15), sh_kit_bb(u, "def_per_interval", -0.01), sh_kit_bb(u, "max_def", -0.30), st);
            sb.res_mul = 1.0 + thorn2_ramp(sh_kit_bb(u, "magic_resistance", -0.15), sh_kit_bb(u, "magic_resistance_per_interval", -0.01), sh_kit_bb(u, "max_magic_resistance", -0.30), st);
            sb.visible = true;
            sh_kit_add_timed_buff(b, es, u->slot, "thorn2:sea", SH_KIT_AURA_DURATION, &sb);
        }
        for (int32_t i = 0; i < T5_MAX_ZONES; i++) {
            if (!zone_burn[i]) continue;
            T5AlchemyZone *z = &a->zones[i];
            int32_t foes[SH_MAX_ENEMIES];
            int32_t fn = sh_kit_enemies_in_radius(b, u->slot, z->x, z->y, SH_KIT_RING1_RADIUS,
                                                  true, false, false, foes, SH_MAX_ENEMIES);
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, zone_burn_sc[i]);
            o.is_skill = true;
            for (int32_t j = 0; j < fn; j++) {
                if (b->units[foes[j]].alive) sh_kit_deal_damage(b, u->slot, foes[j], &o);
            }
        }
    }

    /* Module: +0.1 SP/s while an alchemy unit is out */
    ShOpKitState *st = sh_kit_state(a->rt, u->slot);
    double msp = sh_kit_talent_bb(u, 2, "sp_recovery_per_sec",
                                  sh_kit_module_bb(u, "sp_recovery_per_sec", (st && st->golden) ? 0.1 : 0.0));
    if (msp > 0.0 && sh_kit_unit_up(u) && active_zones > 0) {
        ShKitBuffSpec mb;
        memset(&mb, 0, sizeof(mb));
        mb.sp_recovery_flat = msp;
        sh_kit_add_timed_buff(b, u->slot, u->slot, "thorn2:module", SH_KIT_AURA_DURATION, &mb);
    }
}

static bool kit_5_15_thorn2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T5Aux *a = t5_aux_alloc(ctx);
    if (!a) return false;
    a->skill_num = t5_skill_num(ctx, 2, "skchr_thorn2_1", "skchr_thorn2_2", "skchr_thorn2_3");

    if (a->skill_num == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
                                   sh_kit_bb(u, "sp_cost", 7.0), sh_kit_bb(u, "init_sp", 0.0),
                                   false, thorn2_s1_start, NULL, a);
    } else if (a->skill_num == 3) {
        /* Passive expanded 19-tile range */
        t5_set_range(b, u, T5_GRID_THORN2_S3, 19);
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                   sh_kit_bb(u, "sp_cost", 30.0), sh_kit_bb(u, "init_sp", 15.0),
                                   false, thorn2_s3_start, NULL, a);
    } else {
        int32_t ch = (int32_t)sh_js_round(sh_kit_bb(u, "max_charge_time", sh_kit_bb(u, "max_charges", ctx->golden ? 2.0 : 1.0)));
        if (ch > 1) {
            sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                       sh_kit_bb(u, "sp_cost", 15.0), sh_kit_bb(u, "init_sp", 8.0),
                                       ch, false, thorn2_s2_start, NULL, NULL, a);
        } else {
            sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                       sh_kit_bb(u, "sp_cost", 15.0), sh_kit_bb(u, "init_sp", 8.0),
                                       false, thorn2_s2_start, NULL, a);
        }
    }

    /* T1 心相: permanent ATK +10% */
    ShKitBuffSpec t1b;
    memset(&t1b, 0, sizeof(t1b));
    t1b.atk_pct = sh_kit_talent_bb(u, 0, "atk", 0.10);
    t5_perm_buff(b, u->slot, "thorn2:mind", &t1b);

    t5_hook(ctx, SH_HOOK_TICK, thorn2_on_tick, a, 0, false);
    return true;
}

/* =========================================================================
 * 5_16: Ptilopsis (白面鸮, char_128_plosis)
 * ========================================================================= */

static void plosis_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_save_range(a, b, u);
    t5_set_range(b, u, T5_GRID_PLOSIS_S2, 15);
}

static void plosis_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_restore_range(a, b, u);
}

static bool kit_5_16_plosis(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T5Aux *a = t5_aux_alloc(ctx);
    if (!a) return false;
    a->skill_num = t5_skill_num(ctx, 2, "skcom_heal_up[3]", "skchr_plosis_2", NULL);

    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.is_heal = true;
        b->ally_ranges[u->ally_idx].profile.max_targets = 3;
    }

    if (a->skill_num == 1) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb(u, "atk", 0.80);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 35.0), sh_kit_bb(u, "init_sp", 15.0),
                                    sh_kit_bb(u, "duration", 30.0), &sb, NULL, NULL, NULL, a);
        if (sk) sk->manual = true;
    } else {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", -1.8), t5_base_bat(b, u), false);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 80.0), sh_kit_bb(u, "init_sp", 50.0),
                                    sh_kit_bb(u, "duration", 36.0), &sb,
                                    plosis_s2_start, plosis_s2_end, NULL, a);
        t5_set_trig_range(sk, T5_GRID_PLOSIS_S2, 15);
        if (sk) sk->manual = true;
    }

    /* T1 技力光环: all allies +0.3 SP/s (strongest wins) */
    sh_kit_register_sp_aura(ctx->rt, u->slot, sh_kit_talent_bb(u, 0, "sp_recovery_per_sec", 0.30), NULL, NULL);

    /* Module RIN-X: exact 13-tile range expand (adds [0, 3] only) */
    if (ctx->golden || t5_has_module_suffix(ctx, "002")) {
        ShTraitModSpec tm;
        memset(&tm, 0, sizeof(tm));
        tm.kind = SH_TRAIT_MOD_RANGE_EXPAND;
        tm.custom_range_rc = T5_GRID_PLOSIS_RINX;
        tm.custom_range_count = 13;
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }
    return true;
}

/* =========================================================================
 * 5_17: Mountain (山, char_264_f12yin)
 * ========================================================================= */

static void f12yin_s1_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    int32_t max_t = (int32_t)sh_js_round(sh_kit_bb(u, "max_target", 2.0));
    if (max_t < 1) max_t = 2;
    int32_t tgts[8];
    int32_t tn = sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, max_t, false, true, tgts);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sh_kit_bb(u, "atk_scale", 1.9));
    o.is_attack = true;
    o.is_skill = true;
    for (int32_t i = 0; i < tn; i++) sh_kit_deal_damage(b, u->slot, tgts[i], &o);
}

static void f12yin_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_save_range(a, b, u);
    t5_save_profile(a, b, u);
    t5_set_range(b, u, T5_GRID_SELF, 1);
    if (u->ally_idx >= 0 && b->ally_ranges) {
        int32_t bc = (int32_t)sh_unit_stats_fast(b, u)->block_cnt;
        b->ally_ranges[u->ally_idx].profile.max_targets = bc > 1 ? bc : 1;
    }
}

static void f12yin_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_restore_range(a, b, u);
    t5_restore_profile(a, b, u);
}

static void f12yin_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_save_range(a, b, u);
    t5_set_range(b, u, T5_GRID_X_5, 5);
    t5_save_profile(a, b, u);
    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.multi_hit = 2;
    }
}

static void f12yin_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_restore_range(a, b, u);
    t5_restore_profile(a, b, u);
}

static void f12yin_before_attack(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || (hc->source_slot != a->unit_slot && hc->unit_slot != a->unit_slot)) return;
    ShUnit *u = &b->units[a->unit_slot];
    if (a->skill_num == 2 && sh_kit_skill_active(a->rt, u->slot) && u->ally_idx >= 0 && b->ally_ranges) {
        int32_t bc = (int32_t)sh_unit_stats_fast(b, u)->block_cnt;
        b->ally_ranges[u->ally_idx].profile.max_targets = bc > 1 ? bc : 1;
    }
    double prob = (a->skill_num == 3 && sh_kit_skill_active(a->rt, u->slot))
                  ? sh_kit_bb(u, "talent@prob", sh_kit_talent_bb(u, 0, "prob", 0.35))
                  : sh_kit_talent_bb(u, 0, "prob", 0.20);
    a->flag0 = (prob > 0.0 && sh_rng_chance(&b->rng, prob));
    a->track_count = 0;
}

static void f12yin_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->source_slot != a->unit_slot) return;
    if (hc->dmg_type == SH_DMG_ELEMENTAL) return;
    if (a->flag0) {
        double sc = sh_kit_talent_bb(&b->units[a->unit_slot], 0, "atk_scale", 1.6);
        if (sc > 1.0) hc->amount *= sc;
    }
}

static void f12yin_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->source_slot != a->unit_slot) return;
    if (hc->dmg_type == SH_DMG_ELEMENTAL) return;
    if (!t5_valid(b, hc->target_slot) || b->units[hc->target_slot].side != SH_SIDE_ENEMY) return;
    ShUnit *u = &b->units[a->unit_slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (!e->alive) return;
    if (a->flag0) {
        double atk_deb = sh_kit_talent_bb(u, 0, "atk", -0.15);
        double dur = sh_kit_talent_bb(u, 0, "duration", 3.0);
        if (atk_deb < 0.0) {
            ShKitBuffSpec wb;
            memset(&wb, 0, sizeof(wb));
            wb.atk_pct = atk_deb;
            wb.visible = true;
            sh_kit_add_timed_buff(b, e->slot, u->slot, "f12yin:punch", dur, &wb);
        }
    }
    if (a->skill_num == 3 && sh_kit_skill_active(a->rt, u->slot)) {
        /* Push once per target per attack (not on both hits of multi_hit=2) */
        bool seen = false;
        for (int32_t i = 0; i < a->track_count; i++) {
            if (a->track_slots[i] == e->slot && a->track_ids[i] == e->id) { seen = true; break; }
        }
        if (!seen) {
            t5_track_add(a, e->slot, e->id);
            int32_t force = (int32_t)sh_js_round(sh_kit_bb(u, "attack@force", 1.0));
            sh_kit_push_from(b, u->slot, e->slot, u->x, u->y, force, false, false);
        }
    }
}

static bool kit_5_17_f12yin(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T5Aux *a = t5_aux_alloc(ctx);
    if (!a) return false;
    a->skill_num = t5_skill_num(ctx, 2, "skchr_f12yin_1", "skchr_f12yin_2", "skchr_f12yin_3");

    if (a->skill_num == 1) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                   sh_kit_bb(u, "sp_cost", 4.0), sh_kit_bb(u, "init_sp", 0.0),
                                   true, NULL, f12yin_s1_attack, a);
    } else if (a->skill_num == 3) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb(u, "atk", 0.8);
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", 0.7), t5_base_bat(b, u), false);
        sb.max_targets = sh_kit_bb(u, "attack@max_target", 3.0) - 1.0;
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 30.0), sh_kit_bb(u, "init_sp", 15.0),
                                    t5_dur(u, 30.0), &sb, f12yin_s3_start, f12yin_s3_end, NULL, a);
        t5_set_trig_range(sk, T5_GRID_X_5, 5);
    } else {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb(u, "atk", 0.35);
        sb.def_pct = sh_kit_bb(u, "def", -0.30);
        sb.block_cnt = sh_kit_bb(u, "block_cnt", 1.0);
        sb.hp_regen_ratio = sh_kit_bb(u, "hp_recovery_per_sec_by_max_hp_ratio", 0.04);
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                  sh_kit_bb(u, "sp_cost", 5.0), sh_kit_bb(u, "init_sp", 0.0),
                                  0.0, &sb, f12yin_s2_start, f12yin_s2_end, NULL, a);
    }

    /* T2 强壮肉体: permanent DEF +10%, 15% phys dodge */
    ShKitBuffSpec t2b;
    memset(&t2b, 0, sizeof(t2b));
    t2b.def_pct = sh_kit_talent_bb(u, 1, "def", 0.10);
    t2b.dodge_phys = sh_kit_talent_bb(u, 1, "prob", 0.15);
    t5_perm_buff(b, u->slot, "f12yin:body", &t2b);

    /* Module FGT-X (+15% phys dodge) / FGT-Y (+10 ASPD above 50% HP) */
    double mdodge = sh_kit_trait_bb(u, "prob", t5_has_module_suffix(ctx, "002") ? 0.15 : 0.0);
    if (mdodge > 0.0) {
        ShKitBuffSpec mx;
        memset(&mx, 0, sizeof(mx));
        mx.dodge_phys = mdodge;
        t5_perm_buff(b, u->slot, "f12yin:moduleX", &mx);
    }
    double maspd = sh_kit_trait_bb(u, "attack_speed", ctx->golden ? 10.0 : 0.0);
    if (maspd > 0.0) {
        ShTraitModSpec tm;
        memset(&tm, 0, sizeof(tm));
        tm.kind = SH_TRAIT_MOD_HIGH_HP_ASPD;
        tm.value = maspd;
        tm.secondary = SH_KIT_HALF_HP;
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }

    t5_hook(ctx, SH_HOOK_BEFORE_ATTACK, f12yin_before_attack, a, 0, false);
    t5_hook(ctx, SH_HOOK_HIT, f12yin_on_hit, a, 0, false);
    t5_hook(ctx, SH_HOOK_DAMAGED, f12yin_on_damaged, a, 0, false);
    return true;
}

/* =========================================================================
 * 5_18: Gavial the Invincible (百炼嘉维尔, char_1026_gvial2)
 * ========================================================================= */

static void gvial2_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_save_range(a, b, u);
    t5_set_range(b, u, T5_GRID_2_5, 7);
}

static void gvial2_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_restore_range(a, b, u);
}

static void gvial2_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk; (void)b; (void)u;
    T5Aux *a = (T5Aux *)ud;
    if (!a) return;
    a->acc1 = 0.0; /* gvialDebt */
    a->flag0 = false;
}

static void gvial2_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)b;
    T5Aux *a = (T5Aux *)ud;
    if (!a) return;
    double debt = a->acc1;
    a->acc1 = 0.0;
    a->flag0 = false;
    if (reason == SH_SK_END_DEATH || !u->alive || !(debt > 0.0)) return;
    double fin = sh_kit_bb(u, "final_duration", 20.0);
    if (fin < 0.1) fin = 20.0;
    double iv = sh_kit_bb(u, "interval", 0.1);
    if (iv < SH_TICK) iv = SH_TICK;
    /* Store up to 10 independent bleeds in flares[] (x=per_tick_loss, y=interval, until=left_dur) */
    int32_t idx = -1;
    for (int32_t i = 0; i < T5_MAX_FLARES; i++) {
        if (!a->flares[i].active) { idx = i; break; }
    }
    if (idx < 0) idx = 0;
    a->flares[idx].active = true;
    a->flares[idx].x = debt * iv / fin;
    a->flares[idx].y = iv;
    a->flares[idx].until = fin + 1e-6;
    a->acc2 = 0.0;
}

static void gvial2_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc) return;
    ShUnit *u = &b->units[a->unit_slot];
    if (hc->source_slot == a->unit_slot && t5_valid(b, hc->target_slot) &&
        b->units[hc->target_slot].side == SH_SIDE_ENEMY) {
        if (b->units[hc->target_slot].blocked_by == a->unit_slot) {
            double mul = sh_kit_trait_bb(u, "atk_scale", 1.0);
            if (mul > 1.0) hc->amount *= mul;
        }
    }
    if (hc->target_slot == a->unit_slot && u->alive) {
        /* Module CEN-Y: -20% physical damage taken above 50% HP */
        double yr = sh_kit_trait_bb(u, "hp_ratio", 0.0);
        double yd = sh_kit_trait_bb(u, "damage_resistance", 0.0);
        if (yr > 0.0 && yd > 0.0 && hc->dmg_type == SH_DMG_PHYS && t5_hp_ratio(b, u) > yr) {
            hc->mul *= (1.0 - yd);
        }
        /* S3: take (1 - dr) now, defer dr into 20s HP loss */
        if (a->skill_num == 3 && sh_kit_skill_active(a->rt, a->unit_slot)) {
            double dr = sh_kit_bb(u, "damage_resistance", 0.5);
            if (dr < 0.0) dr = 0.0;
            if (dr > 0.99) dr = 0.99;
            hc->mul *= (1.0 - dr);
            a->flag0 = true;
        }
    }
}

static void gvial2_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc) return;
    ShUnit *u = &b->units[a->unit_slot];
    /* S3 debt accumulation */
    if (hc->target_slot == a->unit_slot && a->flag0) {
        a->flag0 = false;
        if (hc->amount > 0.0) {
            double dr = sh_kit_bb(u, "damage_resistance", 0.5);
            if (dr < 0.0) dr = 0.0;
            if (dr > 0.99) dr = 0.99;
            a->acc1 += (hc->amount * dr) / (1.0 - dr);
        }
    }
    /* S1 lifesteal */
    if (hc->source_slot == a->unit_slot && a->skill_num == 1 &&
        sh_kit_skill_active(a->rt, a->unit_slot) && hc->amount > 0.0 && u->alive) {
        double hs = sh_kit_bb(u, "heal_scale", 0.30);
        if (hs > 0.0) sh_kit_heal(b, u->slot, u->slot, hc->amount * hs, false, 0.0, true);
    }
    /* S2 pull unblocked enemies on hit */
    if (hc->source_slot == a->unit_slot && hc->dmg_type != SH_DMG_ELEMENTAL && a->skill_num == 2 &&
        sh_kit_skill_active(a->rt, a->unit_slot) &&
        t5_valid(b, hc->target_slot) && b->units[hc->target_slot].side == SH_SIDE_ENEMY) {
        ShUnit *e = &b->units[hc->target_slot];
        if (e->alive && e->blocked_by < 0) {
            int32_t force = (int32_t)sh_js_round(sh_kit_bb(u, "attack@force", 1.0));
            sh_kit_pull_to_front(b, a->unit_slot, e->slot, force);
        }
    }
}

static void gvial2_on_heal(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->target_slot != a->unit_slot) return;
    ShUnit *u = &b->units[a->unit_slot];
    double thr = sh_kit_talent_bb(u, 1, "hp_ratio", 0.5);
    double sc = (t5_hp_ratio(b, u) < thr) ? sh_kit_talent_bb(u, 1, "heal_scale_2", 1.4)
                                          : sh_kit_talent_bb(u, 1, "heal_scale_1", 1.2);
    if (sc > 0.0) hc->amount *= sc;
}

static void gvial2_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    ShUnit *u = &b->units[a->unit_slot];
    if (!sh_kit_unit_up(u)) {
        for (int32_t i = 0; i < T5_MAX_FLARES; i++) a->flares[i].active = false;
        a->acc1 = 0.0;
        a->flag0 = false;
        return;
    }
    double dt = (hc && hc->dt > 0.0) ? hc->dt : b->dt;

    /* S3 deferred HP-loss bleed ticks */
    double bleed_due = 0.0;
    bool any_bleed = false;
    for (int32_t i = 0; i < T5_MAX_FLARES; i++) {
        if (!a->flares[i].active) continue;
        any_bleed = true;
        a->flares[i].until -= dt;
        if (a->flares[i].until <= 0.0) a->flares[i].active = false;
    }
    if (any_bleed) {
        double iv = sh_kit_bb(u, "interval", 0.1);
        if (iv < SH_TICK) iv = SH_TICK;
        a->acc2 += dt;
        while (a->acc2 + 1e-9 >= iv && u->alive) {
            a->acc2 -= iv;
            bleed_due = 0.0;
            for (int32_t i = 0; i < T5_MAX_FLARES; i++) {
                if (a->flares[i].active) bleed_due += a->flares[i].x;
            }
            if (bleed_due > 0.0) sh_deal_hp_lose(b, -1, u->slot, bleed_due);
        }
    }

    /* Track native attacks (S2 pull already fires per hit in gvial2_on_damaged) */
    if (u->stat_attacks > a->last_attacks) {
        a->last_attacks = u->stat_attacks;
    }

    /* T1 战地巨斧: ATK/DEF +10%, +4% per extra blocked enemy */
    a->acc0 += dt;
    if (a->acc0 + 1e-9 >= 0.1) {
        a->acc0 = 0.0;
        int32_t extra = u->blocking_count > 1 ? (u->blocking_count - 1) : 0;
        if (a->count0 != extra || !sh_kit_has_buff(b, u->slot, "gvial2:axe")) {
            a->count0 = extra;
            ShKitBuffSpec ab;
            memset(&ab, 0, sizeof(ab));
            ab.atk_pct = sh_kit_talent_bb(u, 0, "atk", 0.10) + sh_kit_talent_bb(u, 0, "atk_add", 0.04) * (double)extra;
            ab.def_pct = sh_kit_talent_bb(u, 0, "def", 0.10) + sh_kit_talent_bb(u, 0, "def_add", 0.04) * (double)extra;
            ab.duration = INFINITY;
            sh_kit_add_buff(b, u->slot, u->slot, "gvial2:axe", &ab);
        }
    }
}

static bool kit_5_18_gvial2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T5Aux *a = t5_aux_alloc(ctx);
    if (!a) return false;
    a->skill_num = t5_skill_num(ctx, 2, "skchr_gvial2_1", "skchr_gvial2_2", "skchr_gvial2_3");
    a->count0 = -1;

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    sb.atk_pct = sh_kit_bb(u, "atk", 0.8);
    sb.def_pct = sh_kit_bb(u, "def", 0.0);
    sb.aspd = sh_kit_bb(u, "attack_speed", 0.0);
    sb.block_cnt = sh_kit_bb(u, "block_cnt", 0.0);
    if (a->skill_num == 1) {
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 30.0), sh_kit_bb(u, "init_sp", 15.0),
                                    sh_kit_bb(u, "duration", 25.0), &sb, NULL, NULL, NULL, a);
    } else if (a->skill_num == 2) {
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 40.0), sh_kit_bb(u, "init_sp", 25.0),
                                    sh_kit_bb(u, "duration", 36.0), &sb,
                                    gvial2_s2_start, gvial2_s2_end, NULL, a);
        t5_set_trig_range(sk, T5_GRID_2_5, 7);
    } else {
        if (sb.block_cnt == 0.0) sb.block_cnt = 2.0;
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 40.0), sh_kit_bb(u, "init_sp", 25.0),
                                    sh_kit_bb(u, "duration", 20.0), &sb,
                                    gvial2_s3_start, gvial2_s3_end, NULL, a);
    }

    t5_hook(ctx, SH_HOOK_HIT, gvial2_on_hit, a, -5, false);
    t5_hook(ctx, SH_HOOK_DAMAGED, gvial2_on_damaged, a, 0, false);
    t5_hook(ctx, SH_HOOK_HEAL, gvial2_on_heal, a, 0, false);
    t5_hook(ctx, SH_HOOK_TICK, gvial2_on_tick, a, 0, false);
    return true;
}

/* =========================================================================
 * 5_19: Mlynar (玛恩纳, char_4064_mlynar)
 * ========================================================================= */

static void mlynar_apply_s3_trait_up(ShBattle *b, T5Aux *a, ShUnit *u) {
    double up = sh_kit_bb(u, "trait_up", 2.0);
    double per_kill = sh_kit_bb(u, "per_kill_reduce", -0.10);
    double total_bonus = a->lib_ramp * up + per_kill * (double)a->count0;
    if (total_bonus < 0.0) total_bonus = 0.0;
    double extra = a->flag0 ? (total_bonus - a->lib_ramp) : 0.0;
    if (fabs(extra) > 1e-9) {
        ShKitBuffSpec bs;
        memset(&bs, 0, sizeof(bs));
        bs.atk_pct = extra;
        bs.duration = INFINITY;
        sh_kit_add_buff(b, u->slot, u->slot, "mlynar:traitUp", &bs);
    } else {
        sh_kit_remove_buff_tag(b, u->slot, "mlynar:traitUp");
    }
}

static void mlynar_apply_block(ShBattle *b, ShUnit *u, bool active) {
    if (active) {
        sh_kit_remove_buff_tag(b, u->slot, "trait:libratorBlock");
    } else {
        ShKitBuffSpec bb;
        memset(&bb, 0, sizeof(bb));
        bb.block_cnt = -99.0;
        bb.duration = INFINITY;
        sh_kit_add_buff(b, u->slot, u->slot, "trait:libratorBlock", &bb);
        t5_release_blocked(b, u);
    }
}

static void mlynar_skill_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    mlynar_apply_block(b, u, true);
    t5_save_profile(a, b, u);
    if (a->skill_num == 2) {
        t5_save_range(a, b, u);
        t5_set_range(b, u, T5_GRID_2_3, 7);
    } else if (a->skill_num == 3) {
        t5_save_range(a, b, u);
        t5_set_range(b, u, T5_GRID_3_18, 14);
    }
    a->lib_keep = false;
    a->count0 = 0; /* kills during S3 */
    if (u->ally_idx >= 0 && b->ally_ranges) {
        ShAttackProfile *p = &b->ally_ranges[u->ally_idx].profile;
        p->dmg_mul = sh_kit_bb(u, "attack@atk_scale", (a->skill_num == 3) ? 1.5 : 1.3);
        if (a->skill_num == 2) {
            p->multi_hit = 2;
        } else if (a->skill_num == 3) {
            p->can_hit_fly = true;
            p->ground_only = false;
            int32_t mt = (int32_t)sh_js_round(sh_kit_bb(u, "attack@max_target", 5.0));
            p->max_targets = mt > 0 ? mt : 5;
        }
    }
    if (a->skill_num == 3) {
        a->flag0 = true;
        mlynar_apply_s3_trait_up(b, a, u);
    }
}

static void mlynar_skill_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    if (a->skill_num == 2 || a->skill_num == 3) t5_restore_range(a, b, u);
    t5_restore_profile(a, b, u);
    a->flag0 = false;
    sh_kit_remove_buff_tag(b, u->slot, "mlynar:traitUp");
    if (a->skill_num == 2 && a->lib_keep && reason != SH_SK_END_DEATH) {
        /* S2 keeps librator ramp if a kill occurred */
    } else {
        a->lib_ramp = 0.0;
        sh_kit_remove_buff_tag(b, u->slot, "trait:libratorRamp");
    }
    mlynar_apply_block(b, u, false);
}

static void mlynar_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->source_slot != a->unit_slot) return;
    ShUnit *u = &b->units[a->unit_slot];
    /* T1 游侠: x1.10 ATK (x1.15 with >= 3 enemies around) */
    int32_t cnt_need = (int32_t)sh_js_round(sh_kit_talent_bb(u, 0, "cnt", 3.0));
    double sc = (a->count1 >= cnt_need) ? sh_kit_talent_bb(u, 0, "atk_scale_up", 1.15)
                                        : sh_kit_talent_bb(u, 0, "atk_scale_base", 1.10);
    if (sc > 0.0 && hc->dmg_type != SH_DMG_TRUE && hc->dmg_type != SH_DMG_ELEMENTAL) hc->amount *= sc;
}

static void mlynar_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || a->in_guard) return;
    ShUnit *u = &b->units[a->unit_slot];
    if (!sh_kit_unit_up(u)) return;

    /* T2 无动于衷: Kazimierz ops reflect 15% of Mlynar's ATK as TRUE damage */
    if (t5_valid(b, hc->target_slot) && b->units[hc->target_slot].side == SH_SIDE_ALLY &&
        b->units[hc->target_slot].kind == SH_KIND_OP && t5_is_kazimierz(a->rt, hc->target_slot) &&
        t5_valid(b, hc->source_slot) && b->units[hc->source_slot].side == SH_SIDE_ENEMY &&
        b->units[hc->source_slot].alive && sh_kit_is_leader(b, a->rt, u, SH_KIT_ST_FLAG_LEADER_TAG0)) {
        double rsc = sh_kit_talent_bb(u, 1, "atk_scale", 0.15);
        if (rsc > 0.0) {
            a->in_guard = true;
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_TRUE, rsc);
            o.bypass_dodge = true;
            o.is_talent = true;
            sh_kit_deal_damage(b, u->slot, hc->source_slot, &o);
            a->in_guard = false;
        }
    }

    /* S3: Kazimierz attacks on enemies in range add +11% of Mlynar's ATK TRUE damage */
    if (a->skill_num == 3 && sh_kit_skill_active(a->rt, u->slot) &&
        t5_valid(b, hc->target_slot) && b->units[hc->target_slot].side == SH_SIDE_ENEMY &&
        b->units[hc->target_slot].alive && t5_unit_in_range(b, u, &b->units[hc->target_slot]) &&
        t5_valid(b, hc->source_slot) && b->units[hc->source_slot].side == SH_SIDE_ALLY &&
        b->units[hc->source_slot].kind == SH_KIND_OP && t5_is_kazimierz(a->rt, hc->source_slot)) {
        double ex = sh_kit_bb(u, "atk_scale", 0.11);
        if (ex > 0.0) {
            a->in_guard = true;
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_TRUE, ex);
            o.is_skill = true;
            sh_kit_deal_damage(b, u->slot, hc->target_slot, &o);
            a->in_guard = false;
        }
    }
}

static void mlynar_on_kill(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc) return;
    ShUnit *u = &b->units[a->unit_slot];
    if (!sh_kit_skill_active(a->rt, u->slot)) return;
    int32_t ks = hc->source_slot >= 0 ? hc->source_slot : hc->credit_slot;
    if (ks == u->slot) {
        if (a->skill_num == 2) a->lib_keep = true;
        if (a->skill_num == 3 && a->flag0) {
            a->count0++;
            mlynar_apply_s3_trait_up(b, a, u);
        }
    }
}

static void mlynar_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    ShUnit *u = &b->units[a->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    double dt = (hc && hc->dt > 0.0) ? hc->dt : b->dt;

    /* Reset initial ramp & block state on deploy / redeploy */
    if (u->deploy_seq != a->deploy_seq) {
        a->deploy_seq = u->deploy_seq;
        double rmax = sh_kit_trait_bb(u, "atk", 2.0);
        double rinit = sh_kit_trait_bb(u, "init_atk", sh_kit_talent_bb(u, 2, "init_atk", 0.0));
        if (rinit > rmax) rinit = rmax;
        a->lib_ramp = rinit > 0.0 ? rinit : 0.0;
        if (a->lib_ramp > 0.0) {
            ShKitBuffSpec rb;
            memset(&rb, 0, sizeof(rb));
            rb.atk_pct = a->lib_ramp;
            rb.duration = INFINITY;
            sh_kit_add_buff(b, u->slot, u->slot, "trait:libratorRamp", &rb);
        } else {
            sh_kit_remove_buff_tag(b, u->slot, "trait:libratorRamp");
        }
        mlynar_apply_block(b, u, sh_kit_skill_active(a->rt, u->slot));
    }

    /* Liberator trait: +rampMax/rampTime ATK/s up to +rampMax while skill is off */
    if (!sh_kit_skill_active(a->rt, u->slot)) {
        double rmax = sh_kit_trait_bb(u, "atk", 2.0);
        double rtime = sh_kit_trait_bb(u, "max_stack_cnt", 40.0);
        if (rtime < 1.0) rtime = 40.0;
        if (a->lib_ramp < rmax) {
            a->lib_ramp += (rmax / rtime) * dt;
            if (a->lib_ramp > rmax) a->lib_ramp = rmax;
            ShKitBuffSpec rb;
            memset(&rb, 0, sizeof(rb));
            rb.atk_pct = a->lib_ramp;
            rb.duration = INFINITY;
            sh_kit_add_buff(b, u->slot, u->slot, "trait:libratorRamp", &rb);
        }
    }

    /* T1 游侠: check enemies within 1.5 every 0.2s */
    a->acc0 += dt;
    if (a->acc0 + 1e-9 >= 0.2) {
        a->acc0 = 0.0;
        int32_t foes[SH_MAX_ENEMIES];
        a->count1 = sh_kit_enemies_in_radius(b, u->slot, u->x, u->y, T5_MLYNAR_AROUND_R,
                                             true, false, false, foes, SH_MAX_ENEMIES);
        int32_t need = (int32_t)sh_js_round(sh_kit_talent_bb(u, 0, "cnt", 3.0));
        double dr = sh_kit_talent_bb(u, 0, "damage_resistance", 0.15);
        if (dr > 0.0 && a->count1 >= need) {
            ShKitBuffSpec rb;
            memset(&rb, 0, sizeof(rb));
            rb.dmg_taken_mul = 1.0 - dr;
            sh_kit_add_timed_buff(b, u->slot, u->slot, "mlynar:ranger", 0.3, &rb);
        }
    }
}

static bool kit_5_19_mlynar(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T5Aux *a = t5_aux_alloc(ctx);
    if (!a) return false;
    a->skill_num = t5_skill_num(ctx, 3, "skchr_mlynar_1", "skchr_mlynar_2", "skchr_mlynar_3");
    ctx->st->flags |= SH_KIT_ST_FLAG_LEADER_TAG0;

    /* Liberator trait: no normal attack while skill is off; init_atk + 0 block */
    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.no_attack_unless_skill = true;
    }
    {
        double rmax = sh_kit_trait_bb(u, "atk", 2.0);
        double rinit = sh_kit_trait_bb(u, "init_atk", sh_kit_talent_bb(u, 2, "init_atk", 0.0));
        if (rinit > rmax) rinit = rmax;
        a->lib_ramp = rinit > 0.0 ? rinit : 0.0;
        if (a->lib_ramp > 0.0) {
            ShKitBuffSpec rb;
            memset(&rb, 0, sizeof(rb));
            rb.atk_pct = a->lib_ramp;
            rb.duration = INFINITY;
            sh_kit_add_buff(b, u->slot, u->slot, "trait:libratorRamp", &rb);
        }
        mlynar_apply_block(b, u, false);
    }

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    if (a->skill_num == 1) {
        sb.def_pct = sh_kit_bb(u, "def", 0.6);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SEARCH, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 30.0), sh_kit_bb(u, "init_sp", 15.0),
                                    t5_dur(u, 20.0), &sb, mlynar_skill_start, mlynar_skill_end, NULL, a);
    } else if (a->skill_num == 2) {
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", 0.3), t5_base_bat(b, u), false);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 35.0), sh_kit_bb(u, "init_sp", 20.0),
                                    t5_dur(u, 25.0), &sb, mlynar_skill_start, mlynar_skill_end, NULL, a);
        t5_set_trig_range(sk, T5_GRID_2_3, 7);
    } else {
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_CUSTOM_RANGE, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 42.0), sh_kit_bb(u, "init_sp", 20.0),
                                    t5_dur(u, 26.0), &sb, mlynar_skill_start, mlynar_skill_end, NULL, a);
        if (sk) sk->manual = true;
        t5_set_trig_range(sk, T5_GRID_3_18, 14);
    }

    /* T2 无动于衷: permanent taunt +1 */
    ShKitBuffSpec t2b;
    memset(&t2b, 0, sizeof(t2b));
    t2b.taunt = sh_kit_talent_bb(u, 1, "taunt_level", 1.0);
    t5_perm_buff(b, u->slot, "mlynar:unmoved", &t2b);

    t5_hook(ctx, SH_HOOK_HIT, mlynar_on_hit, a, 0, false);
    t5_hook(ctx, SH_HOOK_DAMAGED, mlynar_on_damaged, a, 0, false);
    t5_hook(ctx, SH_HOOK_KILL, mlynar_on_kill, a, 0, false);
    t5_hook(ctx, SH_HOOK_TICK, mlynar_on_tick, a, 0, false);
    return true;
}

/* =========================================================================
 * 5_20: Angelina (安洁莉娜, char_291_aglina)
 * ========================================================================= */

static void aglina_apply_weightless(ShBattle *b, ShUnit *u, double left) {
    if (left < 0.1) left = 0.1;
    ShKitBuffSpec wb;
    memset(&wb, 0, sizeof(wb));
    wb.mass_flat = -T5_WEIGHTLESS_MASS;
    wb.visible = true;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t es = b->enemy_slots[i];
        if (!b->units[es].alive) continue;
        if (sh_kit_has_buff(b, es, "aglina:weightless")) continue;
        sh_kit_add_timed_buff(b, es, u->slot, "aglina:weightless", left, &wb);
    }
}

static void aglina_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_save_profile(a, b, u);
    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.dmg_mul = sh_kit_bb(u, "damage_scale", 0.55);
    }
}

static void aglina_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_restore_profile(a, b, u);
}

static void aglina_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_save_range(a, b, u);
    t5_set_range(b, u, T5_GRID_Y_4, 19);
    a->acc0 = 0.0;
    aglina_apply_weightless(b, u, sk ? sk->time_left : 18.0);
}

static void aglina_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    a->acc0 += dt;
    if (a->acc0 + 1e-9 >= SH_KIT_AURA_INTERVAL) {
        a->acc0 -= SH_KIT_AURA_INTERVAL;
        if (a->acc0 < 0.0) a->acc0 = 0.0;
        aglina_apply_weightless(b, u, sk ? sk->time_left : 1.0);
    }
}

static void aglina_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    T5Aux *a = (T5Aux *)ud;
    if (t5_aux_valid(a, b)) t5_restore_range(a, b, u);
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t es = b->enemy_slots[i];
        int32_t bidx = sh_unit_find_buff(b, &b->units[es], sh_key_hash("aglina:weightless"));
        if (bidx >= 0 && b->buff_pool[b->units[es].buff_ids[bidx]].source_uid == u->slot) {
            sh_unit_remove_buff_idx(b, &b->units[es], bidx);
        }
    }
}

static bool aglina_t2_filter(const ShBattle *b, const ShUnit *src, const ShUnit *target, void *ud) {
    (void)b; (void)target;
    T5Aux *a = (T5Aux *)ud;
    return a && !sh_kit_skill_active(a->rt, src->slot);
}

static void aglina_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    ShUnit *u = &b->units[a->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    double dt = (hc && hc->dt > 0.0) ? hc->dt : b->dt;
    a->acc1 += dt;
    if (a->acc1 + 1e-9 >= SH_KIT_AURA_INTERVAL) {
        a->acc1 -= SH_KIT_AURA_INTERVAL;
        if (a->acc1 < 0.0) a->acc1 = 0.0;
        double msp = sh_kit_talent_bb(u, 2, "sp_recovery_per_sec",
                                      sh_kit_module_bb(u, "sp_recovery_per_sec", 0.0));
        if (msp > 0.0) {
            int32_t foes[SH_MAX_ENEMIES];
            int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
            if (fn > 0) {
                ShKitBuffSpec mb;
                memset(&mb, 0, sizeof(mb));
                mb.sp_recovery_flat = msp;
                sh_kit_add_timed_buff(b, u->slot, u->slot, "aglina:module", SH_KIT_AURA_DURATION, &mb);
            }
        }
    }
}

static bool kit_5_20_aglina(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T5Aux *a = t5_aux_alloc(ctx);
    if (!a) return false;
    a->skill_num = t5_skill_num(ctx, 3, "skchr_aglina_1", "skchr_aglina_2", "skchr_aglina_3");

    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.dmg_type = SH_DMG_ARTS;
        b->ally_ranges[u->ally_idx].profile.no_attack_unless_skill = (a->skill_num != 1);
    }

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    if (a->skill_num == 1) {
        sb.atk_pct = sh_kit_bb(u, "atk", 0.9);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                    sh_kit_bb(u, "sp_cost", 12.0), sh_kit_bb(u, "init_sp", 0.0),
                                    sh_kit_bb(u, "duration", 30.0), &sb, NULL, NULL, NULL, a);
    } else if (a->skill_num == 2) {
        double raw_bat = sh_kit_bb(u, "base_attack_time", 0.25);
        sb.bat_pct = (raw_bat > 0.0 && raw_bat < 1.0) ? (raw_bat - 1.0) : sh_kit_bat_mod(raw_bat, t5_base_bat(b, u), false);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SEARCH, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 20.0), sh_kit_bb(u, "init_sp", 10.0),
                                    sh_kit_bb(u, "duration", 20.0), &sb, aglina_s2_start, aglina_s2_end, NULL, a);
    } else {
        sb.atk_pct = sh_kit_bb(u, "atk", 1.2);
        sb.max_targets = sh_kit_bb(u, "attack@max_target", 5.0) - 1.0;
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 25.0), sh_kit_bb(u, "init_sp", 15.0),
                                    t5_dur(u, 18.0), &sb, aglina_s3_start, aglina_s3_end, aglina_s3_tick, a);
        t5_set_trig_range(sk, T5_GRID_Y_4, 19);
    }

    /* T1 加速力场: all allies ASPD +7 */
    ShKitAuraCfg t1a;
    memset(&t1a, 0, sizeof(t1a));
    t1a.key = "aglina:field";
    t1a.target_side = SH_SIDE_ALLY;
    t1a.area = SH_AURA_AREA_GLOBAL;
    t1a.include_self = true;
    t1a.spec.aspd = sh_kit_talent_bb(u, 0, "attack_speed", 7.0);
    sh_kit_register_aura(ctx->rt, u->slot, &t1a);

    /* T2 兼职工作: while skill is off, all allies +20 HP/s regen */
    ShKitAuraCfg t2a;
    memset(&t2a, 0, sizeof(t2a));
    t2a.key = "aglina:parttime";
    t2a.target_side = SH_SIDE_ALLY;
    t2a.area = SH_AURA_AREA_GLOBAL;
    t2a.include_self = true;
    t2a.spec.hp_regen = sh_kit_talent_bb(u, 1, "hp_recovery_per_sec", 20.0);
    t2a.filter_fn = aglina_t2_filter;
    t2a.user_ctx = a;
    sh_kit_register_aura(ctx->rt, u->slot, &t2a);

    t5_hook(ctx, SH_HOOK_TICK, aglina_on_tick, a, 0, false);
    return true;
}

/* =========================================================================
 * 5_21: Santalla (寒檀, char_341_sntlla)
 * ========================================================================= */

typedef struct T5IcicleCtx {
    T5Aux *aux;
    int32_t r;
    int32_t c;
} T5IcicleCtx;

static T5IcicleCtx g_icicle_ring[32];
static uint32_t g_icicle_cursor = 0;

static void sntlla_icicle_land(ShBattle *b, uint32_t sched_id, int32_t fire_count, void *ud) {
    (void)sched_id; (void)fire_count;
    T5IcicleCtx *ic = (T5IcicleCtx *)ud;
    if (!ic || !t5_aux_valid(ic->aux, b)) return;
    ShUnit *u = &b->units[ic->aux->unit_slot];
    double scale = sh_kit_bb(u, "attack@atk_scale", 0.75);
    double cold = sh_kit_bb(u, "attack@cold", 1.0);
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_radius(b, u->slot, (double)ic->c, (double)ic->r, T5_ICICLE_RADIUS,
                                          true, false, false, foes, SH_MAX_ENEMIES);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, scale);
    o.is_attack = true;
    o.is_skill = true;
    o.is_splash = true;
    for (int32_t i = 0; i < fn; i++) {
        sh_kit_deal_damage(b, u->slot, foes[i], &o);
        if (b->units[foes[i]].alive && cold > 0.0) {
            sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_COLD, cold, 0.0);
        }
    }
}

static void sntlla_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_save_profile(a, b, u);
    if (u->ally_idx >= 0 && b->ally_ranges) b->ally_ranges[u->ally_idx].profile.no_attack = true;
    a->acc0 = 0.0;  /* iceCd */
    a->count0 = 0;  /* iceRow cycle: left (+1) -> right (-1) -> own (0) */
}

static void sntlla_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    a->acc0 -= dt;
    if (a->acc0 > 1e-9) return;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    if (us->flags & (SH_FLAG_STUN | SH_FLAG_FREEZE | SH_FLAG_SLEEP | SH_FLAG_DISARM)) return;
    int32_t foes[SH_MAX_ENEMIES];
    if (sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES) <= 0) return;
    if (u->ally_idx < 0 || !b->ally_ranges) return;

    a->acc0 = us->interval > 0.05 ? us->interval : 0.5;
    static const int32_t k_rows[3] = { 1, -1, 0 };
    const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    int32_t chosen_k = -1;
    for (int32_t attempt = 0; attempt < 3 && chosen_k < 0; attempt++) {
        int32_t idx = (a->count0 + attempt) % 3;
        int32_t lat_want = k_rows[idx];
        int32_t row_keys[SH_MAX_RANGE_CELLS], rkn = 0;
        for (int32_t i = 0; i < ar->range_key_count; i++) {
            int32_t k = ar->range_keys[i];
            int32_t lat = 0, fwd = 0;
            sh_to_local(k / SH_COLS - u->tile_r, k % SH_COLS - u->tile_c, (ShDir)u->dir, &lat, &fwd);
            if (lat == lat_want) row_keys[rkn++] = k;
        }
        if (rkn > 0) {
            chosen_k = row_keys[sh_rng_int(&b->rng, rkn)];
            a->count0 = (idx + 1) % 3;
        }
    }
    if (chosen_k < 0) return;
    u->last_attack_at = b->time;
    u->stat_attacks++;
    T5IcicleCtx *ic = &g_icicle_ring[(g_icicle_cursor++) & 31u];
    ic->aux = a;
    ic->r = chosen_k / SH_COLS;
    ic->c = chosen_k % SH_COLS;
    if (b->hooks) {
        sh_sched_after(b->hooks, b->time, T5_ICICLE_DELAY, sntlla_icicle_land, ic, u->slot, false);
    } else {
        sntlla_icicle_land(b, 0u, 1, ic);
    }
}

static void sntlla_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_restore_profile(a, b, u);
}

static void sntlla_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    ShUnit *u = &b->units[a->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    double dt = (hc && hc->dt > 0.0) ? hc->dt : b->dt;
    a->acc1 += dt;
    if (a->acc1 + 1e-9 >= 0.5) {
        a->acc1 = 0.0;
        double after = sh_kit_talent_bb(u, 0, "interval", 20.0);
        if (b->time - u->deployed_at >= after - 1e-9 && !sh_kit_has_buff(b, u->slot, "sntlla:born")) {
            ShKitBuffSpec bb0;
            memset(&bb0, 0, sizeof(bb0));
            bb0.atk_pct = sh_kit_talent_bb(u, 0, "atk", 0.15);
            bb0.duration = INFINITY;
            bb0.visible = true;
            sh_kit_add_buff(b, u->slot, u->slot, "sntlla:born", &bb0);
            double res_v = sh_kit_resist_value(sh_kit_talent_bb(u, 0, "one_minus_status_resistance", -0.5));
            if (res_v > 0.0) sh_kit_apply_status(b, u->slot, u->slot, SH_STATUS_RESIST, INFINITY, res_v);
        }
    }
}

static bool kit_5_21_sntlla(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T5Aux *a = t5_aux_alloc(ctx);
    if (!a) return false;
    a->skill_num = t5_skill_num(ctx, 2, "skcom_quickattack[3]", "skchr_sntlla_2", NULL);

    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.dmg_type = SH_DMG_ARTS;
    }

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    if (a->skill_num == 1) {
        sb.atk_pct = sh_kit_bb(u, "atk", 0.45);
        sb.aspd = sh_kit_bb(u, "attack_speed", 45.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 30.0), sh_kit_bb(u, "init_sp", 15.0),
                                    sh_kit_bb(u, "duration", 25.0), &sb, NULL, NULL, NULL, a);
    } else {
        sb.bat_pct = sh_kit_bat_mod(sh_kit_bb(u, "base_attack_time", -2.4), t5_base_bat(b, u), false);
        sb.range_extend = 1.0;
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 30.0), sh_kit_bb(u, "init_sp", 15.0),
                                    sh_kit_bb(u, "duration", 15.0), &sb, sntlla_s2_start, sntlla_s2_end, sntlla_s2_tick, a);
        t5_set_trig_range(sk, T5_GRID_3_3, 12);
    }

    t5_hook(ctx, SH_HOOK_TICK, sntlla_on_tick, a, 0, false);
    return true;
}

/* =========================================================================
 * 5_22: Nymph (妮芙, char_4146_nymph)
 * ========================================================================= */

static void nymph_apply_soul(T5Aux *a, ShBattle *b, ShUnit *e, double scale) {
    if (!a || !e || !e->alive || !(scale > 0.0)) return;
    if (!t5_enemy_in_burst(b, e, SH_STATUS_APOPTOSIS_BURST)) return;
    int32_t free_idx = -1;
    for (int32_t i = 0; i < T5_MAX_SOULS; i++) {
        if (a->souls[i].active && a->souls[i].slot == e->slot && a->souls[i].id == e->id) {
            if (scale > a->souls[i].scale) a->souls[i].scale = scale;
            return;
        }
        if (free_idx < 0 && !a->souls[i].active) free_idx = i;
    }
    if (free_idx >= 0) {
        a->souls[free_idx].active = true;
        a->souls[free_idx].slot = e->slot;
        a->souls[free_idx].id = e->id;
        a->souls[free_idx].scale = scale;
        a->souls[free_idx].acc = 0.0;
    }
}

static void nymph_s2_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    int32_t tgt[1];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, tgt) <= 0) return;
    ShUnit *main_e = &b->units[tgt[0]];
    double r = sh_kit_bb(u, "projectile_range", 1.5);
    double ascale = sh_kit_bb(u, "atk_scale", 3.0);
    double ep = sh_kit_bb(u, "ep_damage_ratio", sh_kit_bb(u, "attack@ep_damage_ratio", 0.22));
    double fear_dur = sh_kit_bb(u, "fear", 5.0);
    double sk_soul = sh_kit_bb(u, "element_atk_scale", 0.85);
    double base_soul = sh_kit_talent_bb(u, 0, "element_atk_scale", 0.40);
    double soul_sc = sk_soul > base_soul ? sk_soul : base_soul;

    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_radius(b, u->slot, main_e->x, main_e->y, r, true, false, false, foes, SH_MAX_ENEMIES);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, ascale);
    o.is_attack = true;
    o.is_skill = true;
    o.elem_id = SH_ELEM_APOPTOSIS;
    o.elem_ratio_of_dealt = ep;

    for (int32_t i = 0; i < fn; i++) {
        sh_kit_deal_damage(b, u->slot, foes[i], &o);
        if (b->units[foes[i]].alive) {
            if (foes[i] == main_e->slot && fear_dur > 0.0) {
                sh_kit_apply_fear(a->rt, b, u->slot, foes[i], fear_dur, false);
            }
            nymph_apply_soul(a, b, &b->units[foes[i]], soul_sc);
        }
    }
}

static void nymph_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *ud) {
    (void)sk;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_save_range(a, b, u);
    t5_set_range(b, u, T5_GRID_3_3, 12);
    t5_save_profile(a, b, u);
    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.dmg_mul = sh_kit_bb(u, "attack@split_atk_scale", 1.0);
    }
}

static void nymph_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *ud) {
    (void)sk; (void)reason;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    t5_restore_range(a, b, u);
    t5_restore_profile(a, b, u);
}

static void nymph_on_hit(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->source_slot != a->unit_slot) return;
    if (a->skill_num == 3 && sh_kit_skill_active(a->rt, a->unit_slot) &&
        t5_valid(b, hc->target_slot) && b->units[hc->target_slot].side == SH_SIDE_ENEMY) {
        if ((hc->dmg_type == SH_DMG_ARTS || hc->dmg_type == SH_DMG_PHYS) &&
            t5_enemy_in_burst(b, &b->units[hc->target_slot], SH_STATUS_APOPTOSIS_BURST)) {
            hc->dmg_type = SH_DMG_ELEMENTAL;
        }
    }
}

static void nymph_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->source_slot != a->unit_slot || a->in_guard) return;
    if (!t5_valid(b, hc->target_slot) || b->units[hc->target_slot].side != SH_SIDE_ENEMY) return;
    ShUnit *u = &b->units[a->unit_slot];
    ShUnit *e = &b->units[hc->target_slot];
    if (!e->alive) return;

    if (a->skill_num == 1 && sh_kit_skill_active(a->rt, u->slot) && hc->dmg_type != SH_DMG_ELEMENTAL) {
        double ep = sh_kit_bb(u, "ep_damage_ratio", sh_kit_bb(u, "attack@ep_damage_ratio", 0.20));
        if (ep > 0.0 && hc->amount > 0.0 && e->hp > 0.0) {
            sh_kit_deal_elem(b, u->slot, e->slot, SH_ELEM_APOPTOSIS, hc->amount * ep, 0.0, SH_DMG_ELEMENTAL, NULL);
        }
        double ex = sh_kit_bb(u, "attack@extra_ep_damage_scale", 0.60);
        if (ex > 0.0 && e->alive && t5_enemy_in_burst(b, e, SH_STATUS_APOPTOSIS_BURST)) {
            a->in_guard = true;
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ELEMENTAL, ex);
            o.bypass_dodge = true;
            o.is_skill = true;
            sh_kit_deal_damage(b, u->slot, e->slot, &o);
            a->in_guard = false;
        }
    }
    if (e->alive) {
        nymph_apply_soul(a, b, e, sh_kit_talent_bb(u, 0, "element_atk_scale", 0.40));
    }
}

static void nymph_on_elem_burst(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->elem_id != SH_ELEM_APOPTOSIS) return;
    ShUnit *u = &b->units[a->unit_slot];
    if (!sh_kit_unit_up(u) || !t5_valid(b, hc->target_slot)) return;
    ShUnit *e = &b->units[hc->target_slot];
    if (e->side != SH_SIDE_ENEMY || !t5_unit_in_range(b, u, e)) return;
    /* T2 窥心钥: ATK +2% (max 10) */
    int32_t max_st = (int32_t)sh_js_round(sh_kit_talent_bb(u, 1, "max_stack_cnt", 10.0));
    if (max_st < 1) max_st = 10;
    ShKitBuffSpec kb;
    memset(&kb, 0, sizeof(kb));
    kb.atk_pct = sh_kit_talent_bb(u, 1, "atk", 0.02);
    kb.refresh = SH_REFRESH_STACK;
    kb.max_stacks = max_st;
    kb.duration = INFINITY;
    sh_kit_add_buff(b, u->slot, u->slot, "nymph:key", &kb);
}

static void nymph_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    ShUnit *u = &b->units[a->unit_slot];
    double dt = (hc && hc->dt > 0.0) ? hc->dt : b->dt;

    for (int32_t i = 0; i < T5_MAX_SOULS; i++) {
        T5SoulEntry *se = &a->souls[i];
        if (!se->active) continue;
        if (!t5_valid(b, se->slot) || b->units[se->slot].id != se->id || !b->units[se->slot].alive ||
            !t5_enemy_in_burst(b, &b->units[se->slot], SH_STATUS_APOPTOSIS_BURST)) {
            se->active = false;
            continue;
        }
        se->acc += dt;
        if (se->acc + 1e-9 >= 1.0) {
            se->acc -= 1.0;
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ELEMENTAL, se->scale);
            o.bypass_dodge = true;
            o.is_talent = true;
            a->in_guard = true;
            sh_kit_deal_damage(b, u->slot, se->slot, &o);
            a->in_guard = false;
        }
    }
}

static bool kit_5_22_nymph(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T5Aux *a = t5_aux_alloc(ctx);
    if (!a) return false;
    a->skill_num = t5_skill_num(ctx, 2, "skchr_nymph_1", "skchr_nymph_2", "skchr_nymph_3");

    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.dmg_type = SH_DMG_ARTS;
    }

    if (a->skill_num == 1) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb(u, "atk", 0.5);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 25.0), sh_kit_bb(u, "init_sp", 15.0),
                                    t5_dur(u, 25.0), &sb, NULL, NULL, NULL, a);
    } else if (a->skill_num == 3) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb(u, "atk", 0.6);
        sb.aspd = sh_kit_bb(u, "attack_speed", 30.0);
        sb.max_targets = sh_kit_bb(u, "attack@max_target", 2.0) - 1.0;
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 40.0), sh_kit_bb(u, "init_sp", 25.0),
                                    t5_dur(u, 25.0), &sb, nymph_s3_start, nymph_s3_end, NULL, a);
        t5_set_trig_range(sk, T5_GRID_3_3, 12);
        t5_hook(ctx, SH_HOOK_HIT, nymph_on_hit, a, -10, false);
    } else {
        int32_t ch = (int32_t)sh_js_round(sh_kit_bb(u, "max_charges", ctx->golden ? 2.0 : 1.0));
        if (ch > 1) {
            sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                       sh_kit_bb(u, "sp_cost", 12.0), sh_kit_bb(u, "init_sp", 6.0),
                                       ch, true, NULL, NULL, nymph_s2_attack, a);
        } else {
            sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                       sh_kit_bb(u, "sp_cost", 12.0), sh_kit_bb(u, "init_sp", 6.0),
                                       true, NULL, nymph_s2_attack, a);
        }
    }

    t5_hook(ctx, SH_HOOK_DAMAGED, nymph_on_damaged, a, 0, false);
    t5_hook(ctx, SH_HOOK_ELEMENT_BURST, nymph_on_elem_burst, a, 0, false);
    t5_hook(ctx, SH_HOOK_TICK, nymph_on_tick, a, 0, false);

    double bmul = sh_kit_trait_bb(u, "damage_scale", ctx->golden ? 1.15 : 0.0);
    if (bmul > 1.0) {
        ShTraitModSpec tm;
        memset(&tm, 0, sizeof(tm));
        tm.kind = SH_TRAIT_MOD_BURST_DMG_UP;
        tm.value = bmul;
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }
    double bsp = sh_kit_module_bb(u, "sp_recovery_per_sec", t5_has_module_suffix(ctx, "003") ? 0.2 : 0.0);
    if (bsp > 0.0) {
        ShTraitModSpec tm;
        memset(&tm, 0, sizeof(tm));
        tm.kind = SH_TRAIT_MOD_BURST_SP_UP;
        tm.value = bsp;
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }
    return true;
}

/* =========================================================================
 * 5_23: Reckoner / Record Keeper (录武官, char_4196_reckpr)
 * ========================================================================= */

static void reckpr_s1_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *ud) {
    (void)sk; (void)io_no_ammo;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    int32_t max_t = (int32_t)sh_js_round(sh_kit_bb(u, "max_target", 2.0));
    if (max_t < 1) max_t = 2;
    double amt = sh_unit_stats_fast(b, u)->atk * sh_kit_bb(u, "heal_scale", 1.5);
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, false, allies, SH_MAX_ALLIES);
    int32_t cands[SH_MAX_ALLIES];
    double ratios[SH_MAX_ALLIES];
    int32_t cn = 0;
    for (int32_t i = 0; i < an; i++) {
        int32_t as = allies[i];
        ShUnit *al = &b->units[as];
        if (!sh_kit_unit_up(al) || al->kind == SH_KIND_DEVICE) continue;
        const ShUnitStats *s = sh_unit_stats_fast(b, al);
        if (s->flags & SH_FLAG_HEAL_FREE) continue;
        if (as != u->slot && (s->flags & SH_FLAG_NO_HEAL)) continue;
        if (!(s->max_hp > 0.0) || al->hp >= s->max_hp - 1e-6) continue;
        cands[cn] = as;
        ratios[cn] = al->hp / s->max_hp;
        cn++;
    }
    for (int32_t i = 0; i < cn && i < max_t; i++) {
        int32_t best = i;
        for (int32_t j = i + 1; j < cn; j++) {
            if (ratios[j] < ratios[best] - 1e-9 ||
                (fabs(ratios[j] - ratios[best]) <= 1e-9 && b->units[cands[j]].id < b->units[cands[best]].id)) {
                best = j;
            }
        }
        if (best != i) {
            int32_t ts = cands[i]; cands[i] = cands[best]; cands[best] = ts;
            double tr = ratios[i]; ratios[i] = ratios[best]; ratios[best] = tr;
        }
        sh_kit_heal(b, u->slot, cands[i], amt, false, 0.0, false);
    }
}

static void reckpr_apply_guard(ShBattle *b, ShUnit *u, int32_t target_slot) {
    if (!t5_valid(b, target_slot) || b->units[target_slot].kind != SH_KIND_OP || !b->units[target_slot].alive) return;
    double dur = sh_kit_bb(u, "attack@buff_duration", 10.0);
    double val = sh_kit_bb(u, "attack@fixed_heal_value", 120.0);
    if (!(val > 0.0)) return;
    ShKitBuffSpec gb;
    memset(&gb, 0, sizeof(gb));
    gb.value = val;
    gb.visible = true;
    sh_kit_add_timed_buff(b, target_slot, u->slot, "reckpr:guard", dur, &gb);
}

static void reckpr_on_heal(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || hc->source_slot != a->unit_slot || a->flag0) return;
    if (a->skill_num == 2 && sh_kit_skill_active(a->rt, a->unit_slot)) {
        reckpr_apply_guard(b, &b->units[a->unit_slot], hc->target_slot);
    }
}

static void reckpr_on_damaged(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc || !(hc->amount > 0.0) || hc->dmg_type == SH_DMG_ELEMENTAL) return;
    if (!t5_valid(b, hc->target_slot) || b->units[hc->target_slot].side != SH_SIDE_ALLY) return;
    ShUnit *al = &b->units[hc->target_slot];
    if (!al->alive || !(al->hp > 0.0)) return;
    int32_t bidx = sh_unit_find_buff(b, al, sh_key_hash("reckpr:guard"));
    if (bidx >= 0 && b->buff_pool[al->buff_ids[bidx]].source_uid == a->unit_slot) {
        double val = b->buff_pool[al->buff_ids[bidx]].value;
        if (val > 0.0) {
            a->flag0 = true;
            sh_kit_heal(b, a->unit_slot, al->slot, val, false, 0.0, false);
            a->flag0 = false;
        }
    }
}

static void reckpr_on_skill_start(ShBattle *b, ShHookCtx *hc, void *ud) {
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b) || !hc) return;
    int32_t as = hc->unit_slot;
    if (!t5_valid(b, as) || as == a->unit_slot || b->units[as].kind != SH_KIND_OP) return;
    ShUnit *u = &b->units[a->unit_slot];
    if (!sh_kit_unit_up(u) || !t5_unit_in_range(b, u, &b->units[as])) return;
    /* T1 学成于聚 */
    double prob = sh_kit_talent_bb(u, 0, "prob", 1.0);
    if (prob < 1.0 && !sh_rng_chance(&b->rng, prob)) return;
    double sp = sh_kit_talent_bb(u, 0, "sp", 1.0);
    if (sp > 0.0) sh_kit_grant_sp(a->rt, u->slot, sp, SH_SP_REASON_GRANT);
    double aspd = sh_kit_talent_bb(u, 0, "attack_speed", 16.0);
    if (aspd > 0.0) {
        ShKitBuffSpec lb;
        memset(&lb, 0, sizeof(lb));
        lb.aspd = aspd;
        sh_kit_add_timed_buff(b, u->slot, u->slot, "reckpr:learn", sh_kit_talent_bb(u, 0, "duration", 8.0), &lb);
    }
}

static void reckpr_on_tick(ShBattle *b, ShHookCtx *hc, void *ud) {
    (void)hc;
    T5Aux *a = (T5Aux *)ud;
    if (!t5_aux_valid(a, b)) return;
    ShUnit *u = &b->units[a->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    /* Native heal bridge during S2: apply reckpr:guard to lowest injured op in range */
    if (a->skill_num == 2 && sh_kit_skill_active(a->rt, u->slot) && u->stat_attacks > a->last_attacks) {
        a->last_attacks = u->stat_attacks;
        int32_t allies[SH_MAX_ALLIES];
        int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, true, allies, SH_MAX_ALLIES);
        int32_t best = -1;
        double best_r = 2.0;
        for (int32_t i = 0; i < an; i++) {
            double r = t5_hp_ratio(b, &b->units[allies[i]]);
            if (best < 0 || r < best_r) { best = allies[i]; best_r = r; }
        }
        if (best >= 0) reckpr_apply_guard(b, u, best);
    } else {
        a->last_attacks = u->stat_attacks;
    }
}

static bool kit_5_23_reckpr(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    T5Aux *a = t5_aux_alloc(ctx);
    if (!a) return false;
    a->skill_num = t5_skill_num(ctx, 2, "skchr_reckpr_1", "skchr_reckpr_2", NULL);

    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile.is_heal = true;
    }

    if (a->skill_num == 1) {
        int32_t ch = (int32_t)sh_js_round(sh_kit_bb(u, "cnt",
            sh_kit_bb(u, "ct",
            sh_kit_bb(u, "max_charge_time", sh_kit_bb(u, "max_charges", ctx->golden ? 3.0 : 2.0)))));
        if (ch > 1) {
            sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
                                       sh_kit_bb(u, "sp_cost", 6.0), sh_kit_bb(u, "init_sp", 0.0),
                                       ch, true, NULL, NULL, reckpr_s1_attack, a);
        } else {
            sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
                                       sh_kit_bb(u, "sp_cost", 6.0), sh_kit_bb(u, "init_sp", 0.0),
                                       true, NULL, reckpr_s1_attack, a);
        }
    } else {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = sh_kit_bb(u, "atk", 0.4);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
                                    sh_kit_bb(u, "sp_cost", 30.0), sh_kit_bb(u, "init_sp", 15.0),
                                    sh_kit_bb(u, "duration", 25.0), &sb, NULL, NULL, NULL, a);
    }

    t5_hook(ctx, SH_HOOK_HEAL, reckpr_on_heal, a, 0, false);
    t5_hook(ctx, SH_HOOK_DAMAGED, reckpr_on_damaged, a, 0, false);
    t5_hook(ctx, SH_HOOK_SKILL_START, reckpr_on_skill_start, a, 0, false);
    t5_hook(ctx, SH_HOOK_TICK, reckpr_on_tick, a, 0, false);

    double hmul = sh_kit_trait_bb(u, "heal_scale", ctx->golden ? 1.15 : 0.0);
    if (hmul > 1.0) {
        ShTraitModSpec tm;
        memset(&tm, 0, sizeof(tm));
        tm.kind = SH_TRAIT_MOD_LOW_HP_HEAL_UP;
        tm.value = hmul;
        tm.secondary = sh_kit_trait_bb(u, "hp_ratio", SH_KIT_HALF_HP);
        tm.flag_a = false;
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }
    return true;
}

/* =========================================================================
 * Tier-5 Kit Registration Entry Point (All 23 Operators: chess_id + char_id)
 * ========================================================================= */

static const ShOpKitEntry k_tier5_entries[23] = {
    { "char_1032_excu2",  "chess_char_5_01_a", 5, kit_5_01_excu2,  "skchr_excu2_2"  },
    { "char_4056_titi",   "chess_char_5_02_a", 5, kit_5_02_titi,   "skchr_titi_3"   },
    { "char_1040_blaze2", "chess_char_5_03_a", 5, kit_5_03_blaze2, "skchr_blaze2_3" },
    { "char_171_bldsk",   "chess_char_5_04_a", 5, kit_5_04_bldsk,  "skchr_bldsk_1"  },
    { "char_4145_ulpia",  "chess_char_5_05_a", 5, kit_5_05_ulpia,  "skchr_ulpia_3"  },
    { "char_4010_etlchi", "chess_char_5_06_a", 5, kit_5_06_etlchi, "skchr_etlchi_3" },
    { "char_350_surtr",   "chess_char_5_07_a", 5, kit_5_07_surtr,  "skchr_surtr_3"  },
    { "char_4039_horn",   "chess_char_5_08_a", 5, kit_5_08_horn,   "skchr_horn_3"   },
    { "char_4134_cetsyr", "chess_char_5_09_a", 5, kit_5_09_cetsyr, "skchr_cetsyr_3" },
    { "char_358_lisa",    "chess_char_5_10_a", 5, kit_5_10_lisa,   "skchr_lisa_3"   },
    { "char_202_demkni",  "chess_char_5_11_a", 5, kit_5_11_demkni, "skchr_demkni_2" },
    { "char_2015_dusk",   "chess_char_5_12_a", 5, kit_5_12_dusk,   "skchr_dusk_1"   },
    { "char_1023_ghost2", "chess_char_5_13_a", 5, kit_5_13_ghost2, "skchr_ghost2_2" },
    { "char_1045_svash2", "chess_char_5_14_a", 5, kit_5_14_svash2, "skchr_svash2_2" },
    { "char_1039_thorn2", "chess_char_5_15_a", 5, kit_5_15_thorn2, "skchr_thorn2_2" },
    { "char_128_plosis",  "chess_char_5_16_a", 5, kit_5_16_plosis, "skchr_plosis_2" },
    { "char_264_f12yin",  "chess_char_5_17_a", 5, kit_5_17_f12yin, "skchr_f12yin_2" },
    { "char_1026_gvial2", "chess_char_5_18_a", 5, kit_5_18_gvial2, "skchr_gvial2_2" },
    { "char_4064_mlynar", "chess_char_5_19_a", 5, kit_5_19_mlynar, "skchr_mlynar_3" },
    { "char_291_aglina",  "chess_char_5_20_a", 5, kit_5_20_aglina, "skchr_aglina_3" },
    { "char_341_sntlla",  "chess_char_5_21_a", 5, kit_5_21_sntlla, "skchr_sntlla_2" },
    { "char_4146_nymph",  "chess_char_5_22_a", 5, kit_5_22_nymph,  "skchr_nymph_2"  },
    { "char_4196_reckpr", "chess_char_5_23_a", 5, kit_5_23_reckpr, "skchr_reckpr_2" },
};

static void t5_reset_battle(const ShBattle *b, const ShKitRuntime *rt) {
    for (int32_t i = 0; i < T5_AUX_CAP; i++) {
        if (g_t5_aux[i].in_use && ((b && g_t5_aux[i].battle == b) || (rt && g_t5_aux[i].rt == rt))) {
            g_t5_aux[i].in_use = false;
        }
    }
}

SH_API void sh_opkits_register_tier5(ShOpKitRegistry *reg) {
    sh_kit_register_reset_cb(t5_reset_battle);
    sh_opkit_register_batch(reg, k_tier5_entries, 23);
}
