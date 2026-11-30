/* src/core/kits/kits_tier3_4.c — Complete 1:1 Pure-C23 Port of All 47 Tier 3 & Tier 4 Operator Kits
 *
 * Tier 3 (21 operators): chess_char_3_01 .. chess_char_3_21
 * Tier 4 (26 operators): chess_char_4_01 .. chess_char_4_26
 *
 * Zero-per-tick-malloc, deterministic IEEE-754 implementation built directly on
 * sh_kits_shared.h (ShKitRuntime, ShOpKitRegistry, ShOpKitCtx, ShSkillRuntime,
 * ShHookBus, ShTokenManager).
 */

#include "stronghold/sh_kits_shared.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define K_ETAG_SARKAZ (UINT32_C(1) << 8)

extern bool sh_csys_unit_has_enemy_tag(const ShBattle *b, int32_t slot, uint32_t tag_bit);

/* =========================================================================
 * Common Constants & Relative Range Grids
 * ========================================================================= */

#define K_AUX_CAP        64
#define K_AUX_ID_CAP     32
#define K_AUX_DOT_CAP    16
#define K_RANGE_BK_CAP   64
#define K_MOTE_CAP       8
#define K_DRONE_CAP      4
#define K_COLLIDE_R      0.6
#define K_AROUND_R       1.5
#define K_MOTE_GAP       0.5
#define K_BILLRO_RAMP    20.0
#define K_BILLRO_MAX_STK 5

/* Swire2 S2 champagne bomb placement grid (x-6: 9 tiles) */
static const int32_t K_GRID_SWIRE2_X6[18] = {
     2, 0,  1, 0,  0, -2,  0, -1,  0, 0,  0, 1,  0, 2, -1, 0, -2, 0
};

/* Diamond x-1 (13 tiles) */
static const int32_t K_GRID_X1[26] = {
     2, 0,
     1, -1,  1, 0,  1, 1,
     0, -2,  0, -1,  0, 0,  0, 1,  0, 2,
    -1, -1, -1, 0, -1, 1,
    -2, 0
};

/* Extended diamond x-2 (25 tiles) */
static const int32_t K_GRID_X2[50] = {
     3, 0,
     2, -1,  2, 0,  2, 1,
     1, -2,  1, -1,  1, 0,  1, 1,  1, 2,
     0, -3,  0, -2,  0, -1,  0, 0,  0, 1,  0, 2,  0, 3,
    -1, -2, -1, -1, -1, 0, -1, 1, -1, 2,
    -2, -1, -2, 0, -2, 1,
    -3, 0
};
static const int32_t K_GRID_X2_21[42] = {
     2, -1,  2, 0,  2, 1,
     1, -2,  1, -1,  1, 0,  1, 1,  1, 2,
     0, -2,  0, -1,  0, 0,  0, 1,  0, 2,
    -1, -2, -1, -1, -1, 0, -1, 1, -1, 2,
    -2, -1, -2, 0, -2, 1
};

/* Front single tile (Hoshiguma S3 saw) */
static const int32_t K_GRID_FRONT1[2] = { 0, 1 };

/* Self + front (SilverAsh S2 / Flametail S2 fallback) */
static const int32_t K_GRID_SELF_FRONT[4] = { 0, 0, 0, 1 };

/* Pinecone S2 shortened range (3 tiles ahead + self) */
static const int32_t K_GRID_PINE_SHORT[8] = {
    -1, 1,  0, 0,  0, 1,  1, 1
};

/* SilverAsh S3 / Mostima S3 wide wedge range (16 tiles: 3-10 / Truesilver Slash) */
static const int32_t K_GRID_TRUESILVER[32] = {
     3, 0,
     2, 0,  2, 1,
     1, 0,  1, 1,  1, 2,
     0, 0,  0, 1,  0, 2,  0, 3,
    -1, 0, -1, 1, -1, 2,
    -2, 0, -2, 1,
    -3, 0
};

/* Fartooth S3 infinite straight line (21 tiles ahead along facing) */
static const int32_t K_GRID_FARTOOTH_LINE[42] = {
    0, 0,  0, 1,  0, 2,  0, 3,  0, 4,  0, 5,  0, 6,
    0, 7,  0, 8,  0, 9,  0, 10, 0, 11, 0, 12, 0, 13,
    0, 14, 0, 15, 0, 16, 0, 17, 0, 18, 0, 19, 0, 20
};

static const int32_t K_GRID_MOSTMA_S3[36] = {
     2, 0,  2, 1,  2, 2,
     1, 0,  1, 1,  1, 2,  1, 3,
     0, 0,  0, 1,  0, 2,  0, 3,
    -1, 0, -1, 1, -1, 2, -1, 3,
    -2, 0, -2, 1, -2, 2
};
static const int32_t K_GRID_MIZUKI_S3[38] = {
     2, -1,  2, 0,  2, 1,
     1, -1,  1, 0,  1, 1,  1, 2,
     0, -1,  0, 0,  0, 1,  0, 2,  0, 3,
    -1, -1, -1, 0, -1, 1, -1, 2,
    -2, -1, -2, 0, -2, 1
};
static const int32_t K_GRID_GLADY_S2[20] = {
     1, 1,  1, 2,  1, 3,
     0, 0,  0, 1,  0, 2,  0, 3,
    -1, 1, -1, 2, -1, 3
};
static const int32_t K_GRID_LIONHD_S2[24] = {
     1, 0,  1, 1,  1, 2,  1, 3,
     0, 0,  0, 1,  0, 2,  0, 3,
    -1, 0, -1, 1, -1, 2, -1, 3
};
static const int32_t K_GRID_VULPIS_S2[16] = {
     1, 0,  1, 1,
     0, 0,  0, 1,  0, 2,  0, 3,
    -1, 0, -1, 1
};
static const int32_t K_GRID_MINT_S1[42] = {
     2, -1,  2, 0,  2, 1,
     1, -2,  1, -1,  1, 0,  1, 1,  1, 2,
     0, -2,  0, -1,  0, 0,  0, 1,  0, 2,
    -1, -2, -1, -1, -1, 0, -1, 1, -1, 2,
    -2, -1, -2, 0, -2, 1
};
static const int32_t K_GRID_PLOSIS_S2[30] = {
    -1, 0, -1, 1, -1, 2, -1, 3, -1, 4,
     0, 0,  0, 1,  0, 2,  0, 3,  0, 4,
     1, 0,  1, 1,  1, 2,  1, 3,  1, 4
};
static const int32_t K_GRID_GVIAL2_S2[14] = {
     1, 0,  1, 1,
     0, 0,  0, 1,  0, 2,
    -1, 0, -1, 1
};

static void k_set_trig_range(ShSkillRuntime *sk, const int32_t *rc, int32_t cnt) {
    if (!sk || !rc || cnt <= 0) return;
    int32_t n = cnt > SH_MAX_RANGE_CELLS ? SH_MAX_RANGE_CELLS : cnt;
    sk->has_range_override = true;
    sk->range_override_count = n;
    for (int32_t i = 0; i < n * 2; i++) sk->range_override_rc[i] = (int8_t)rc[i];
}

/* =========================================================================
 * Zero-Malloc Per-Unit Auxiliary & Range-Swap Pools
 * ========================================================================= */

typedef struct KitDotEntry {
    bool active;
    int32_t target_slot;
    int32_t target_id;
    int32_t src_slot;
    double time_left;
    double interval;
    double acc;
    double amount;
    ShDmgType dmg_type;
    bool lose_hp;
} KitDotEntry;

typedef struct KitAuxSlot {
    bool used;
    const ShKitRuntime *rt;
    const ShBattle *battle;
    int32_t unit_slot;
    int32_t unit_id;
    int32_t deploy_seq;
    int32_t last_tick;

    /* Generic ID/timestamp mark list (Ines woven/victims, Aroma bubbled/floating,
     * Vulpis hunt, Mostima S2 locked, Gnosis S3 frozen, Billro S3 marked) */
    int32_t ids[K_AUX_ID_CAP];
    double times[K_AUX_ID_CAP];
    int32_t id_count;

    /* Secondary ID list (e.g. Ines atk_victims or aspd_victims) */
    int32_t ids2[K_AUX_ID_CAP];
    int32_t id2_count;

    /* Tile bitset (e.g. Ines lingering shadow sentry tiles) */
    bool has_tile_bits;
    uint64_t tile_bits[(SH_TILES + 63) / 64];

    /* Kjera released drones */
    int32_t drone_count;
    int32_t drone_lock_slot[K_DRONE_CAP];
    int32_t drone_lock_id[K_DRONE_CAP];
    double drone_scale[K_DRONE_CAP];
    double drone_cd;
    bool drone_active;
    bool drone_restart;

    /* Cetsyr orbiting motes */
    double mote_ready_at[K_MOTE_CAP];
    int32_t mote_count;

    /* Swire2 S2 champagne bombs (up to 12 tiles in x-6) */
    int16_t bomb_r[12];
    int16_t bomb_c[12];
    double bomb_at[12];
    int32_t bomb_count;

    /* Managed DoT / deferred HP-loss entries */
    KitDotEntry dots[K_AUX_DOT_CAP];
} KitAuxSlot;

typedef struct KitRangeBackup {
    bool active;
    const ShKitRuntime *rt;
    const ShBattle *battle;
    int32_t unit_slot;
    int32_t unit_id;
    int32_t last_tick;
    int8_t rel_range_rc[SH_MAX_RANGE_CELLS * 2];
    int16_t rel_range_count;
} KitRangeBackup;

static KitAuxSlot g_aux_pool[K_AUX_CAP];
static KitRangeBackup g_range_bk[K_RANGE_BK_CAP];

static KitAuxSlot *k_aux_get(const ShKitRuntime *rt, int32_t unit_slot, bool create) {
    if (!rt || unit_slot < 0 || unit_slot >= SH_MAX_UNITS) return NULL;
    const ShBattle *b = rt->battle;
    int32_t cur_tick = b ? b->tick_count : 0;
    int32_t cur_uid = (b && unit_slot < b->unit_count) ? b->units[unit_slot].id : -1;
    int32_t free_idx = -1;
    int32_t stale_idx = -1;
    for (int32_t i = 0; i < K_AUX_CAP; i++) {
        if (g_aux_pool[i].used) {
            if (g_aux_pool[i].rt == rt && g_aux_pool[i].unit_slot == unit_slot) {
                bool stale = (b != NULL && (g_aux_pool[i].battle != b ||
                                            cur_tick < g_aux_pool[i].last_tick ||
                                            (cur_tick == 0 && g_aux_pool[i].last_tick > 0) ||
                                            (cur_uid >= 0 && g_aux_pool[i].unit_id != cur_uid)));
                if (stale) {
                    if (!create) {
                        g_aux_pool[i].used = false;
                        return NULL;
                    }
                    KitAuxSlot *ax = &g_aux_pool[i];
                    memset(ax, 0, sizeof(*ax));
                    ax->used = true;
                    ax->rt = rt;
                    ax->battle = b;
                    ax->unit_slot = unit_slot;
                    ax->last_tick = cur_tick;
                    if (b && unit_slot < b->unit_count) {
                        ax->unit_id = b->units[unit_slot].id;
                        ax->deploy_seq = b->units[unit_slot].deploy_seq;
                    }
                    return ax;
                }
                g_aux_pool[i].last_tick = cur_tick;
                return &g_aux_pool[i];
            }
            if (stale_idx < 0 && (g_aux_pool[i].rt != rt || (b != NULL && g_aux_pool[i].battle != b))) {
                stale_idx = i;
            }
        } else if (free_idx < 0) {
            free_idx = i;
        }
    }
    if (!create) return NULL;
    int32_t pick = free_idx >= 0 ? free_idx : (stale_idx >= 0 ? stale_idx : (unit_slot % K_AUX_CAP));
    KitAuxSlot *ax = &g_aux_pool[pick];
    memset(ax, 0, sizeof(*ax));
    ax->used = true;
    ax->rt = rt;
    ax->battle = b;
    ax->unit_slot = unit_slot;
    ax->last_tick = cur_tick;
    if (b && unit_slot < b->unit_count) {
        ax->unit_id = b->units[unit_slot].id;
        ax->deploy_seq = b->units[unit_slot].deploy_seq;
    }
    return ax;
}

static bool k_aux_has_id(const KitAuxSlot *ax, int32_t id) {
    if (!ax) return false;
    for (int32_t i = 0; i < ax->id_count; i++) {
        if (ax->ids[i] == id) return true;
    }
    return false;
}

static int32_t k_aux_find_id(const KitAuxSlot *ax, int32_t id) {
    if (!ax) return -1;
    for (int32_t i = 0; i < ax->id_count; i++) {
        if (ax->ids[i] == id) return i;
    }
    return -1;
}

static void k_aux_add_id(KitAuxSlot *ax, int32_t id, double t) {
    if (!ax) return;
    int32_t idx = k_aux_find_id(ax, id);
    if (idx >= 0) {
        ax->times[idx] = t;
        return;
    }
    if (ax->id_count < K_AUX_ID_CAP) {
        ax->ids[ax->id_count] = id;
        ax->times[ax->id_count] = t;
        ax->id_count++;
    }
}

static void k_aux_add_id2(KitAuxSlot *ax, int32_t id) {
    if (!ax) return;
    for (int32_t i = 0; i < ax->id2_count; i++) {
        if (ax->ids2[i] == id) return;
    }
    if (ax->id2_count < K_AUX_ID_CAP) {
        ax->ids2[ax->id2_count++] = id;
    }
}

static void k_aux_add_dot(KitAuxSlot *ax, int32_t target_slot, int32_t target_id,
                          int32_t src_slot, double duration, double interval,
                          double amount, ShDmgType dtype, bool lose_hp, bool replace_existing) {
    if (!ax || !(duration > 0.0) || !(amount > 0.0)) return;
    int32_t slot = -1;
    if (replace_existing) {
        for (int32_t i = 0; i < K_AUX_DOT_CAP; i++) {
            if (ax->dots[i].active && ax->dots[i].target_id == target_id) {
                slot = i;
                break;
            }
        }
    }
    if (slot < 0) {
        for (int32_t i = 0; i < K_AUX_DOT_CAP; i++) {
            if (!ax->dots[i].active) { slot = i; break; }
        }
    }
    if (slot < 0) slot = 0;
    KitDotEntry *d = &ax->dots[slot];
    bool keeping_acc = replace_existing && d->active && d->target_id == target_id;
    d->active = true;
    d->target_slot = target_slot;
    d->target_id = target_id;
    d->src_slot = src_slot;
    d->time_left = duration + 1e-6;
    d->interval = interval > SH_TICK ? interval : SH_TICK;
    if (!keeping_acc) d->acc = 0.0;
    d->amount = amount;
    d->dmg_type = dtype;
    d->lose_hp = lose_hp;
}

static void k_aux_tick_dots(KitAuxSlot *ax, ShBattle *b, double dt) {
    if (!ax || !b) return;
    for (int32_t i = 0; i < K_AUX_DOT_CAP; i++) {
        KitDotEntry *d = &ax->dots[i];
        if (!d->active) continue;
        if (d->target_slot < 0 || d->target_slot >= b->unit_count) {
            d->active = false;
            continue;
        }
        ShUnit *tgt = &b->units[d->target_slot];
        if (!tgt->alive || tgt->id != d->target_id) {
            d->active = false;
            continue;
        }
        d->acc += dt;
        int32_t guard = 0;
        while (d->acc + 1e-9 >= d->interval && d->time_left > 1e-9 && guard++ < 8) {
            d->acc -= d->interval;
            if (d->lose_hp) {
                sh_deal_hp_lose(b, d->src_slot, d->target_slot, d->amount);
            } else {
                ShKitDmgOpts opts;
                sh_kit_dmg_opts_default(&opts, d->dmg_type, 1.0);
                opts.flat_amount = d->amount;
                opts.is_skill = true;
                opts.is_dot = true;
                sh_kit_deal_damage(b, d->src_slot, d->target_slot, &opts);
            }
            if (!tgt->alive) { d->active = false; break; }
        }
        d->time_left -= dt;
        if (d->time_left <= 1e-9) d->active = false;
    }
}

static void k_range_push(const ShKitRuntime *rt, ShBattle *b, ShUnit *u,
                         const int32_t *rel_rc, int32_t rel_count) {
    if (!rt || !b || !u || !rel_rc || rel_count <= 0 || u->ally_idx < 0 || !b->ally_ranges) return;
    ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    KitRangeBackup *bk = NULL;
    int32_t free_idx = -1;
    for (int32_t i = 0; i < K_RANGE_BK_CAP; i++) {
        KitRangeBackup *e = &g_range_bk[i];
        if (e->active) {
            bool stale = (e->battle != b) || (b->tick_count < e->last_tick) ||
                         (b->tick_count == 0 && e->last_tick > 0) ||
                         (e->unit_slot == u->slot && e->unit_id != u->id);
            if (e->rt == rt && e->unit_slot == u->slot) {
                if (stale) {
                    e->active = false;
                    if (free_idx < 0) free_idx = i;
                } else {
                    bk = e;
                    break;
                }
            } else if (stale && free_idx < 0) {
                free_idx = i;
            }
        } else if (free_idx < 0) {
            free_idx = i;
        }
    }
    if (!bk) {
        int32_t idx = free_idx >= 0 ? free_idx : (u->slot % K_RANGE_BK_CAP);
        bk = &g_range_bk[idx];
        bk->active = true;
        bk->rt = rt;
        bk->battle = b;
        bk->unit_slot = u->slot;
        bk->unit_id = u->id;
        bk->last_tick = b->tick_count;
        bk->rel_range_count = ar->rel_range_count;
        memcpy(bk->rel_range_rc, ar->rel_range_rc, sizeof(bk->rel_range_rc));
    } else {
        bk->last_tick = b->tick_count;
    }
    int32_t cnt = rel_count > SH_MAX_RANGE_CELLS ? SH_MAX_RANGE_CELLS : rel_count;
    ar->rel_range_count = (int16_t)cnt;
    for (int32_t i = 0; i < cnt * 2; i++) {
        ar->rel_range_rc[i] = (int8_t)rel_rc[i];
    }
    sh_unit_refresh_range(b, u);
}

static void k_range_pop(const ShKitRuntime *rt, ShBattle *b, ShUnit *u) {
    if (!rt || !b || !u || u->ally_idx < 0 || !b->ally_ranges) return;
    for (int32_t i = 0; i < K_RANGE_BK_CAP; i++) {
        KitRangeBackup *e = &g_range_bk[i];
        if (e->active && e->rt == rt && e->battle == b && e->unit_slot == u->slot &&
            e->unit_id == u->id && b->tick_count >= e->last_tick) {
            ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
            ar->rel_range_count = e->rel_range_count;
            memcpy(ar->rel_range_rc, e->rel_range_rc, sizeof(ar->rel_range_rc));
            e->active = false;
            sh_unit_refresh_range(b, u);
            return;
        }
    }
}

/* =========================================================================
 * General Utility Helpers
 * ========================================================================= */

static inline bool k_valid(const ShBattle *b, int32_t slot) {
    return b != NULL && slot >= 0 && slot < b->unit_count;
}

static inline ShAttackProfile *k_prof_mut(ShBattle *b, const ShUnit *u) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges) return NULL;
    return &b->ally_ranges[u->ally_idx].profile;
}

static inline ShUnitBase *k_base_mut(ShBattle *b, const ShUnit *u) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges) return NULL;
    return &b->ally_ranges[u->ally_idx].base;
}

static inline double k_hp_ratio(const ShBattle *b, ShUnit *u) {
    if (!b || !u) return 1.0;
    const ShUnitStats *s = sh_unit_stats_fast(b, u);
    return s->max_hp > 0.0 ? (u->hp / s->max_hp) : 1.0;
}

static inline double k_bat_flat(const ShBattle *b, const ShUnit *u, double delta) {
    const ShUnitBase *ub = sh_unit_base_ro(b, u);
    double base_bat = (ub && ub->bat > 0.0) ? ub->bat : 1.0;
    return sh_kit_bat_mod(delta, base_bat, false);
}

static inline bool k_is_charged(const ShSkillRuntime *sk) {
    return sk && sk->max_charges > 1 && (sk->charges + 1 >= sk->max_charges);
}

static uint32_t k_on(ShKitRuntime *rt, int32_t unit_slot, ShHookEvent ev,
                     ShHookFn fn, void *user_ctx, int32_t priority) {
    if (!rt || !rt->bus) return 0u;
    uint32_t h = sh_hooks_on(rt->bus, ev, fn, user_ctx, priority, unit_slot, false);
    ShAllyKitData *ad = sh_kit_ally_data(rt, unit_slot);
    if (ad && h != 0u && ad->hook_count < SH_OPKIT_MAX_HOOKS) {
        ad->hook_handles[ad->hook_count++] = h;
    }
    return h;
}

static double k_sbb(const ShOpKitCtx *ctx, const char *key, double fb) {
    if (!ctx || !ctx->skill_bb) return fb;
    double v = sh_kit_bb_lookup(ctx->skill_bb, key, fb);
    if (fb > 0.0 && key && strcmp(key, "duration") == 0 && !(v > 0.0)) return fb;
    return v;
}

static double k_tbb(const ShOpKitCtx *ctx, int32_t idx, const char *key, double fb) {
    if (!ctx || idx < 0 || idx >= ctx->talent_bb_count || !ctx->talent_bb[idx]) return fb;
    return sh_kit_bb_lookup(ctx->talent_bb[idx], key, fb);
}

static double k_trbb(const ShOpKitCtx *ctx, const char *key, double fb) {
    if (!ctx || !ctx->trait_bb) return fb;
    return sh_kit_bb_lookup(ctx->trait_bb, key, fb);
}

static double k_mbb(const ShOpKitCtx *ctx, const char *key, double fb) {
    if (!ctx || !ctx->module_bb) return fb;
    return sh_kit_bb_lookup(ctx->module_bb, key, fb);
}

static bool k_sel(const ShOpKitCtx *ctx, const char *skill_id) {
    if (!ctx || !skill_id || !skill_id[0]) return false;
    return ctx->skill_id && strcmp(ctx->skill_id, skill_id) == 0;
}

static bool k_mod_is(const ShOpKitCtx *ctx, const char *mod_id) {
    if (!ctx || !mod_id || !mod_id[0]) return false;
    return ctx->module_id && strcmp(ctx->module_id, mod_id) == 0;
}

static ShUnit *k_unit_by_id(ShBattle *b, int32_t uid) {
    if (!b || uid <= 0) return NULL;
    for (int32_t i = 0; i < b->unit_count; i++) {
        if (b->units[i].id == uid) return &b->units[i];
    }
    return NULL;
}

static bool k_unit_in_range_bits(const ShUnit *u, const uint64_t *bits) {
    if (!u || !u->alive || u->hidden || !bits) return false;
    if (u->side == SH_SIDE_ALLY) {
        if (!sh_grid_in_bounds(u->tile_r, u->tile_c)) return false;
        int32_t k = u->tile_r * SH_COLS + u->tile_c;
        return (bits[k >> 6] & (UINT64_C(1) << (k & 63))) != 0u;
    }
    if (u->hit_area.active) {
        int32_t keys[32];
        int32_t n = sh_body_keys(u, keys, 32);
        for (int32_t i = 0; i < n; i++) {
            int32_t k = keys[i];
            if (k >= 0 && k < SH_TILES && (bits[k >> 6] & (UINT64_C(1) << (k & 63)))) return true;
        }
        return false;
    }
    int32_t r = sh_js_round_i32(u->y);
    int32_t c = sh_js_round_i32(u->x);
    if (!sh_grid_in_bounds(r, c)) return false;
    int32_t k = r * SH_COLS + c;
    return (bits[k >> 6] & (UINT64_C(1) << (k & 63))) != 0u;
}

static bool k_in_unit_range(const ShBattle *b, const ShUnit *src, const ShUnit *tgt) {
    if (!b || !src || !tgt || src->ally_idx < 0 || !b->ally_ranges) return false;
    return k_unit_in_range_bits(tgt, b->ally_ranges[src->ally_idx].range_key_bits);
}

static void k_res_cut_fill(ShKitBuffSpec *spec, double mr) {
    if (!spec || fabs(mr) <= 1e-12) return;
    if (fabs(mr) < 1.0) {
        double m = 1.0 + mr;
        spec->res_mul = m > 0.0 ? m : 1e-9;
    } else {
        spec->res_flat = mr;
    }
}

static void k_apply_strongest_res(ShBattle *b, int32_t dst_slot, int32_t src_slot,
                                  const char *key, double dur, double mr) {
    if (!k_valid(b, dst_slot) || fabs(mr) <= 1e-12) return;
    ShKitBuffSpec sp;
    memset(&sp, 0, sizeof(sp));
    k_res_cut_fill(&sp, mr);
    sp.value = fabs(mr);
    ShBuff bf;
    sh_kit_buff_spec_to_buff(&sp, key, dur, src_slot, &bf);
    sh_unit_apply_strongest(b, &b->units[dst_slot], &bf);
}

static bool k_is_normal_enemy(const ShBattle *b, const ShUnit *e) {
    if (!b || !e || e->side != SH_SIDE_ENEMY) return false;
    return !sh_kit_is_elite_or_boss(b, e);
}

static bool k_char_in_list(const char *cid, const char *const *list, int32_t n) {
    if (!cid || !cid[0]) return false;
    for (int32_t i = 0; i < n; i++) {
        if (strcmp(cid, list[i]) == 0) return true;
    }
    return false;
}

static bool k_is_abyssal(const ShKitRuntime *rt, int32_t slot) {
    static const char *const k_list[] = {
        "char_263_skadi", "char_143_ghost", "char_218_cuttle",
        "char_474_glady", "char_1023_ghost2", "char_4145_ulpia"
    };
    if (!rt || slot < 0 || slot >= SH_MAX_UNITS) return false;
    return k_char_in_list(rt->states[slot].char_id, k_list, (int32_t)(sizeof(k_list) / sizeof(k_list[0])));
}

static bool k_is_laterano(const ShKitRuntime *rt, int32_t slot) {
    static const char *const k_list[] = {
        "char_103_angel", "char_213_mostma", "char_279_excu", "char_1032_excu2",
        "char_4036_forcer", "char_332_archet", "char_4194_rmixer", "char_4193_lemuen",
        "char_1041_angel2", "char_498_inside", "char_494_vendla"
    };
    if (!rt || slot < 0 || slot >= SH_MAX_UNITS) return false;
    return k_char_in_list(rt->states[slot].char_id, k_list, (int32_t)(sizeof(k_list) / sizeof(k_list[0])));
}

static bool k_is_kazimierz(const ShKitRuntime *rt, int32_t slot) {
    static const char *const k_list[] = {
        "char_420_flamtl", "char_430_fartth", "char_423_blemsh", "char_496_wildmn",
        "char_431_ashlok", "char_1014_nearl2", "char_4064_mlynar", "char_126_shotst",
        "char_148_nearl", "char_241_panda"
    };
    if (!rt || slot < 0 || slot >= SH_MAX_UNITS) return false;
    return k_char_in_list(rt->states[slot].char_id, k_list, (int32_t)(sizeof(k_list) / sizeof(k_list[0])));
}

static bool k_is_kjerag(const ShKitRuntime *rt, int32_t slot) {
    static const char *const k_list[] = {
        "char_172_svrash", "char_173_slchan", "char_174_slbell", "char_199_yak",
        "char_206_gnosis", "char_4013_kjera", "char_1045_svash2", "char_1046_sbell2"
    };
    if (!rt || slot < 0 || slot >= SH_MAX_UNITS) return false;
    return k_char_in_list(rt->states[slot].char_id, k_list, (int32_t)(sizeof(k_list) / sizeof(k_list[0])));
}

static bool k_is_caster_unit(const ShBattle *b, const ShKitRuntime *rt, const ShUnit *u) {
    if (!b || !u || u->kind != SH_KIND_OP) return false;
    if (rt && u->slot >= 0 && u->slot < SH_MAX_UNITS) {
        ShSubProf sp = rt->states[u->slot].subprof;
        if (sp == SH_SUBPROF_CHAIN || sp == SH_SUBPROF_DRONE || sp == SH_SUBPROF_MYSTIC) return true;
        const char *cid = rt->states[u->slot].char_id;
        if (cid[0]) {
            static const char *const k_casters[] = {
                "char_213_mostma", "char_388_mint", "char_4054_malist", "char_4013_kjera",
                "char_344_beewax", "char_446_aroma", "char_373_lionhd", "char_426_billro",
                "char_306_leizi", "char_253_greyy", "char_469_indigo", "char_4040_rockr",
                "char_4051_akkord", "char_472_pasngr", "char_2015_dusk", "char_1038_whitw2",
                "char_4146_nymph", "char_1040_blaze2", "char_1046_sbell2", "char_1047_halo2"
            };
            if (k_char_in_list(cid, k_casters, (int32_t)(sizeof(k_casters) / sizeof(k_casters[0])))) return true;
        }
    }
    const ShAttackProfile *p = sh_unit_profile_ro(b, u);
    return p != NULL && !u->ground && p->dmg_type == SH_DMG_ARTS && !p->is_heal;
}

static bool k_is_sniper_unit(const ShBattle *b, const ShKitRuntime *rt, const ShUnit *u) {
    if (!b || !u || u->kind != SH_KIND_OP) return false;
    if (rt && u->slot >= 0 && u->slot < SH_MAX_UNITS) {
        ShSubProf sp = rt->states[u->slot].subprof;
        if (sp == SH_SUBPROF_BOOMERANG) return true;
        const char *cid = rt->states[u->slot].char_id;
        if (cid[0]) {
            static const char *const k_snipers[] = {
                "char_103_angel", "char_440_pinecn", "char_4211_snhunt", "char_126_shotst",
                "char_332_archet", "char_1021_kroos2", "char_430_fartth", "char_498_inside",
                "char_145_prove", "char_4100_caper", "char_279_excu", "char_4193_lemuen",
                "char_391_rosmon", "char_1041_angel2"
            };
            if (k_char_in_list(cid, k_snipers, (int32_t)(sizeof(k_snipers) / sizeof(k_snipers[0])))) return true;
        }
    }
    const ShAttackProfile *p = sh_unit_profile_ro(b, u);
    return p != NULL && !u->ground && p->dmg_type == SH_DMG_PHYS && !p->is_heal;
}

static bool k_is_tank_unit(const ShBattle *b, const ShKitRuntime *rt, const ShUnit *u) {
    if (!b || !u || u->kind != SH_KIND_OP) return false;
    if (rt && u->slot >= 0 && u->slot < SH_MAX_UNITS) {
        if (rt->states[u->slot].subprof == SH_SUBPROF_FORTRESS) return true;
        const char *cid = rt->states[u->slot].char_id;
        if (cid[0]) {
            static const char *const k_tanks[] = {
                "char_136_hsguma", "char_311_mudrok", "char_423_blemsh", "char_150_snakek",
                "char_4148_philae", "char_4194_rmixer", "char_199_yak", "char_196_sunbr",
                "char_107_liskam", "char_381_bubble", "char_431_ashlok", "char_202_demkni",
                "char_4039_horn", "char_2026_yu"
            };
            if (k_char_in_list(cid, k_tanks, (int32_t)(sizeof(k_tanks) / sizeof(k_tanks[0])))) return true;
        }
    }
    const ShUnitBase *ub = sh_unit_base_ro(b, u);
    return u->ground && ub != NULL && ub->block_cnt >= 3.0;
}

static bool k_is_pioneer_unit(const ShBattle *b, const ShKitRuntime *rt, const ShUnit *u) {
    if (!b || !u || u->kind != SH_KIND_OP) return false;
    if (rt && u->slot >= 0 && u->slot < SH_MAX_UNITS) {
        const char *cid = rt->states[u->slot].char_id;
        if (cid[0]) {
            static const char *const k_pioneers[] = {
                "char_222_bpipe", "char_4087_ines", "char_420_flamtl", "char_4026_vulpis",
                "char_427_vigil", "char_290_vigna", "char_102_texas", "char_496_wildmn",
                "char_249_mlyss"
            };
            if (k_char_in_list(cid, k_pioneers, (int32_t)(sizeof(k_pioneers) / sizeof(k_pioneers[0])))) return true;
        }
    }
    return false;
}

static void k_phalanx_set_guard(ShBattle *b, ShUnit *u, bool skill_on,
                                double guard_def, double guard_res,
                                double keep_def, double keep_res,
                                bool keep_full_guard) {
    ShAttackProfile *prof = k_prof_mut(b, u);
    double gdef = sh_kit_trait_bb(u, "def", guard_def);
    double gres = sh_kit_trait_bb(u, "magic_resistance", guard_res);
    if (!skill_on) {
        if (prof) {
            prof->no_attack = true;
            prof->all_in_range = false;
        }
        sh_kit_remove_buff_tag(b, u->slot, "phalanx:keep");
        ShKitBuffSpec sp;
        memset(&sp, 0, sizeof(sp));
        sp.def_pct = gdef;
        sp.res_flat = gres;
        sh_kit_add_buff(b, u->slot, u->slot, "trait:phalanxGuard", &sp);
    } else if (keep_full_guard) {
        if (prof) {
            prof->no_attack = true;
            prof->all_in_range = false;
        }
        sh_kit_remove_buff_tag(b, u->slot, "phalanx:keep");
        ShKitBuffSpec sp;
        memset(&sp, 0, sizeof(sp));
        sp.def_pct = gdef;
        sp.res_flat = gres;
        sh_kit_add_buff(b, u->slot, u->slot, "trait:phalanxGuard", &sp);
    } else {
        if (prof) {
            prof->no_attack = false;
            prof->all_in_range = true;
        }
        sh_kit_remove_buff_tag(b, u->slot, "trait:phalanxGuard");
        if (keep_def > 0.0 || keep_res > 0.0) {
            ShKitBuffSpec sp;
            memset(&sp, 0, sizeof(sp));
            sp.def_pct = keep_def;
            sp.res_flat = keep_res;
            sh_kit_add_buff(b, u->slot, u->slot, "phalanx:keep", &sp);
        }
    }
}

/* =========================================================================
 * TIER 3 OPERATOR KITS (21 Operators: chess_char_3_01 .. chess_char_3_21)
 * ========================================================================= */

/* ---- 3_01 能天使 (char_103_angel) ---- */
static void angel_bless_apply(ShBattle *b, ShOpKitState *st) {
    if (!b || !st || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    int32_t cands[SH_MAX_ALLIES];
    int32_t cn = 0;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t s = b->ally_slots[i];
        if (s == u->slot) continue;
        const ShUnit *a = &b->units[s];
        if (!sh_kit_unit_up(a) || a->kind != SH_KIND_OP || a->player_idx != u->player_idx) continue;
        if (sh_kit_has_buff(b, s, "talent:angel_bless_ally")) continue;
        cands[cn++] = s;
    }
    int32_t pick = sh_kit_pick_random_target(b, cands, cn);
    if (pick >= 0) {
        ShKitBuffSpec sp;
        memset(&sp, 0, sizeof(sp));
        sp.atk_pct = st->f[1];
        sp.hp_pct = st->f[2];
        sp.persist = true;
        sh_kit_add_buff(b, pick, u->slot, "talent:angel_bless_ally", &sp);
    }
}

static void angel_on_deploy(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->unit_slot != st->unit_slot) return;
    angel_bless_apply(b, st);
}

static void angel_sk_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (!st || !p) return;
    st->i[1] = p->multi_hit;
    st->f[4] = p->dmg_mul;
    p->multi_hit = st->i[0] > 0 ? st->i[0] : 5;
    p->dmg_mul = st->f[0] > 0.0 ? st->f[0] : 1.1;
}

static void angel_sk_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (!st || !p) return;
    p->multi_hit = st->i[1] > 0 ? st->i[1] : 1;
    p->dmg_mul = st->f[4] > 0.0 ? st->f[4] : 1.0;
}

static void angel_s1_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    ShOpKitState *st = (ShOpKitState *)user_data;
    if (!st) return;
    int32_t tgts[1];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, tgts) > 0) {
        int32_t extra = (st->i[0] > 1 ? st->i[0] : 3) - 1;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, st->f[0] > 0.0 ? st->f[0] : 1.45);
        o.is_attack = true;
        o.is_skill = true;
        for (int32_t k = 0; k < extra; k++) sh_kit_deal_damage(b, u->slot, tgts[0], &o);
    }
}

static bool kit_3_01_angel(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    double t0_aspd = k_tbb(ctx, 0, "attack_speed", 12.0);
    double t1_atk  = k_tbb(ctx, 1, "atk", 0.06);
    double t1_hp   = k_tbb(ctx, 1, "max_hp", 0.10);
    st->f[1] = t1_atk;
    st->f[2] = t1_hp;

    /* T0: Fast Magazine (+ASPD) */
    if (t0_aspd != 0.0) {
        ShKitBuffSpec sp;
        memset(&sp, 0, sizeof(sp));
        sp.aspd = t0_aspd;
        sp.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "talent:angel_mag", &sp);
    }
    /* T1: Angel's Blessing (self + random ally op on deploy) */
    {
        ShKitBuffSpec sp;
        memset(&sp, 0, sizeof(sp));
        sp.atk_pct = t1_atk;
        sp.hp_pct = t1_hp;
        sp.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "talent:angel_bless", &sp);
        k_on(ctx->rt, u->slot, SH_HOOK_DEPLOY, angel_on_deploy, st, 0);
        if (sh_kit_unit_up(u)) angel_bless_apply(b, st);
    }
    /* MAR-Y module trait: +ASPD while ground enemy in range */
    double tb_aspd = k_trbb(ctx, "attack_speed", 0.0);
    if (tb_aspd > 0.0) {
        ShTraitModSpec tm;
        memset(&tm, 0, sizeof(tm));
        tm.kind = SH_TRAIT_MOD_GROUND_ASPD;
        tm.value = tb_aspd;
        tm.count = (int32_t)fmax(1.0, floor(k_trbb(ctx, "cnt", 1.0)));
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }

    if (k_sel(ctx, "skchr_angel_1")) {
        st->f[0] = k_sbb(ctx, "atk_scale", 1.45);
        st->i[0] = (int32_t)fmax(1.0, floor(k_sbb(ctx, "times", 3.0)));
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                   k_sbb(ctx, "sp_cost", 4.0), k_sbb(ctx, "init_sp", 0.0),
                                   true, NULL, angel_s1_attack, st);
    } else if (k_sel(ctx, "skchr_angel_2")) {
        st->f[0] = k_sbb(ctx, "attack@atk_scale", 1.25);
        st->i[0] = (int32_t)fmax(1.0, floor(k_sbb(ctx, "attack@times", 4.0)));
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 35.0), k_sbb(ctx, "init_sp", 20.0),
                                    k_sbb(ctx, "duration", 15.0), NULL,
                                    angel_sk_start, angel_sk_end, NULL, st);
    } else {
        /* Default S3 Overloading Mode */
        st->f[0] = k_sbb(ctx, "attack@atk_scale", 1.1);
        st->i[0] = (int32_t)fmax(1.0, floor(k_sbb(ctx, "attack@times", 5.0)));
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.bat_pct = k_sbb(ctx, "base_attack_time", -0.22);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 30.0), k_sbb(ctx, "init_sp", 20.0),
                                    k_sbb(ctx, "duration", 15.0), &sb,
                                    angel_sk_start, angel_sk_end, NULL, st);
    }
    return true;
}

/* ---- 3_02 断崖 (char_294_ayer) ---- */
static void ayer_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (!st || !p) return;
    st->i[0] = (int32_t)p->dmg_type;
    st->f[2] = p->dmg_mul;
    p->dmg_type = SH_DMG_ARTS;
    p->dmg_mul = st->f[0] > 0.0 ? st->f[0] : 1.0;
}

static void ayer_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (!st || !p) return;
    p->dmg_type = (uint8_t)st->i[0];
    p->dmg_mul = st->f[2] > 0.0 ? st->f[2] : 1.0;
}

static void ayer_s2_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    ShOpKitState *st = (ShOpKitState *)user_data;
    if (!st || !sh_kit_unit_up(u)) return;
    double extra = st->f[1] > 0.0 ? st->f[1] : 1.0;
    int32_t seen[SH_MAX_ENEMIES];
    int32_t seen_n = 0;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t as = b->ally_slots[i];
        const ShUnit *a = &b->units[as];
        if (!sh_kit_unit_up(a) || a->kind == SH_KIND_DEVICE || a->blocking_count <= 0) continue;
        if (abs(a->tile_r - u->tile_r) > 1 || abs(a->tile_c - u->tile_c) > 1) continue;
        if (a->ally_idx < 0 || !b->ally_ranges) continue;
        const ShAllyRange *ar = &b->ally_ranges[a->ally_idx];
        for (int32_t k = 0; k < a->blocking_count; k++) {
            int32_t es = ar->blocking[k];
            if (!k_valid(b, es) || !b->units[es].alive) continue;
            bool dup = false;
            for (int32_t j = 0; j < seen_n; j++) if (seen[j] == es) { dup = true; break; }
            if (dup) continue;
            if (seen_n < SH_MAX_ENEMIES) seen[seen_n++] = es;
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, extra);
            o.is_skill = true;
            sh_kit_deal_damage(b, u->slot, es, &o);
        }
    }
}

static void ayer_s1_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    ShOpKitState *st = (ShOpKitState *)user_data;
    if (!st) return;
    int32_t mt = st->i[1] > 0 ? st->i[1] : 3;
    int32_t tgts[8];
    int32_t n = sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, mt > 8 ? 8 : mt, true, false, tgts);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, st->f[0] > 0.0 ? st->f[0] : 1.7);
    o.is_attack = true;
    o.is_skill = true;
    for (int32_t i = 0; i < n; i++) {
        sh_kit_deal_damage(b, u->slot, tgts[i], &o);
        if (st->f[1] > 0.0 && b->units[tgts[i]].alive) {
            sh_kit_apply_status(b, tgts[i], u->slot, SH_STATUS_SLUGGISH, st->f[1], 0.0);
        }
    }
}

static bool kit_3_02_ayer(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    /* T0: +ASPD aura to ops in 3x3 */
    double t0_aspd = k_tbb(ctx, 0, "attack_speed", 12.0);
    if (t0_aspd != 0.0) {
        ShKitAuraCfg ac;
        memset(&ac, 0, sizeof(ac));
        ac.key = "talent:ayer_aspd";
        ac.target_side = SH_SIDE_ALLY;
        ac.area = SH_AURA_AREA_CUSTOM;
        ac.rel_offsets = SH_KIT_GRID_NINE;
        ac.rel_count = 9;
        ac.interval = 0.2;
        ac.include_self = true;
        ac.ops_only = true;
        ac.spec.aspd = t0_aspd;
        sh_kit_register_aura(ctx->rt, u->slot, &ac);
    }
    /* Lord module arts rider */
    double mod_arts = k_trbb(ctx, "atk_scale_m", 0.0);
    if (mod_arts > 0.0) {
        sh_kit_install_lord_arts_addition(ctx->rt, u->slot, mod_arts);
    }

    if (k_sel(ctx, "skchr_ayer_1")) {
        st->f[0] = k_sbb(ctx, "atk_scale", 1.7);
        st->f[1] = k_sbb(ctx, "sluggish", 1.5);
        st->i[1] = (int32_t)fmax(1.0, floor(k_sbb(ctx, "max_target", 3.0)));
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                   k_sbb(ctx, "sp_cost", 6.0), k_sbb(ctx, "init_sp", 0.0),
                                   true, NULL, ayer_s1_attack, st);
    } else {
        st->f[0] = k_sbb(ctx, "attack@atk_scale", 1.0);
        st->f[1] = k_sbb(ctx, "atk_scale", 1.2);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                                         k_sbb(ctx, "sp_cost", 40.0), k_sbb(ctx, "init_sp", 15.0),
                                                         k_sbb(ctx, "duration", 25.0), NULL,
                                                         ayer_s2_start, ayer_s2_end, NULL, st);
        if (sk) sk->on_attack = ayer_s2_on_attack;
    }
    return true;
}

/* ---- 3_03 诗怀雅 (char_308_swire) ---- */
static bool swire_melee_filter(const ShBattle *b, const ShUnit *src, const ShUnit *target, void *user_ctx) {
    (void)b; (void)src; (void)user_ctx;
    return target != NULL && target->ground;
}

static bool swire_aura_mods(const ShBattle *b, const ShUnit *src, const ShUnit *target,
                            ShKitBuffSpec *out_spec, void *user_ctx) {
    (void)b; (void)target;
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    ShKitRuntime *rt = sh_kit_runtime_for_unit(src);
    bool on = rt && sh_kit_skill_active(rt, src->slot);
    double base_atk = st ? st->f[0] : 0.12;
    double scale = (on && st && st->f[1] > 0.0) ? st->f[1] : 1.0;
    memset(out_spec, 0, sizeof(*out_spec));
    out_spec->atk_pct = base_atk * scale;
    return out_spec->atk_pct != 0.0;
}

static void swire_sync_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk; (void)u;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) {
        if (st && st->i[0] >= 0 && st->i[0] < rt->aura_count && st->i[1] > 0) {
            ShKitAura *au = &rt->auras[st->i[0]];
            au->rel_count = 13;
            memcpy(au->rel_offsets, K_GRID_X1, sizeof(K_GRID_X1));
        }
        sh_kit_sync_auras(rt);
    }
}

static void swire_sync_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)u; (void)reason;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) {
        if (st && st->i[0] >= 0 && st->i[0] < rt->aura_count && st->i[1] > 0) {
            ShKitAura *au = &rt->auras[st->i[0]];
            au->rel_count = 9;
            memcpy(au->rel_offsets, SH_KIT_GRID_NINE, sizeof(SH_KIT_GRID_NINE));
        }
        sh_kit_sync_auras(rt);
    }
}

static bool kit_3_03_swire(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[0] = k_tbb(ctx, 0, "atk", 0.12);
    st->f[1] = k_sbb(ctx, "talent_scale", 2.0);
    st->i[1] = k_sbb(ctx, "talent_range_flag", 0.0) > 0.0 ? 1 : 0;

    ShKitAuraCfg ac;
    memset(&ac, 0, sizeof(ac));
    ac.key = "talent:swire_guide";
    ac.target_side = SH_SIDE_ALLY;
    ac.area = SH_AURA_AREA_CUSTOM;
    ac.rel_offsets = SH_KIT_GRID_NINE;
    ac.rel_count = 9;
    ac.interval = 0.2;
    ac.include_self = true;
    ac.filter_fn = swire_melee_filter;
    ac.mods_fn = swire_aura_mods;
    ac.user_ctx = st;
    st->i[0] = sh_kit_register_aura(ctx->rt, u->slot, &ac);

    if (k_sel(ctx, "skchr_swire_1")) {
        st->i[1] = 1;
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 30.0), k_sbb(ctx, "init_sp", 15.0),
                                    k_sbb(ctx, "duration", 20.0), NULL,
                                    swire_sync_start, swire_sync_end, NULL, st);
    } else {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 0.50);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                    k_sbb(ctx, "sp_cost", 35.0), k_sbb(ctx, "init_sp", 15.0),
                                    k_sbb(ctx, "duration", 25.0), &sb,
                                    swire_sync_start, swire_sync_end, NULL, st);
    }
    return true;
}

/* ---- 3_04 琳琅诗怀雅 (char_1033_swire2) ---- */
static void swire2_add_coins(ShOpKitState *st, int32_t delta) {
    if (!st || delta <= 0) return;
    int32_t cap = st->i[1] > 0 ? st->i[1] : 3;
    st->i[0] += delta;
    if (st->i[0] > cap) st->i[0] = cap;
}

static void swire2_on_deploy(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    (void)b;
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->unit_slot != st->unit_slot) return;
    st->i[0] = 0; /* coins */
    st->i[3] = 0; /* saveCount */
    if (st->i[2] != 3) {
        swire2_add_coins(st, (int32_t)fmax(1.0, floor(st->f[5])));
    }
}

static void swire2_on_skill_start(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    (void)b;
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->unit_slot != st->unit_slot) return;
    if (st->i[2] == 3) {
        swire2_add_coins(st, (int32_t)fmax(1.0, floor(st->f[5])));
    }
}

static void swire2_on_kill(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->source_slot != st->unit_slot || st->i[2] != 3) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt && sh_kit_skill_active(rt, st->unit_slot)) {
        swire2_add_coins(st, 1);
    }
}

static void swire2_on_fatal(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->unit_slot != st->unit_slot || hctx->prevented) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (u->player_idx < 0 || u->player_idx >= b->player_count) return;
    double base_cost = st->f[6] > 0.0 ? st->f[6] : 5.0;
    double mult = st->f[7] > 0.0 ? st->f[7] : 2.0;
    double cost = base_cost * sh_powi(mult, st->i[3]);
    if (b->players[u->player_idx].dp + 1e-9 < cost) return;
    b->players[u->player_idx].dp -= cost;
    st->i[3]++;
    hctx->prevented = true;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    double hr = st->f[8] > 0.0 ? st->f[8] : 0.7;
    u->hp = fmax(1.0, us->max_hp * hr);
}

static void swire2_on_merchant_pay(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->unit_slot != st->unit_slot || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    /* Check if player can actually afford the merchant cost (kits_shared deducts right after this hook) */
    int32_t pidx = u->player_idx;
    double cost = (isfinite(hctx->amount) && hctx->amount >= 0.0) ? hctx->amount : SH_MERCHANT_COST_DEFAULT;
    if (pidx >= 0 && pidx < b->player_count && !(hctx->cancel || hctx->prevented) &&
        b->players[pidx].dp + 1e-9 < cost) {
        return;
    }
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    /* MER-Y module stacking ATK */
    if (st->f[9] > 0.0) {
        ShKitBuffSpec mp;
        memset(&mp, 0, sizeof(mp));
        mp.atk_pct = st->f[9];
        mp.refresh = SH_REFRESH_STACK;
        mp.stacks = 1;
        mp.max_stacks = st->i[5] > 0 ? st->i[5] : 5;
        sh_kit_add_buff(b, u->slot, u->slot, "trait:swire2_module", &mp);
    }
    bool sk_on = (st->i[2] != 3) || (rt && sh_kit_skill_active(rt, u->slot));
    if (sk_on) {
        swire2_add_coins(st, (int32_t)fmax(1.0, floor(st->f[4])));
        if (st->f[3] > 0.0) {
            ShKitBuffSpec bp;
            memset(&bp, 0, sizeof(bp));
            bp.atk_pct = st->f[3];
            bp.refresh = SH_REFRESH_STACK;
            bp.stacks = 1;
            bp.max_stacks = st->i[4] > 0 ? st->i[4] : 8;
            sh_kit_add_buff(b, u->slot, u->slot, "talent:swire2_buyer", &bp);
        }
    }
}

static bool swire2_s2_try_throw(ShBattle *b, ShUnit *u, ShOpKitState *st, KitAuxSlot *ax) {
    if (!b || !u || !st || !ax || ax->bomb_count >= 12) return false;
    int32_t coin_cost = st->i[6] > 0 ? st->i[6] : 1;
    if (st->i[0] < coin_cost || b->time < st->f[11] - 1e-9) return false;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    if (us->flags & (SH_FLAG_STUN | SH_FLAG_FREEZE | SH_FLAG_SLEEP | SH_FLAG_DISARM)) return false;
    const ShGrid *g = sh_battle_grid_ro(b);
    int32_t free_r[16], free_c[16], fn = 0;
    for (int32_t i = 0; i < 9; i++) {
        int32_t rr = 0, rc = 0;
        sh_rotate_offset(K_GRID_SWIRE2_X6[i * 2], K_GRID_SWIRE2_X6[i * 2 + 1], (ShDir)u->dir, &rr, &rc);
        int32_t r = u->tile_r + rr, c = u->tile_c + rc;
        if (!g || !sh_grid_in_rect(g, r, c)) continue;
        if (b->occ[r * SH_COLS + c] >= 0) continue;
        bool reserved = false;
        for (int32_t ai = 0; ai < b->ally_count; ai++) {
            const ShUnit *au = &b->units[b->ally_slots[ai]];
            if (!au->removed && au->kind == SH_KIND_OP && au->tile_r == r && au->tile_c == c) {
                reserved = true;
                break;
            }
        }
        if (reserved) continue;
        if (!sh_grid_can_stand(g, r, c, false) || !sh_grid_ground_passable(g, r, c, true)) continue;
        bool has_bomb = false;
        for (int32_t bi = 0; bi < ax->bomb_count; bi++) {
            if (ax->bomb_r[bi] == r && ax->bomb_c[bi] == c) { has_bomb = true; break; }
        }
        if (has_bomb) continue;
        free_r[fn] = r; free_c[fn] = c; fn++;
    }
    if (fn <= 0) return false;
    int32_t pick_r = -1, pick_c = -1;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t en = sh_kit_enemies_in_range(b, u->slot, K_GRID_SWIRE2_X6, 9, false, true, false, foes, SH_MAX_ENEMIES);
    sh_kit_sort_targets(b, u->slot, foes, en, SH_SORT_NEAREST_GOAL);
    for (int32_t e = 0; e < en && pick_r < 0; e++) {
        int32_t er = sh_js_round_i32(b->units[foes[e]].y);
        int32_t ec = sh_js_round_i32(b->units[foes[e]].x);
        for (int32_t j = 0; j < fn; j++) {
            if (free_r[j] == er && free_c[j] == ec) { pick_r = er; pick_c = ec; break; }
        }
    }
    if (pick_r < 0) {
        int32_t ri = sh_rng_int(&b->rng, fn);
        pick_r = free_r[ri]; pick_c = free_c[ri];
    }
    ax->bomb_r[ax->bomb_count] = (int16_t)pick_r;
    ax->bomb_c[ax->bomb_count] = (int16_t)pick_c;
    ax->bomb_at[ax->bomb_count] = b->time;
    ax->bomb_count++;
    st->i[0] -= coin_cost;
    return true;
}

static void swire2_s2_before_attack(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!b || !hctx || !st || hctx->unit_slot != st->unit_slot || st->i[2] != 2) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    KitAuxSlot *ax = rt ? k_aux_get(rt, u->slot, true) : NULL;
    if (ax && swire2_s2_try_throw(b, u, st, ax)) {
        hctx->cancel = true;
        st->i[7] = 1;
    }
}

static void swire2_on_tick(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    (void)hctx;
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!sh_kit_unit_up(u)) {
        KitAuxSlot *ax = k_aux_get(rt, u->slot, false);
        if (ax) ax->bomb_count = 0;
        return;
    }

    int32_t coin_cost = st->i[6] > 0 ? st->i[6] : 1;
    if (st->i[2] == 1) {
        /* S1: spend coin to heal lowest-HP ally (<70%) in 3x3 (self included) */
        if (st->i[0] >= coin_cost && b->time >= st->f[11] - 1e-9 && st->f[0] > 0.0) {
            const ShUnitStats *us = sh_unit_stats_fast(b, u);
            int32_t best = -1;
            double best_r = 0.70;
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t as = b->ally_slots[i];
                ShUnit *a = &b->units[as];
                if (!sh_kit_unit_up(a) || a->kind == SH_KIND_DEVICE) continue;
                if (abs(a->tile_r - u->tile_r) > 1 || abs(a->tile_c - u->tile_c) > 1) continue;
                const ShUnitStats *as_s = sh_unit_stats_fast(b, a);
                if (a != u && (as_s->flags & SH_FLAG_NO_HEAL)) continue;
                if (a == u && (as_s->flags & SH_FLAG_HEAL_FREE)) continue;
                double r = k_hp_ratio(b, a);
                if (r < best_r - 1e-9) { best_r = r; best = as; }
            }
            if (best >= 0) {
                st->i[0] -= coin_cost;
                st->f[11] = b->time + us->interval;
                sh_kit_heal(b, u->slot, best, us->atk * st->f[0], false, 0.0, false);
            }
        }
    } else if (st->i[2] == 2 && rt) {
        /* S2: champagne bombs tracked directly in KitAuxSlot so damage credits Swire2
         * with full ATK/bond/item buffs, no 3-mine cap, single-target trigger, 2x hits after 5s. */
        KitAuxSlot *ax = k_aux_get(rt, u->slot, true);
        if (ax) {
            /* 1. Detonate any bomb stepped on by a targetable ground enemy */
            for (int32_t bi = ax->bomb_count - 1; bi >= 0; bi--) {
                int32_t br = ax->bomb_r[bi], bc = ax->bomb_c[bi];
                int32_t trig = -1;
                for (int32_t ei = 0; ei < b->enemy_count; ei++) {
                    int32_t es = b->enemy_slots[ei];
                    const ShUnit *e = &b->units[es];
                    if (!sh_kit_can_target_enemy(b, u, e, false, true, false)) continue;
                    if (!sh_body_on_tile(e, br, bc)) continue;
                    trig = es;
                    break;
                }
                if (trig >= 0) {
                    int32_t hits = (b->time - ax->bomb_at[bi] >= 3.0 - 1e-9) ? 2 : 1;
                    ShKitDmgOpts o;
                    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, st->f[0] > 0.0 ? st->f[0] : 2.0);
                    o.is_skill = true;
                    o.bypass_dodge = true;
                    for (int32_t h = 0; h < hits && b->units[trig].alive; h++) {
                        sh_kit_deal_damage(b, u->slot, trig, &o);
                    }
                    if (b->units[trig].alive && st->f[1] > 0.0) {
                        sh_kit_apply_status(b, trig, u->slot, SH_STATUS_SLUGGISH, st->f[1], 0.0);
                    }
                    ax->bomb_count--;
                    if (bi < ax->bomb_count) {
                        ax->bomb_r[bi] = ax->bomb_r[ax->bomb_count];
                        ax->bomb_c[bi] = ax->bomb_c[ax->bomb_count];
                        ax->bomb_at[bi] = ax->bomb_at[ax->bomb_count];
                    }
                }
            }
            /* 2. Place a champagne bomb on a free ground tile in x-6 when ready & coin available */
            if (st->i[7]) {
                st->i[7] = 0;
                u->atk_cd = 0.0;
            } else if (u->atk_cd <= 1e-9) {
                swire2_s2_try_throw(b, u, st, ax);
            }
        }
    }
}

static void swire2_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk; (void)user_data;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) p->multi_hit = 2;
}

static void swire2_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason; (void)user_data;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) p->multi_hit = 1;
}

static bool kit_3_04_swire2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->i[1] = (int32_t)fmax(1.0, floor(k_sbb(ctx, "sp", 3.0)));
    st->i[6] = (int32_t)fmax(1.0, floor(fabs(k_sbb(ctx, "attack@sp", -1.0))));
    st->f[3] = k_tbb(ctx, 0, "atk", 0.04);
    st->f[4] = k_tbb(ctx, 0, "trait_sp", 1.0);
    st->f[5] = k_tbb(ctx, 0, "sp", 1.0);
    st->i[4] = (int32_t)fmax(1.0, floor(k_tbb(ctx, 0, "max_stack_cnt", 8.0)));
    st->f[6] = fabs(k_tbb(ctx, 1, "cost", -5.0));
    st->f[7] = k_tbb(ctx, 1, "cost_multi", 2.0);
    st->f[8] = k_tbb(ctx, 1, "hp_ratio", 0.7);
    st->f[9] = k_mbb(ctx, "atk", 0.0);
    st->i[5] = (int32_t)fmax(1.0, floor(k_mbb(ctx, "max_stack_cnt", 5.0)));

    k_on(ctx->rt, u->slot, SH_HOOK_DEPLOY, swire2_on_deploy, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_SKILL_START, swire2_on_skill_start, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_FATAL, swire2_on_fatal, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_MERCHANT_PAY, swire2_on_merchant_pay, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_TICK, swire2_on_tick, st, 0);

    if (k_sel(ctx, "skchr_swire2_1")) {
        st->i[2] = 1;
        st->f[0] = k_sbb(ctx, "attack@heal_scale", k_sbb(ctx, "heal_scale", 0.4));
        sh_kit_setup_skill_passive(ctx->rt, u->slot, NULL, NULL, NULL, st);
        swire2_add_coins(st, (int32_t)fmax(1.0, floor(st->f[5])));
    } else if (k_sel(ctx, "skchr_swire2_3")) {
        st->i[2] = 3;
        st->i[1] = (int32_t)fmax(1.0, floor(k_sbb(ctx, "sp", 10.0)));
        k_on(ctx->rt, u->slot, SH_HOOK_KILL, swire2_on_kill, st, 0);
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                  k_sbb(ctx, "sp_cost", 15.0), k_sbb(ctx, "init_sp", 5.0),
                                  0.0, NULL, swire2_s3_start, swire2_s3_end, NULL, st);
    } else {
        st->i[2] = 2;
        st->f[0] = k_sbb(ctx, "atk_scale", 2.0);
        st->f[1] = k_sbb(ctx, "sluggish", 2.0);
        k_on(ctx->rt, u->slot, SH_HOOK_BEFORE_ATTACK, swire2_s2_before_attack, st, 0);
        sh_kit_setup_skill_passive(ctx->rt, u->slot, NULL, NULL, NULL, st);
        swire2_add_coins(st, (int32_t)fmax(1.0, floor(st->f[5])));
    }
    return true;
}

/* ---- 3_05 斯卡蒂 (char_263_skadi) ---- */
static void skadi_on_deploy(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->unit_slot != st->unit_slot) return;
    st->flags &= ~SH_KIT_ST_FLAG_TRIGGERED;
    if (st->i[0] == 2) {
        ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
        ShSkillRuntime *sk = rt ? sh_kit_skill_rt(rt, st->unit_slot) : NULL;
        if (sk && !sk->active) {
            sk->charges = 1;
            sh_skill_rt_cast(sk, b, &b->units[st->unit_slot]);
        }
    }
}

static void skadi_on_fatal(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->unit_slot != st->unit_slot || hctx->prevented) return;
    if (st->flags & SH_KIT_ST_FLAG_TRIGGERED) return;
    st->flags |= SH_KIT_ST_FLAG_TRIGGERED;
    hctx->prevented = true;
    ShUnit *u = &b->units[st->unit_slot];
    ShKitBuffSpec sp;
    memset(&sp, 0, sizeof(sp));
    sp.hp_mul = fmax(0.05, st->f[0]);
    sp.aspd = st->f[1];
    sh_kit_add_buff(b, u->slot, u->slot, "trait:skadi_tide", &sp);
    const ShUnitStats *us = sh_unit_stats(b, u);
    u->hp = fmax(1.0, us->max_hp * (st->f[2] > 0.0 ? st->f[2] : 1.0));
}

static void skadi_on_hit_drex(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->source_slot != st->unit_slot) return;
    if (!k_valid(b, hctx->target_slot)) return;
    if (b->units[hctx->target_slot].blocked_by >= 0 && st->f[3] > 0.0) {
        hctx->mul *= st->f[3];
    }
}

static bool kit_3_05_skadi(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    /* T0: Abyssal Hunters permanent ATK% */
    double t0_atk = k_tbb(ctx, 0, "atk", 0.14);
    if (t0_atk != 0.0) {
        ShKitBuffSpec sp;
        memset(&sp, 0, sizeof(sp));
        sp.atk_pct = t0_atk;
        sp.persist = true;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t s = b->ally_slots[i];
            const ShUnit *a = &b->units[s];
            if (a->kind == SH_KIND_OP && a->player_idx == u->player_idx &&
                (s == u->slot || k_is_abyssal(ctx->rt, s))) {
                sh_kit_add_buff(b, s, u->slot, "talent:skadi_predator", &sp);
            }
        }
    }
    /* T1: Swift Action (-10s respawn_time) */
    if (!(st->flags & SH_KIT_ST_FLAG_USER_BASE)) {
        st->flags |= SH_KIT_ST_FLAG_USER_BASE;
        ShUnitBase *ub = k_base_mut(b, u);
        if (ub) ub->respawn_time = fmax(0.0, ub->respawn_time + k_tbb(ctx, 1, "respawn_time", -10.0));
    }
    /* Module DRE-Y (fatal revive) */
    double tb_val = k_trbb(ctx, "value", NAN);
    double tb_hpr = k_trbb(ctx, "hp_ratio", NAN);
    if (!isnan(tb_val) || !isnan(tb_hpr)) {
        st->f[0] = !isnan(tb_val) ? (1.0 - tb_val) : k_trbb(ctx, "max_hp", 0.4);
        st->f[1] = k_trbb(ctx, "attack_speed", 30.0);
        st->f[2] = !isnan(tb_hpr) ? tb_hpr : 1.0;
        k_on(ctx->rt, u->slot, SH_HOOK_FATAL, skadi_on_fatal, st, -50);
    }
    /* Module DRE-X (dmg vs blocked) */
    double drex = k_trbb(ctx, "atk_scale", 0.0);
    if (drex > 0.0) {
        st->f[3] = drex;
        k_on(ctx->rt, u->slot, SH_HOOK_HIT, skadi_on_hit_drex, st, 0);
    }

    k_on(ctx->rt, u->slot, SH_HOOK_DEPLOY, skadi_on_deploy, st, 0);

    if (k_sel(ctx, "skcom_quickattack[3]")) {
        st->i[0] = 1;
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 0.35);
        sb.aspd = k_sbb(ctx, "attack_speed", 35.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 35.0), k_sbb(ctx, "init_sp", 15.0),
                                    k_sbb(ctx, "duration", 30.0), &sb, NULL, NULL, NULL, st);
    } else if (k_sel(ctx, "skchr_skadi_2")) {
        st->i[0] = 2;
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 1.2);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_NEVER, SH_SP_NONE,
                                                         0.0, 0.0, k_sbb(ctx, "duration", 20.0),
                                                         &sb, NULL, NULL, NULL, st);
        if (sk && sh_kit_unit_up(u)) sh_skill_rt_cast(sk, b, u);
    } else {
        st->i[0] = 3;
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 1.1);
        sb.def_pct = k_sbb(ctx, "def", 1.1);
        sb.hp_pct  = k_sbb(ctx, "max_hp", 1.1);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 75.0), k_sbb(ctx, "init_sp", 55.0),
                                    k_sbb(ctx, "duration", 50.0), &sb, NULL, NULL, NULL, st);
    }
    return true;
}

/* ---- 3_06 菲莱 (char_4148_philae) ---- */
static void philae_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) p->no_attack = true;
    if (st) st->f[6] = -1e9;
}

static void philae_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason; (void)user_data;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) p->no_attack = false;
    sh_kit_remove_buff_tag(b, u->slot, "skill:philae_rage");
}

static void philae_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    sh_kit_heal_elem(b, u->slot, SH_ELEM_COUNT, SH_ELEMENT_GAUGE_MAX_LEADER);
    if (st) st->f[7] = st->f[5]; /* barrier value */
}

static void philae_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)b; (void)u; (void)reason;
    ShOpKitState *st = (ShOpKitState *)user_data;
    if (st) st->f[7] = 0.0;
}

static void philae_on_damaged(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->target_slot != st->unit_slot || st->i[0] != 2) return;
    ShUnit *u = &b->units[st->unit_slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!sh_kit_unit_up(u) || !rt || !sh_kit_skill_active(rt, u->slot)) return;
    if (b->time < st->f[6] - 1e-9) return;
    st->f[6] = b->time + (st->f[2] > 0.0 ? st->f[2] : 2.0);

    int32_t foes[SH_MAX_ENEMIES];
    int32_t n = sh_kit_enemies_in_range(b, u->slot, SH_KIT_GRID_NINE, 9, false, true, false, foes, SH_MAX_ENEMIES);
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, st->f[0] > 0.0 ? st->f[0] : 1.5);
    o.is_skill = true;
    for (int32_t i = 0; i < n; i++) {
        sh_kit_deal_damage(b, u->slot, foes[i], &o);
        if (st->f[1] > 0.0 && b->units[foes[i]].alive) {
            sh_kit_deal_elem(b, u->slot, foes[i], SH_ELEM_APOPTOSIS, us->atk * st->f[1], 0.0, SH_DMG_ELEMENTAL, NULL);
        }
    }
}

static void philae_on_elem_hit(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!rt) return;
    ShUnit *u = &b->units[st->unit_slot];

    /* PRP-X module: outgoing element damage boost while blocking */
    if (hctx->source_slot == st->unit_slot && k_valid(b, hctx->target_slot) &&
        b->units[hctx->target_slot].side == SH_SIDE_ENEMY && st->f[4] > 1.0 && u->blocking_count > 0) {
        hctx->mul *= st->f[4];
    }

    if (hctx->target_slot != st->unit_slot) return;

    /* T0: SP on apoptosis + element damage cut */
    if (hctx->elem_id == SH_ELEM_APOPTOSIS && !sh_kit_skill_active(rt, u->slot) && st->f[8] > 0.0) {
        sh_kit_grant_sp(rt, u->slot, st->f[8], SH_SP_REASON_GRANT);
    }
    if (st->f[3] > 0.0) {
        hctx->mul *= (1.0 - st->f[3]);
    }

    /* S1 barrier absorbs remaining element damage */
    if (st->i[0] == 1 && st->f[7] > 0.0 && sh_kit_skill_active(rt, u->slot)) {
        double eff = hctx->amount * hctx->mul;
        if (eff > 0.0) {
            double take = fmin(st->f[7], eff);
            st->f[7] -= take;
            if (take >= eff - 1e-9) hctx->cancel = true;
            else hctx->amount *= (eff - take) / eff;
        }
    }

    /* S2 rage ATK buff on taking any element hit */
    if (st->i[0] == 2 && sh_kit_unit_up(u) && sh_kit_skill_active(rt, u->slot) &&
        !sh_kit_has_buff(b, u->slot, "skill:philae_rage") && st->f[9] > 0.0) {
        ShKitBuffSpec rp;
        memset(&rp, 0, sizeof(rp));
        rp.atk_pct = st->f[9];
        sh_kit_add_buff(b, u->slot, u->slot, "skill:philae_rage", &rp);
    }
}

static bool kit_3_06_philae(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[3] = fmax(0.0, fmin(1.0, k_tbb(ctx, 0, "damage_resistance", 0.15)));
    st->f[8] = k_tbb(ctx, 0, "sp", 2.0);
    st->f[4] = k_trbb(ctx, "ep_damage_scale", 1.0);

    k_on(ctx->rt, u->slot, SH_HOOK_ELEMENT_HIT, philae_on_elem_hit, st, 20);
    k_on(ctx->rt, u->slot, SH_HOOK_DAMAGED, philae_on_damaged, st, 0);

    if (k_sel(ctx, "skchr_philae_1")) {
        st->i[0] = 1;
        st->f[5] = k_sbb(ctx, "shield_value", 1000.0);
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.hp_pct = k_sbb(ctx, "max_hp", 0.5);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_TAKE_DAMAGE, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 30.0), k_sbb(ctx, "init_sp", 15.0),
                                    k_sbb(ctx, "duration", 20.0), &sb,
                                    philae_s1_start, philae_s1_end, NULL, st);
    } else {
        st->i[0] = 2;
        st->f[0] = k_sbb(ctx, "atk_scale", 1.5);
        st->f[1] = k_sbb(ctx, "ep_damage_ratio", 0.4);
        st->f[2] = k_sbb(ctx, "aoe_cd", 2.0);
        st->f[9] = k_sbb(ctx, "atk", 0.4);
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.hp_pct = k_sbb(ctx, "max_hp", 0.6);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_TAKE_DAMAGE, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 35.0), k_sbb(ctx, "init_sp", 15.0),
                                    k_sbb(ctx, "duration", 25.0), &sb,
                                    philae_s2_start, philae_s2_end, NULL, st);
    }
    return true;
}

/* ---- 3_07 见行者 (char_4036_forcer) ---- */
static void forcer_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    if (!st) return;
    int32_t force = st->i[0];
    double s_direct = st->f[0];
    double s_wall = st->f[1];
    double s_brush = st->f[2];
    int32_t victims[SH_MAX_ENEMIES];
    int32_t vn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, victims, SH_MAX_ENEMIES);
    bool seen[SH_MAX_UNITS];
    memset(seen, 0, sizeof(seen));
    for (int32_t i = 0; i < vn; i++) {
        int32_t es = victims[i];
        seen[es] = true;
        ShUnit *e = &b->units[es];
        double dist = sh_hypot_fast(e->x - u->x, e->y - u->y);
        int32_t eff_f = dist < SH_PUSH_DIRECTIONAL_MIN_DIST ? (force - 2) : force;
        double expect = sh_push_distance(b, es, eff_f, true);
        double moved = sh_kit_push_from(b, u->slot, es, u->x, u->y, force, true, true);
        bool wall = expect > 0.0 && (moved + 0.05 < expect);
        sh_kit_apply_status(b, es, u->slot, SH_STATUS_STUN, wall ? s_wall : s_direct, 0.0);
    }
    for (int32_t i = 0; i < vn; i++) {
        ShUnit *e = &b->units[victims[i]];
        int32_t near[SH_MAX_ENEMIES];
        int32_t nn = sh_kit_enemies_in_radius(b, u->slot, e->x, e->y, K_COLLIDE_R, true, false, false, near, SH_MAX_ENEMIES);
        for (int32_t j = 0; j < nn; j++) {
            int32_t os = near[j];
            if (seen[os]) continue;
            seen[os] = true;
            sh_kit_apply_status(b, os, u->slot, SH_STATUS_STUN, s_brush, 0.0);
        }
    }
}

static void forcer_on_hit(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->source_slot != st->unit_slot || !k_valid(b, hctx->target_slot)) return;
    ShUnit *e = &b->units[hctx->target_slot];
    if (e->side == SH_SIDE_ENEMY && sh_unit_stats_fast(b, e)->mass_level >= st->f[3]) {
        hctx->def_ign_flat += st->f[4];
    }
}

static void forcer_on_deploy(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->unit_slot != st->unit_slot || hctx->initial) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (!u->ground && st->f[5] > 0.0) {
        const ShUnitBase *ub = sh_unit_base_ro(b, u);
        if (ub && ub->cost > 0.0) sh_kit_add_dp(b, u->slot, ub->cost * st->f[5]);
    }
}

static bool kit_3_07_forcer(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->i[0] = (int32_t)floor(k_sbb(ctx, "force", 2.0));
    double s_wall = k_sbb(ctx, "stun", 2.0);
    st->f[0] = k_sbb(ctx, "forcer_s_2[hit_directly].stun", s_wall);
    st->f[1] = s_wall;
    st->f[2] = k_sbb(ctx, "forcer_s_2[brush].stun", st->f[0]);
    st->f[3] = k_tbb(ctx, 0, "value", 3.0);
    st->f[4] = k_tbb(ctx, 0, "def_penetrate_fixed", 150.0);
    st->f[5] = k_trbb(ctx, "value", 0.0);

    k_on(ctx->rt, u->slot, SH_HOOK_HIT, forcer_on_hit, st, 0);
    if (st->f[5] > 0.0) k_on(ctx->rt, u->slot, SH_HOOK_DEPLOY, forcer_on_deploy, st, 0);

    sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_SKILL_RANGE, SH_SP_TIME,
                               k_sbb(ctx, "sp_cost", 20.0), k_sbb(ctx, "init_sp", 10.0),
                               false, forcer_s2_start, NULL, st);
    return true;
}

/* ---- 3_08 薄绿 (char_388_mint) ---- */
static void mint_sk_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    k_phalanx_set_guard(b, u, true, 2.0, 20.0, st->f[3], st->f[4], false);
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st->f[0] > 0.0) p->dmg_mul = st->f[0];
    if (st->i[0] == 1 && rt) k_range_push(rt, b, u, K_GRID_MINT_S1, 21);
    ShKitBuffSpec tp;
    memset(&tp, 0, sizeof(tp));
    tp.taunt = st->f[5];
    sh_kit_add_buff(b, u->slot, u->slot, "talent:mint_taunt", &tp);
    if (rt) sh_kit_sync_auras(rt);
}

static void mint_sk_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (st->i[0] == 2 && reason != SH_SK_END_DEATH && sh_kit_unit_up(u) && st->f[2] > 0.0) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, st->f[2]);
        o.is_skill = true;
        sh_kit_deal_in_range(b, u->slot, NULL, 0, &o, true, false, 0, NULL);
    }
    if (st->i[0] == 1 && rt) k_range_pop(rt, b, u);
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) p->dmg_mul = 1.0;
    sh_kit_remove_buff_tag(b, u->slot, "talent:mint_taunt");
    k_phalanx_set_guard(b, u, false, 2.0, 20.0, st->f[3], st->f[4], false);
    if (rt) sh_kit_sync_auras(rt);
}

static void mint_s2_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    ShOpKitState *st = (ShOpKitState *)user_data;
    if (!st || st->i[0] != 2) return;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t n = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
    for (int32_t i = 0; i < n; i++) {
        sh_kit_pull_toward_point(b, u->slot, foes[i], u->x, u->y, st->i[1], 0.25);
    }
}

static bool mint_geo_filter(const ShBattle *b, const ShUnit *src, const ShUnit *target, void *user_ctx) {
    (void)b; (void)target; (void)user_ctx;
    ShKitRuntime *rt = sh_kit_runtime_for_unit(src);
    return !(rt && sh_kit_skill_active(rt, src->slot));
}

static bool kit_3_08_mint(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    st->f[0] = k_sel(ctx, "skchr_mint_1")
                   ? k_sbb(ctx, "attack@atk_scale", k_sbb(ctx, "atk_scale", 1.0))
                   : k_sbb(ctx, "attack@atk_scale", 1.0);
    st->f[2] = k_sbb(ctx, "atk_scale", 2.0);
    st->f[3] = k_trbb(ctx, "soil_e_002[buff].def", 0.0);
    st->f[4] = k_trbb(ctx, "soil_e_002[buff].magic_resistance", 0.0);
    st->f[5] = k_tbb(ctx, 0, "taunt_level", -1.0);
    st->i[1] = (int32_t)floor(k_sbb(ctx, "attack@force", k_sbb(ctx, "force", 1.0)));

    k_phalanx_set_guard(b, u, false, 2.0, 20.0, st->f[3], st->f[4], false);

    /* T0: Geologist DEF aura while skill is off */
    double t0_def = k_tbb(ctx, 0, "def", 0.12);
    if (t0_def != 0.0) {
        ShKitAuraCfg ac;
        memset(&ac, 0, sizeof(ac));
        ac.key = "talent:mint_geo";
        ac.target_side = SH_SIDE_ALLY;
        ac.area = SH_AURA_AREA_CUSTOM;
        ac.rel_offsets = SH_KIT_GRID_X5;
        ac.rel_count = 5;
        ac.interval = 0.2;
        ac.include_self = true;
        ac.filter_fn = mint_geo_filter;
        ac.spec.def_pct = t0_def;
        sh_kit_register_aura(ctx->rt, u->slot, &ac);
    }

    if (k_sel(ctx, "skchr_mint_1")) {
        st->i[0] = 1;
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 25.0), k_sbb(ctx, "init_sp", 10.0),
                                    k_sbb(ctx, "duration", 20.0), NULL,
                                    mint_sk_start, mint_sk_end, NULL, st);
        k_set_trig_range(sk, K_GRID_MINT_S1, 21);
    } else {
        st->i[0] = 2;
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SEARCH, SH_SP_TIME,
                                                         k_sbb(ctx, "sp_cost", 30.0), k_sbb(ctx, "init_sp", 15.0),
                                                         k_sbb(ctx, "duration", 20.0), NULL,
                                                         mint_sk_start, mint_sk_end, NULL, st);
        if (sk) sk->on_attack = mint_s2_on_attack;
    }
    return true;
}

/* ---- 3_09 海霓 (char_4079_haini) ---- */
static bool haini_normal_filter(const ShBattle *b, const ShUnit *src, const ShUnit *target, void *user_ctx) {
    (void)src; (void)user_ctx;
    return k_is_normal_enemy(b, target);
}

static bool haini_fragile_mods(const ShBattle *b, const ShUnit *src, const ShUnit *target,
                               ShKitBuffSpec *out_spec, void *user_ctx) {
    (void)b; (void)src; (void)target;
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    double base_scale = st ? st->f[0] : 1.15;
    double mul = (st && st->f[4] > 0.0) ? st->f[4] : 1.0;
    memset(out_spec, 0, sizeof(*out_spec));
    out_spec->dmg_taken_mul = 1.0 + (base_scale - 1.0) * mul;
    return out_spec->dmg_taken_mul > 1.0 + 1e-9;
}

static void haini_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    st->f[4] = 1.0;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st->i[0] > 1) {
        st->i[1] = p->max_targets;
        p->max_targets = st->i[0];
    }
}

static void haini_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    ShOpKitState *st = (ShOpKitState *)user_data;
    st->f[4] = 1.0;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st->i[1] > 0) p->max_targets = st->i[1];
}

static void haini_on_kill(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || !k_valid(b, hctx->target_slot)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShUnit *u = &b->units[st->unit_slot];
    const ShUnit *v = &b->units[hctx->target_slot];
    if (!rt || !sh_kit_unit_up(u) || !sh_kit_skill_active(rt, u->slot)) return;
    if (!k_is_normal_enemy(b, v) || !k_in_unit_range(b, u, v)) return;
    st->f[4] = fmin(st->f[3], st->f[4] + st->f[2]);
}

static void haini_s1_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    ShOpKitState *st = (ShOpKitState *)user_data;
    int32_t mt = st->i[0] > 0 ? st->i[0] : 2;
    int32_t tgts[8];
    int32_t n = sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, mt > 8 ? 8 : mt, true, false, tgts);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, st->f[1] > 0.0 ? st->f[1] : 1.8);
    o.is_attack = true;
    o.is_skill = true;
    for (int32_t i = 0; i < n; i++) sh_kit_deal_damage(b, u->slot, tgts[i], &o);
}

static bool kit_3_09_haini(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[0] = k_tbb(ctx, 0, "damage_scale", 1.15);
    st->f[2] = k_sbb(ctx, "attack@talent_up", 0.25);
    st->f[3] = k_sbb(ctx, "attack@max_talent_up", 2.0);
    st->f[4] = 1.0;

    /* T0: fragile aura on non-elite enemies in range */
    ShKitAuraCfg ac;
    memset(&ac, 0, sizeof(ac));
    ac.key = "talent:haini_fragile";
    ac.target_side = SH_SIDE_ENEMY;
    ac.area = SH_AURA_AREA_RANGE;
    ac.interval = 0.2;
    ac.filter_fn = haini_normal_filter;
    ac.mods_fn = haini_fragile_mods;
    ac.user_ctx = st;
    sh_kit_register_aura(ctx->rt, u->slot, &ac);
    k_on(ctx->rt, u->slot, SH_HOOK_KILL, haini_on_kill, st, 0);

    if (k_sel(ctx, "skchr_haini_1")) {
        st->i[0] = (int32_t)fmax(1.0, floor(k_sbb(ctx, "max_target", 2.0)));
        st->f[1] = k_sbb(ctx, "atk_scale", 1.8);
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                   k_sbb(ctx, "sp_cost", 6.0), k_sbb(ctx, "init_sp", 0.0),
                                   true, NULL, haini_s1_attack, st);
    } else {
        st->i[0] = (int32_t)fmax(1.0, floor(k_sbb(ctx, "attack@max_target", 2.0)));
        double slow = k_sbb(ctx, "attack@move_speed", -0.35);
        ShKitAuraCfg sc;
        memset(&sc, 0, sizeof(sc));
        sc.key = "skill:haini_slow";
        sc.target_side = SH_SIDE_ENEMY;
        sc.area = SH_AURA_AREA_RANGE;
        sc.interval = 0.2;
        sc.only_while_skill = true;
        sc.filter_fn = haini_normal_filter;
        sc.spec.move_mul = fmax(0.05, 1.0 + slow);
        sh_kit_register_aura(ctx->rt, u->slot, &sc);

        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 0.5);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 30.0), k_sbb(ctx, "init_sp", 15.0),
                                    k_sbb(ctx, "duration", 20.0), &sb,
                                    haini_s2_start, haini_s2_end, NULL, st);
    }
    return true;
}

/* ---- 3_10 松果 (char_440_pinecn) ---- */
static void pinecn_on_deploy(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->unit_slot != st->unit_slot) return;
    st->i[0] = 0; /* S2 use count */
    if (st->f[5] > 0.0) {
        ShKitBuffSpec sp;
        memset(&sp, 0, sizeof(sp));
        sp.sp_recovery_flat = st->f[5];
        sh_kit_add_timed_buff(b, st->unit_slot, st->unit_slot, "talent:pinecn_power",
                              st->f[6] > 0.0 ? st->f[6] : 60.0, &sp);
    }
}

static void pinecn_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    int32_t uses = st->i[0]++;
    int32_t idx = uses < 4 ? uses : 3;
    double atk = st->f[idx];
    ShKitBuffSpec sp;
    memset(&sp, 0, sizeof(sp));
    sp.atk_pct = atk;
    sh_kit_add_buff(b, u->slot, u->slot, "skill:pinecn_atk", &sp);
    if (rt) k_range_push(rt, b, u, K_GRID_PINE_SHORT, 4);
}

static void pinecn_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason; (void)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    sh_kit_remove_buff_tag(b, u->slot, "skill:pinecn_atk");
    if (rt) k_range_pop(rt, b, u);
}

static void pinecn_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, st->f[0] > 0.0 ? st->f[0] : 1.65);
    o.def_ignore_flat = st->f[1];
    o.is_attack = true;
    o.is_skill = true;
    sh_kit_deal_in_range(b, u->slot, NULL, 0, &o, true, false, 0, NULL);
}

static void k_try_custom_range_cast(ShBattle *b, ShUnit *u, const int32_t *rel_rc, int32_t rel_cnt) {
    if (!b || !u || !sh_kit_unit_up(u) || !rel_rc || rel_cnt <= 0) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!rt) return;
    ShSkillRuntime *sk = sh_kit_skill_rt(rt, u->slot);
    if (!sk || sk->active || sk->charges < 1) return;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    if (us->flags & (SH_FLAG_STUN | SH_FLAG_SILENCE)) return;
    if (sk->manual && b->time < sk->op_ready_at - 1e-9) return;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, rel_rc, rel_cnt, true, false, false, foes, SH_MAX_ENEMIES);
    if (fn <= 0) return;
    if (sh_skill_rt_cast(sk, b, u) && rt->bus) {
        ShHookCtx sc;
        sh_hook_ctx_init(&sc);
        sc.unit_slot = u->slot;
        sc.source_slot = u->slot;
        sh_hooks_emit(rt->bus, b, SH_HOOK_SKILL_START, &sc);
    }
}

static void pinecn_on_tick(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    (void)hctx;
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !k_valid(b, st->unit_slot)) return;
    k_try_custom_range_cast(b, &b->units[st->unit_slot], K_GRID_PINE_SHORT, 4);
}

static bool kit_3_10_pinecn(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    st->f[5] = k_tbb(ctx, 0, "sp_recovery_per_sec", 0.35);
    st->f[6] = k_tbb(ctx, 0, "duration", 60.0);
    k_on(ctx->rt, u->slot, SH_HOOK_DEPLOY, pinecn_on_deploy, st, 0);
    if (sh_kit_unit_up(u) && st->f[5] > 0.0) {
        ShKitBuffSpec sp;
        memset(&sp, 0, sizeof(sp));
        sp.sp_recovery_flat = st->f[5];
        sh_kit_add_timed_buff(b, u->slot, u->slot, "talent:pinecn_power", st->f[6], &sp);
    }

    if (k_sel(ctx, "skchr_pinecn_1")) {
        st->f[0] = k_sbb(ctx, "atk_scale", 1.65);
        st->f[1] = k_sbb(ctx, "def_penetrate_fixed", 180.0);
        int32_t ch = (int32_t)fmax(1.0, floor(k_sbb(ctx, "max_charges", 2.0)));
        if (ch > 1) {
            sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                       k_sbb(ctx, "sp_cost", 6.0), k_sbb(ctx, "init_sp", 0.0),
                                       ch, false, pinecn_s1_start, NULL, NULL, st);
        } else {
            sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                       k_sbb(ctx, "sp_cost", 6.0), k_sbb(ctx, "init_sp", 0.0),
                                       false, pinecn_s1_start, NULL, st);
        }
    } else {
        double base_a = k_sbb(ctx, "atk", 0.6);
        st->f[0] = k_sbb(ctx, "pinecn_s_2[a].atk", base_a);
        st->f[1] = k_sbb(ctx, "pinecn_s_2[b].atk", st->f[0] + 0.15);
        st->f[2] = k_sbb(ctx, "pinecn_s_2[c].atk", st->f[1] + 0.15);
        st->f[3] = k_sbb(ctx, "pinecn_s_2[d].atk", st->f[2] + 0.15);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_MANUAL, SH_SP_TIME,
                                                         k_sbb(ctx, "sp_cost", 20.0), k_sbb(ctx, "init_sp", 5.0),
                                                         k_sbb(ctx, "duration", 15.0), NULL,
                                                         pinecn_s2_start, pinecn_s2_end, NULL, st);
        if (sk) {
            sk->has_range_override = true;
            sk->range_override_count = 4;
            for (int32_t i = 0; i < 8; i++) sk->range_override_rc[i] = (int8_t)K_GRID_PINE_SHORT[i];
        }
        k_on(ctx->rt, u->slot, SH_HOOK_TICK, pinecn_on_tick, st, -10);
    }
    return true;
}

/* ---- 3_11 雪猎 (char_4211_snhunt) ---- */
static void snhunt_cloudbeast(ShBattle *b, ShUnit *u, ShOpKitState *st, int32_t tslot) {
    if (!k_valid(b, tslot) || !b->units[tslot].alive) return;
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, st->f[2] > 0.0 ? st->f[2] : 1.0);
    o.is_skill = true;
    o.is_talent = true;
    sh_kit_deal_damage(b, u->slot, tslot, &o);
    if (b->units[tslot].alive && st->f[3] > 0.0) {
        sh_kit_apply_status(b, tslot, u->slot, SH_STATUS_COLD, st->f[3], 0.0);
    }
}

static void snhunt_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    int32_t tgts[1];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, tgts) <= 0) return;
    int32_t ts = tgts[0];
    ShUnit *e = &b->units[ts];
    const ShUnitStats *es = sh_unit_stats_fast(b, e);
    bool still = (e->blocked_by >= 0) || (es->flags & (SH_FLAG_STUN | SH_FLAG_NO_MOVE)) || !e->moving;
    double sc = still ? st->f[1] : st->f[0];
    int32_t shots = st->i[0] > 0 ? st->i[0] : 2;
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, sc > 0.0 ? sc : 1.3);
    o.is_skill = true;
    for (int32_t i = 0; i < shots && e->alive; i++) {
        sh_kit_deal_damage(b, u->slot, ts, &o);
    }
    snhunt_cloudbeast(b, u, st, ts);
}

static void snhunt_s1_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    ShOpKitState *st = (ShOpKitState *)user_data;
    int32_t tgts[1];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, tgts) > 0) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, st->f[0] > 0.0 ? st->f[0] : 1.6);
        o.is_attack = true;
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, tgts[0], &o);
        snhunt_cloudbeast(b, u, st, tgts[0]);
    }
}

static bool kit_3_11_snhunt(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[2] = k_tbb(ctx, 0, "atk_scale", 1.0);
    st->f[3] = k_tbb(ctx, 0, "cold", 3.0);

    if (k_sel(ctx, "skchr_snhunt_1")) {
        st->f[0] = k_sbb(ctx, "atk_scale", 1.6);
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                   k_sbb(ctx, "sp_cost", 4.0), k_sbb(ctx, "init_sp", 0.0),
                                   true, NULL, snhunt_s1_attack, st);
    } else {
        st->f[0] = k_sbb(ctx, "atk_scale_1", 1.3);
        st->f[1] = k_sbb(ctx, "atk_scale_2", st->f[0] * 1.35);
        st->i[0] = 2;
        int32_t ch = (int32_t)fmax(1.0, floor(k_sbb(ctx, "ct", 2.0)));
        if (ch > 1) {
            sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                       k_sbb(ctx, "sp_cost", 7.0), k_sbb(ctx, "init_sp", 0.0),
                                       ch, false, snhunt_s2_start, NULL, NULL, st);
        } else {
            sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                       k_sbb(ctx, "sp_cost", 7.0), k_sbb(ctx, "init_sp", 0.0),
                                       false, snhunt_s2_start, NULL, st);
        }
    }
    return true;
}

/* ---- 3_12 瑕光 (char_423_blemsh) ---- */
static void blemsh_s3_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    ShOpKitState *st = (ShOpKitState *)user_data;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    if (st->f[0] > 0.0) {
        int32_t tgts[1];
        if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, tgts) > 0) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, st->f[0]);
            o.is_skill = true;
            sh_kit_deal_damage(b, u->slot, tgts[0], &o);
        }
    }
    if (st->f[1] > 0.0) {
        sh_kit_heal_lowest(b, u->slot, 1.5, false, 1, us->atk * st->f[1], false, 0.0, true, 1.0, NULL, NULL);
    }
}

static void blemsh_s1_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    ShOpKitState *st = (ShOpKitState *)user_data;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    int32_t tgts[1];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, tgts) > 0) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, st->f[0] > 0.0 ? st->f[0] : 1.7);
        o.is_attack = true;
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, tgts[0], &o);
    }
    if (st->f[1] > 0.0) {
        sh_kit_heal_lowest(b, u->slot, 1.5, false, 1, us->atk * st->f[1], false, 0.0, false, 1.0, NULL, NULL);
    }
}

static void blemsh_s2_regen(ShBattle *b, ShUnit *u, double ratio) {
    if (!(ratio > 0.0)) return;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    double v = us->atk * ratio;
    int32_t allies[SH_MAX_ALLIES];
    int32_t n = sh_kit_allies_in_range(b, u->slot, K_GRID_X1, 13, false, false, allies, SH_MAX_ALLIES);
    ShKitBuffSpec rp;
    memset(&rp, 0, sizeof(rp));
    rp.hp_regen = v;
    for (int32_t i = 0; i < n; i++) {
        sh_kit_add_timed_buff(b, allies[i], u->slot, "blemsh:regen", 0.5, &rp);
    }
}

static void blemsh_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    ShOpKitState *st = (ShOpKitState *)user_data;
    double dur = sk->time_left > 0.0 ? sk->time_left : 10.0;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        ShUnit *e = &b->units[b->enemy_slots[i]];
        if (!e->alive || e->hidden) continue;
        bool on_self = !sh_unit_is_flying_fast(b, e) && sh_body_on_tile(e, u->tile_r, u->tile_c);
        if (e->blocked_by != u->slot && !on_self) continue;
        sh_kit_apply_status(b, e->slot, u->slot, SH_STATUS_SLEEP, dur, 0.0);
    }
    st->f[5] = 0.0;
    blemsh_s2_regen(b, u, st->f[1]);
}

static void blemsh_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    st->f[5] += dt;
    if (st->f[5] + 1e-9 >= 0.25) {
        st->f[5] = 0.0;
        blemsh_s2_regen(b, u, st->f[1]);
    }
}

static void blemsh_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)u; (void)reason; (void)user_data;
    for (int32_t i = 0; i < b->ally_count; i++) {
        sh_kit_remove_buff_tag(b, b->ally_slots[i], "blemsh:regen");
    }
}

static void blemsh_on_hit(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->source_slot != st->unit_slot || !k_valid(b, hctx->target_slot)) return;
    ShUnit *e = &b->units[hctx->target_slot];
    if (e->side == SH_SIDE_ENEMY && (sh_unit_stats_fast(b, e)->flags & SH_FLAG_SLEEP) && st->f[2] > 0.0) {
        hctx->amount *= st->f[2];
    }
}

static bool k_is_first_op_of_char(const ShBattle *b, const ShKitRuntime *rt, const ShUnit *u) {
    if (!b || !rt || !u || !sh_kit_unit_up(u)) return false;
    const char *cid = rt->states[u->slot].char_id;
    if (!cid[0]) return true;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t s = b->ally_slots[i];
        const ShUnit *a = &b->units[s];
        if (!sh_kit_unit_up(a) || a->player_idx != u->player_idx) continue;
        if (strcmp(rt->states[s].char_id, cid) == 0) return s == u->slot;
    }
    return false;
}

static void blemsh_on_attack_global(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || !k_valid(b, hctx->source_slot)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!rt) return;
    const ShUnit *u = &b->units[st->unit_slot];
    const ShUnit *a = &b->units[hctx->source_slot];
    if (!sh_kit_unit_up(u) || a->kind != SH_KIND_OP || a->player_idx != u->player_idx) return;
    if (!k_is_first_op_of_char(b, rt, u)) return;
    ShSkillRuntime *ask = sh_kit_skill_rt(rt, a->slot);
    if (ask && ask->sp_type == SH_SP_HIT) {
        sh_kit_grant_sp(rt, a->slot, st->f[3] > 0.0 ? st->f[3] : 1.0, SH_SP_REASON_GRANT);
    }
}

static bool kit_3_12_blemsh(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    st->flags |= SH_KIT_ST_FLAG_LEADER_TAG0;
    st->f[2] = k_tbb(ctx, 1, "atk_scale", 1.35);
    st->f[3] = k_tbb(ctx, 0, "sp", 1.0);
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) p->hit_sleep = true;

    k_on(ctx->rt, u->slot, SH_HOOK_HIT, blemsh_on_hit, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_ATTACK, blemsh_on_attack_global, st, 0);

    double dr = k_trbb(ctx, "damage_resistance", 0.0);
    double hs = k_trbb(ctx, "heal_scale", 0.0);
    if (dr > 0.0) {
        ShKitBuffSpec gp;
        memset(&gp, 0, sizeof(gp));
        gp.dmg_taken_mul = 1.0 - dr;
        gp.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "trait:blemsh_guard", &gp);
    } else if (hs > 0.0) {
        ShTraitModSpec tm;
        memset(&tm, 0, sizeof(tm));
        tm.kind = SH_TRAIT_MOD_LOW_HP_HEAL_UP;
        tm.value = hs;
        tm.secondary = k_trbb(ctx, "hp_ratio", 0.5);
        tm.flag_a = false;
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }

    if (k_sel(ctx, "skchr_blemsh_1")) {
        st->f[0] = k_sbb(ctx, "atk_scale", 1.7);
        st->f[1] = k_sbb(ctx, "heal_scale", 1.2);
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_HIT,
                                   k_sbb(ctx, "sp_cost", 4.0), k_sbb(ctx, "init_sp", 0.0),
                                   2, true, NULL, NULL, blemsh_s1_on_attack, st);
    } else if (k_sel(ctx, "skchr_blemsh_2")) {
        st->f[1] = k_sbb(ctx, "attack@atk_to_hp_recovery_ratio", k_sbb(ctx, "atk_to_hp_recovery_ratio", 0.25));
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 0.5);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_TAKE_DAMAGE, SH_SP_HIT,
                                    k_sbb(ctx, "sp_cost", 12.0), k_sbb(ctx, "init_sp", 4.0),
                                    k_sbb(ctx, "duration", 10.0), &sb,
                                    blemsh_s2_start, blemsh_s2_end, blemsh_s2_tick, st);
    } else {
        st->f[0] = k_sbb(ctx, "attack@blemsh_s_3_extra_dmg[magic].atk_scale", 0.7);
        st->f[1] = k_sbb(ctx, "heal_scale", 0.75);
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 0.7);
        sb.def_pct = k_sbb(ctx, "def", 0.5);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_TAKE_DAMAGE, SH_SP_HIT,
                                                         k_sbb(ctx, "sp_cost", 20.0), k_sbb(ctx, "init_sp", 10.0),
                                                         k_sbb(ctx, "duration", 30.0), &sb,
                                                         NULL, NULL, NULL, st);
        if (sk) sk->on_attack = blemsh_s3_on_attack;
    }
    return true;
}

/* ---- 3_13 至简 (char_4054_malist) ---- */
static void malist_on_hit(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->source_slot != st->unit_slot) return;
    if (st->f[1] > 0.0 && st->f[2] > 1.0 && sh_rng_chance(&b->rng, st->f[1])) {
        hctx->mul *= st->f[2];
    }
}

static void malist_s2_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    int32_t tgts[1];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, tgts) <= 0) return;
    int32_t ts = tgts[0];
    double scale = st->f[0] > 0.0 ? st->f[0] : 1.4;
    int32_t hits = st->i[0] > 0 ? st->i[0] : 2;
    for (int32_t k = 0; k < hits && b->units[ts].alive; k++) {
        double mul = 1.0;
        if (st->f[1] > 0.0 && st->f[2] > 1.0 && sh_rng_chance(&b->rng, st->f[1])) mul *= st->f[2];
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, scale);
        o.mul = mul;
        o.is_attack = true;
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, ts, &o);
        if (rt && b->units[ts].alive) {
            double fscale = sh_kit_funnel_step(rt, b, u->slot, b->units[ts].id, 0.2, 0.15, 1.1);
            ShKitDmgOpts fo;
            sh_kit_dmg_opts_default(&fo, SH_DMG_ARTS, fscale);
            fo.is_skill = true;
            sh_kit_deal_damage(b, u->slot, ts, &fo);
        }
    }
}

static bool kit_3_13_malist(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[1] = k_tbb(ctx, 0, "prob", 0.25);
    st->f[2] = k_tbb(ctx, 0, "atk_scale", 1.3);
    k_on(ctx->rt, u->slot, SH_HOOK_HIT, malist_on_hit, st, 0);

    if (k_sel(ctx, "skcom_quickattack[3]")) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 0.35);
        sb.aspd = k_sbb(ctx, "attack_speed", 35.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 35.0), k_sbb(ctx, "init_sp", 15.0),
                                    k_sbb(ctx, "duration", 30.0), &sb, NULL, NULL, NULL, st);
    } else {
        st->f[0] = k_sbb(ctx, "atk_scale", 1.4);
        st->i[0] = 2;
        int32_t ch = (int32_t)fmax(1.0, floor(k_sbb(ctx, "ct", 2.0)));
        if (ch > 1) {
            sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                       k_sbb(ctx, "sp_cost", 6.0), k_sbb(ctx, "init_sp", 0.0),
                                       ch, true, NULL, NULL, malist_s2_attack, st);
        } else {
            sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                       k_sbb(ctx, "sp_cost", 6.0), k_sbb(ctx, "init_sp", 0.0),
                                       true, NULL, malist_s2_attack, st);
        }
    }
    return true;
}

/* ---- 3_14 初雪 (char_174_slbell) ---- */
static bool weak_hp_filter(const ShBattle *b, const ShUnit *src, const ShUnit *target, void *user_ctx) {
    (void)src;
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    double thr = (st && st->f[0] > 0.0) ? st->f[0] : 0.4;
    if (!target || !target->alive) return false;
    const ShUnitStats *s = sh_unit_stats_fast(b, (ShUnit *)target);
    return s->max_hp > 0.0 && (target->hp / s->max_hp) < thr;
}

static void slbell_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st->i[0] > 1) {
        st->i[1] = p->max_targets;
        p->max_targets = st->i[0];
    }
}

static void slbell_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st->i[1] > 0) p->max_targets = st->i[1];
}

static bool kit_3_14_slbell(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    st->f[0] = k_tbb(ctx, 0, "hp_ratio", 0.4);
    double dmg_sc = k_tbb(ctx, 0, "damage_scale", 1.3);
    int32_t t1_mt = (int32_t)floor(k_tbb(ctx, 1, "attack@max_target", 2.0));
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && t1_mt > 1) p->max_targets = t1_mt;

    /* T0: Weakening fragile aura (<40% HP enemies) */
    ShKitAuraCfg ac;
    memset(&ac, 0, sizeof(ac));
    ac.key = "talent:weak_fragile";
    ac.target_side = SH_SIDE_ENEMY;
    ac.area = SH_AURA_AREA_RANGE;
    ac.interval = 0.1;
    ac.filter_fn = weak_hp_filter;
    ac.user_ctx = st;
    ac.spec.dmg_taken_mul = dmg_sc;
    sh_kit_register_aura(ctx->rt, u->slot, &ac);

    if (k_sel(ctx, "skchr_slbell_1")) {
        st->i[0] = (int32_t)fmax(1.0, floor(k_sbb(ctx, "attack@max_target", k_sbb(ctx, "max_target", 2.0))));
        ShKitAuraCfg sc;
        memset(&sc, 0, sizeof(sc));
        sc.key = "skill:slbell_aspd";
        sc.target_side = SH_SIDE_ENEMY;
        sc.area = SH_AURA_AREA_RANGE;
        sc.interval = 0.2;
        sc.only_while_skill = true;
        sc.spec.aspd = k_sbb(ctx, "attack_speed", -40.0);
        sh_kit_register_aura(ctx->rt, u->slot, &sc);

        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 30.0), k_sbb(ctx, "init_sp", 10.0),
                                    k_sbb(ctx, "duration", 20.0), NULL,
                                    slbell_s1_start, slbell_s1_end, NULL, st);
    } else {
        ShKitAuraCfg sc;
        memset(&sc, 0, sizeof(sc));
        sc.key = "skill:slbell_shred";
        sc.target_side = SH_SIDE_ENEMY;
        sc.area = SH_AURA_AREA_RANGE;
        sc.interval = 0.2;
        sc.only_while_skill = true;
        sc.spec.def_pct = k_sbb(ctx, "def", -0.5);
        k_res_cut_fill(&sc.spec, k_sbb(ctx, "magic_resistance", -0.25));
        sh_kit_register_aura(ctx->rt, u->slot, &sc);

        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 30.0), k_sbb(ctx, "init_sp", 15.0),
                                    k_sbb(ctx, "duration", 25.0), NULL, NULL, NULL, NULL, st);
    }
    return true;
}

/* ---- 3_15 巫恋 (char_254_vodfox) ---- */
static void vodfox_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk; (void)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!rt) return;
    if (sh_token_release_docked(&rt->tokens, b, u->slot, SH_TOK_SUMMON_RANGED) <= 0) {
        if (sh_kit_count_tokens(rt, u->slot, SH_TOK_SUMMON_RANGED) == 0) {
            sh_kit_spawn_token(rt, u->slot, "token_10006_vodfox_doll", -1, -1, (ShDir)u->dir, NULL);
        }
    }
}

static bool kit_3_15_vodfox(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[0] = k_tbb(ctx, 0, "hp_ratio", 0.4);
    ShKitAuraCfg ac;
    memset(&ac, 0, sizeof(ac));
    ac.key = "talent:weak_fragile";
    ac.target_side = SH_SIDE_ENEMY;
    ac.area = SH_AURA_AREA_RANGE;
    ac.interval = 0.1;
    ac.filter_fn = weak_hp_filter;
    ac.user_ctx = st;
    ac.spec.dmg_taken_mul = k_tbb(ctx, 0, "damage_scale", 1.3);
    sh_kit_register_aura(ctx->rt, u->slot, &ac);

    sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                               k_sbb(ctx, "sp_cost", 30.0), k_sbb(ctx, "init_sp", 15.0),
                               false, vodfox_s2_start, NULL, st);
    return true;
}

/* ---- 3_16 蛇屠箱 (char_150_snakek) ---- */
static void snakek_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk; (void)user_data;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) p->no_attack = true;
}

static void snakek_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason; (void)user_data;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) p->no_attack = false;
}

static void snakek_on_tick(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    (void)hctx;
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !(st->f[0] > 0.0) || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    ShKitBuffSpec bp;
    memset(&bp, 0, sizeof(bp));
    bp.def_pct = st->f[0];
    sh_kit_hold_buff(b, u->slot, u->slot, "trait:snakek_block", sh_kit_unit_up(u) && u->blocking_count > 0, &bp);
}

static bool kit_3_16_snakek(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    double t0_def = k_tbb(ctx, 0, "def", 0.12);
    if (t0_def != 0.0) {
        ShKitBuffSpec tp;
        memset(&tp, 0, sizeof(tp));
        tp.def_pct = t0_def;
        tp.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "talent:snakek_def", &tp);
    }
    double tb_def = k_trbb(ctx, "def", 0.0);
    if (tb_def > 0.0) {
        st->f[0] = tb_def;
        k_on(ctx->rt, u->slot, SH_HOOK_TICK, snakek_on_tick, st, 0);
    }

    if (k_sel(ctx, "skcom_def_up[2]")) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.def_pct = k_sbb(ctx, "def", 0.6);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_TAKE_DAMAGE, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 35.0), k_sbb(ctx, "init_sp", 15.0),
                                    k_sbb(ctx, "duration", 30.0), &sb, NULL, NULL, NULL, st);
    } else {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.def_pct = k_sbb(ctx, "def", 1.0);
        sb.block_cnt = k_sbb(ctx, "block_cnt", 1.0);
        sb.hp_regen_ratio = k_sbb(ctx, "hp_recovery_per_sec_by_max_hp_ratio", 0.03);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_TAKE_DAMAGE, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 40.0), k_sbb(ctx, "init_sp", 15.0),
                                    k_sbb(ctx, "duration", 30.0), &sb,
                                    snakek_s2_start, snakek_s2_end, NULL, st);
    }
    return true;
}

/* ---- 3_17 流星 (char_126_shotst) ---- */
static void shotst_on_hit(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->source_slot != st->unit_slot || !k_valid(b, hctx->target_slot)) return;
    ShUnit *e = &b->units[hctx->target_slot];
    if (e->side == SH_SIDE_ENEMY && sh_unit_is_flying_fast(b, e) && st->f[3] > 1.0) {
        hctx->mul *= st->f[3];
    }
}

static void shotst_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    int32_t tgts[8];
    int32_t n = sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_FLYING_FIRST, 5, true, false, tgts);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, st->f[0] > 0.0 ? st->f[0] : 1.7);
    o.is_skill = true;
    ShKitBuffSpec sh;
    memset(&sh, 0, sizeof(sh));
    sh.def_pct = st->f[1];
    sh.refresh = SH_REFRESH_EXTEND;
    for (int32_t i = 0; i < n; i++) {
        sh_kit_deal_damage(b, u->slot, tgts[i], &o);
        if (b->units[tgts[i]].alive && st->f[1] != 0.0) {
            sh_kit_add_timed_buff(b, tgts[i], u->slot, "skill:shotst_shred", st->f[2] > 0.0 ? st->f[2] : 5.0, &sh);
        }
    }
}

static void shotst_s1_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    ShOpKitState *st = (ShOpKitState *)user_data;
    int32_t tgts[1];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_FLYING_FIRST, 1, true, false, tgts) > 0) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, st->f[0] > 0.0 ? st->f[0] : 1.5);
        o.is_attack = true;
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, tgts[0], &o);
        if (b->units[tgts[0]].alive && st->f[1] != 0.0) {
            ShKitBuffSpec sh;
            memset(&sh, 0, sizeof(sh));
            sh.def_pct = st->f[1];
            sh.refresh = SH_REFRESH_EXTEND;
            sh_kit_add_timed_buff(b, tgts[0], u->slot, "skill:shotst_shred", st->f[2] > 0.0 ? st->f[2] : 5.0, &sh);
        }
    }
}

static bool kit_3_17_shotst(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[3] = k_tbb(ctx, 0, "atk_scale", 1.35);
    st->f[0] = k_sbb(ctx, "atk_scale", 1.7);
    st->f[1] = k_sbb(ctx, "def", -0.35);
    st->f[2] = k_sbb(ctx, "duration", 5.0);
    k_on(ctx->rt, u->slot, SH_HOOK_HIT, shotst_on_hit, st, 0);

    if (k_sel(ctx, "skchr_shotst_1")) {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                   k_sbb(ctx, "sp_cost", 4.0), k_sbb(ctx, "init_sp", 0.0),
                                   true, NULL, shotst_s1_attack, st);
    } else {
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                   k_sbb(ctx, "sp_cost", 15.0), k_sbb(ctx, "init_sp", 5.0),
                                   false, shotst_s2_start, NULL, st);
    }
    return true;
}

/* ---- 3_18 忍冬 (char_4026_vulpis) ---- */
static void vulpis_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    ShOpKitState *st = (ShOpKitState *)user_data;
    sh_kit_remove_buff_tag(b, u->slot, "vulpis:camou");
    st->flags &= ~SH_KIT_ST_FLAG_TRIGGERED;
    if (st->f[0] > 0.0) sh_kit_add_dp(b, u->slot, st->f[0]);
    ShKitBuffSpec ap;
    memset(&ap, 0, sizeof(ap));
    ap.aspd = st->f[1];
    sh_kit_add_buff(b, u->slot, u->slot, "skill:vulpis_aspd", &ap);
    st->f[11] = sk->time_left > 0.0 ? sk->time_left : 15.0;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) {
        st->i[1] = p->max_targets;
        int32_t bc = (int32_t)sh_unit_stats_fast(b, u)->block_cnt;
        p->max_targets = bc > 1 ? bc : 1;
    }
}

static void vulpis_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *user_data) {
    (void)dt;
    ShOpKitState *st = (ShOpKitState *)user_data;
    double dur = st->f[11] > 0.0 ? st->f[11] : 1.0;
    double frac = fmax(0.0, sk->time_left) / dur;
    ShKitBuffSpec ap;
    memset(&ap, 0, sizeof(ap));
    ap.aspd = st->f[1] * frac;
    sh_kit_add_buff(b, u->slot, u->slot, "skill:vulpis_aspd", &ap);
}

static void vulpis_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    sh_kit_remove_buff_tag(b, u->slot, "skill:vulpis_aspd");
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st->i[1] > 0) p->max_targets = st->i[1];
    if (reason != SH_SK_END_DEATH && sh_kit_unit_up(u) && (st->flags & SH_KIT_ST_FLAG_TRIGGERED)) {
        ShKitBuffSpec cp;
        memset(&cp, 0, sizeof(cp));
        cp.flags = SH_FLAG_CAMOU;
        sh_kit_add_buff(b, u->slot, u->slot, "vulpis:camou", &cp);
    }
}

static void vulpis_s3_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    ShOpKitState *st = (ShOpKitState *)user_data;
    if (!st || !(st->f[2] > 0.0)) return;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t n = sh_kit_enemies_in_range(b, u->slot, NULL, 0, false, true, false, foes, SH_MAX_ENEMIES);
    for (int32_t i = 0; i < n; i++) {
        sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_STUN, st->f[2], 0.0);
    }
}

static void vulpis_s1_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    ShOpKitState *st = (ShOpKitState *)user_data;
    if (st->f[0] > 0.0) sh_kit_add_dp(b, u->slot, st->f[0]);
    int32_t tgts[1];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, tgts) > 0) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, st->f[1] > 0.0 ? st->f[1] : 1.0);
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, tgts[0], &o);
    }
}

static void vulpis_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    if (st->f[0] > 0.0) sh_kit_add_dp(b, u->slot, st->f[0]);
    int32_t mt = st->i[0] > 0 ? st->i[0] : 6;
    int32_t tgts[12];
    int32_t n = sh_kit_pick_n_targets(b, u->slot, K_GRID_VULPIS_S2, 8, SH_SORT_NEAREST_GOAL, mt > 12 ? 12 : mt, true, false, tgts);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, st->f[1] > 0.0 ? st->f[1] : 1.8);
    o.is_skill = true;
    for (int32_t i = 0; i < n; i++) {
        ShUnit *e = &b->units[tgts[i]];
        bool was_slug = sh_unit_find_buff(b, e, sh_key_hash("sluggish")) >= 0;
        sh_kit_deal_damage(b, u->slot, tgts[i], &o);
        if (!e->alive) continue;
        if (st->f[2] > 0.0) sh_kit_apply_status(b, tgts[i], u->slot, SH_STATUS_SLUGGISH, st->f[2], 0.0);
        if (was_slug && e->alive && st->f[3] > 0.0) sh_kit_apply_status(b, tgts[i], u->slot, SH_STATUS_STUN, st->f[3], 0.0);
    }
}

static void vulpis_on_damaged(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->source_slot != st->unit_slot || !k_valid(b, hctx->target_slot)) return;
    if (st->flags & SH_KIT_ST_FLAG_USER_BASE) return; /* re-entrancy guard */
    ShUnit *e = &b->units[hctx->target_slot];
    if (e->side != SH_SIDE_ENEMY || !e->alive || !(st->f[4] > 0.0)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    KitAuxSlot *ax = k_aux_get(rt, st->unit_slot, true);
    if (!ax) return;
    int32_t idx = k_aux_find_id(ax, e->id);
    double t = idx >= 0 ? ax->times[idx] : b->time;
    if (idx < 0) k_aux_add_id(ax, e->id, t);
    if (b->time - t <= st->f[5] + 1e-9) {
        st->flags |= SH_KIT_ST_FLAG_USER_BASE;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, st->f[4]);
        o.bypass_dodge = true;
        o.is_talent = true;
        sh_kit_deal_damage(b, st->unit_slot, e->slot, &o);
        st->flags &= ~SH_KIT_ST_FLAG_USER_BASE;
    }
}

static void vulpis_on_kill(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->source_slot != st->unit_slot) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt && sh_kit_skill_active(rt, st->unit_slot)) {
        st->flags |= SH_KIT_ST_FLAG_TRIGGERED;
    }
}

static void vulpis_on_tick(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    double dt = (hctx && hctx->dt > 0.0) ? hctx->dt : b->dt;

    /* T1: leader DP regen boost */
    if (st->f[6] > 0.0 && rt && k_is_first_op_of_char(b, rt, u)) {
        sh_kit_add_dp(b, u->slot, b->cfg.dp_per_sec * dt * st->f[6]);
    }
    /* T1: out-of-combat HP regen */
    if (st->f[8] > 0.0) {
        bool quiet = (b->time - u->last_hit_at) >= st->f[7];
        ShKitBuffSpec rp;
        memset(&rp, 0, sizeof(rp));
        rp.hp_regen_ratio = st->f[8];
        sh_kit_hold_buff(b, u->slot, u->slot, "talent:vulpis_regen", quiet, &rp);
    }
    /* SOL-X module: ATK/DEF while blocking */
    if (st->f[9] > 0.0 || st->f[10] > 0.0) {
        ShKitBuffSpec bp;
        memset(&bp, 0, sizeof(bp));
        bp.atk_pct = st->f[9];
        bp.def_pct = st->f[10];
        sh_kit_hold_buff(b, u->slot, u->slot, "trait:vulpis_block", u->blocking_count > 0, &bp);
    }
    /* Native kill detection for S3 camo trigger */
    if (rt && sh_kit_skill_active(rt, u->slot) && u->stat_kills > st->i[2]) {
        st->flags |= SH_KIT_ST_FLAG_TRIGGERED;
    }
    st->i[2] = u->stat_kills;
}

static bool kit_3_18_vulpis(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->flags |= SH_KIT_ST_FLAG_LEADER_TAG0;
    st->f[4] = k_tbb(ctx, 0, "atk_scale", 0.35);
    st->f[5] = k_tbb(ctx, 0, "interval", 10.0);
    st->f[6] = fmax(0.0, k_tbb(ctx, 1, "delta_cost_increase_time", 1.15) - 1.0);
    st->f[7] = k_tbb(ctx, 1, "interval", 4.0);
    st->f[8] = k_tbb(ctx, 1, "vulpis_t_2[heal][interval].hp_recovery_per_sec_by_max_hp_ratio", 0.05);
    st->f[9] = k_trbb(ctx, "atk", 0.0);
    st->f[10] = k_trbb(ctx, "def", 0.0);
    st->i[2] = u->stat_kills;

    k_on(ctx->rt, u->slot, SH_HOOK_DAMAGED, vulpis_on_damaged, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_KILL, vulpis_on_kill, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_TICK, vulpis_on_tick, st, 0);

    if (k_sel(ctx, "skchr_vulpis_1")) {
        st->f[0] = k_sbb(ctx, "cost", 4.0);
        st->f[1] = k_sbb(ctx, "extra_damage_ratio", 1.2);
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                   k_sbb(ctx, "sp_cost", 8.0), k_sbb(ctx, "init_sp", 0.0),
                                   2, true, NULL, NULL, vulpis_s1_attack, st);
    } else if (k_sel(ctx, "skchr_vulpis_2")) {
        st->f[0] = k_sbb(ctx, "cost", 7.0);
        st->f[1] = k_sbb(ctx, "atk_scale", 2.0);
        st->f[2] = k_sbb(ctx, "sluggish", 3.0);
        st->f[3] = k_sbb(ctx, "stun", 2.0);
        st->i[0] = (int32_t)fmax(1.0, floor(k_sbb(ctx, "max_target", 6.0)));
        ShSkillRuntime *sk = sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_CUSTOM_RANGE, SH_SP_TIME,
                                   k_sbb(ctx, "sp_cost", 12.0), k_sbb(ctx, "init_sp", 6.0),
                                   2, false, vulpis_s2_start, NULL, NULL, st);
        if (sk) sk->manual = true;
        k_set_trig_range(sk, K_GRID_VULPIS_S2, 8);
    } else {
        st->f[0] = k_sbb(ctx, "cost", 12.0);
        st->f[1] = k_sbb(ctx, "attack_speed", 120.0);
        st->f[2] = k_sbb(ctx, "attack@stun", 0.2);
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 0.8);
        sb.range_extend = 1.0;
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
                                                         k_sbb(ctx, "sp_cost", 30.0), k_sbb(ctx, "init_sp", 20.0),
                                                         k_sbb(ctx, "duration", 15.0), &sb,
                                                         vulpis_s3_start, vulpis_s3_end, vulpis_s3_tick, st);
        if (sk) sk->on_attack = vulpis_s3_on_attack;
    }
    return true;
}

/* ---- 3_19 伺夜 (char_427_vigil) ---- */
static int32_t vigil_ensure_wolf(ShKitRuntime *rt, ShBattle *b, ShUnit *u, ShOpKitState *st) {
    if (!rt || !b || !u || !st) return -1;
    if (st->i[0] >= 0 && k_valid(b, st->i[0])) {
        const ShTokenRuntime *tr = sh_token_find_runtime(&rt->tokens, st->i[0]);
        if (tr && tr->active && tr->owner_slot == u->slot) return st->i[0];
    }
    /* First adopt any pre-placed board wolf token belonging to this Vigil */
    for (int32_t i = 0; i < rt->tokens.count; i++) {
        const ShTokenRuntime *tr = &rt->tokens.slots[i];
        if (!tr->active || tr->is_clone || !k_valid(b, tr->unit_slot)) continue;
        if (tr->owner_slot == u->slot && tr->spec.wolf_max_shadows > 0) {
            st->i[0] = tr->unit_slot;
            return tr->unit_slot;
        }
    }
    /* Fallback: match an unowned wolf token on the same player if owner_slot wasn't linked */
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t as = b->ally_slots[i];
        const ShUnit *t = &b->units[as];
        if (t->kind == SH_KIND_TOKEN && t->owner_slot == u->slot &&
            (t->alive || sh_token_wolf_in_tactical(&rt->tokens, as))) {
            st->i[0] = as;
            return as;
        }
    }
    for (int32_t i = 0; i < rt->tokens.count; i++) {
        const ShTokenRuntime *tr = &rt->tokens.slots[i];
        if (!tr->active || tr->is_clone || !k_valid(b, tr->unit_slot)) continue;
        if ((tr->owner_slot == u->slot || tr->owner_slot < 0) && tr->spec.wolf_max_shadows > 0 &&
            b->units[tr->unit_slot].player_idx == u->player_idx) {
            st->i[0] = tr->unit_slot;
            return tr->unit_slot;
        }
    }
    int32_t w = sh_kit_spawn_token(rt, u->slot, "token_10028_vigil_wolf", -1, -1, (ShDir)u->dir, NULL);
    st->i[0] = w;
    return w;
}

static void vigil_on_deploy(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->unit_slot != st->unit_slot) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) vigil_ensure_wolf(rt, b, &b->units[st->unit_slot], st);
}

static void vigil_on_hit(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || st->i[0] < 0 || !k_valid(b, hctx->target_slot)) return;
    int32_t w = st->i[0];
    if ((hctx->source_slot == st->unit_slot || hctx->source_slot == w) &&
        b->units[hctx->target_slot].blocked_by == w && st->f[3] > 0.0) {
        hctx->def_ign_flat += st->f[3];
    }
    if (hctx->source_slot == w && (st->flags & SH_KIT_ST_FLAG_CHARGED) && st->f[5] > 0.0) {
        hctx->amount *= st->f[5];
        st->flags &= ~SH_KIT_ST_FLAG_CHARGED;
    }
}

static void vigil_on_damaged(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || st->i[0] < 0 || !(st->f[2] > 0.0)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!rt || !sh_kit_skill_active(rt, st->unit_slot)) return;
    int32_t w = st->i[0];
    if ((hctx->source_slot != st->unit_slot && hctx->source_slot != w) || !k_valid(b, hctx->target_slot)) return;
    ShUnit *e = &b->units[hctx->target_slot];
    if (e->side != SH_SIDE_ENEMY || !e->alive || e->blocked_by != w) return;
    if (st->flags & SH_KIT_ST_FLAG_USER_BASE) return;
    st->flags |= SH_KIT_ST_FLAG_USER_BASE;
    const ShUnitStats *us = sh_unit_stats_fast(b, &b->units[st->unit_slot]);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 1.0);
    o.flat_amount = us->atk * st->f[2];
    o.bypass_dodge = true;
    o.is_skill = true;
    sh_kit_deal_damage(b, hctx->source_slot, e->slot, &o);
    st->flags &= ~SH_KIT_ST_FLAG_USER_BASE;
}

static void vigil_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) { st->i[2] = p->multi_hit; p->multi_hit = 3; }
    if (rt && st->f[0] > 0.0) {
        double iv = st->f[1] > 0.05 ? st->f[1] : 1.5;
        double step = st->f[4] > 0.0 ? st->f[4] : 1.0;
        int32_t pkts = (int32_t)fmax(1.0, floor(st->f[0] / step + 1e-9));
        sh_kit_begin_dp_gen(rt, u->slot, iv, pkts, step);
    }
}

static void vigil_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *user_data) {
    (void)sk; (void)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) sh_kit_tick_dp_gen(rt, b, u->slot, dt);
}

static void vigil_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st->i[2] > 0) p->multi_hit = st->i[2];
    if (rt) sh_kit_end_dp_gen(rt, b, u->slot, reason);
}

static void vigil_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (st->f[0] > 0.0) sh_kit_add_dp(b, u->slot, st->f[0]);
    if (!rt || st->i[0] < 0 || !k_valid(b, st->i[0])) return;
    int32_t w = st->i[0];
    if (sh_token_wolf_in_tactical(&rt->tokens, w)) {
        sh_token_wolf_return_now(&rt->tokens, b, w);
    } else if (b->units[w].alive) {
        const ShUnitStats *ws = sh_unit_stats_fast(b, &b->units[w]);
        b->units[w].hp = ws->max_hp;
    }
}

static bool vigil_pack_present(ShKitRuntime *rt, const ShBattle *b, const ShOpKitState *st) {
    if (!rt || !b || !st || st->i[0] < 0 || !k_valid(b, st->i[0])) return false;
    int32_t w = st->i[0];
    return b->units[w].alive || sh_token_wolf_in_tactical(&rt->tokens, w);
}

static void vigil_on_tick(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    (void)hctx;
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    if (us->flags & (SH_FLAG_STUN | SH_FLAG_FREEZE | SH_FLAG_SLEEP | SH_FLAG_SILENCE)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!rt) return;
    ShSkillRuntime *sk = sh_kit_skill_rt(rt, u->slot);
    if (!sk || sk->active || sk->charges < 1) return;
    if (!vigil_pack_present(rt, b, st)) return;
    if (st->i[3] == 2 && (st->flags & SH_KIT_ST_FLAG_CHARGED)) return;
    if (sh_skill_rt_cast(sk, b, u) && b->hooks) {
        ShHookCtx sc;
        sh_hook_ctx_init(&sc);
        sc.unit_slot = u->slot;
        sc.source_slot = u->slot;
        if (sh_hooks_has(b->hooks, SH_HOOK_SKILL_START)) sh_hooks_emit(b->hooks, b, SH_HOOK_SKILL_START, &sc);
        if (!sk->active && sk->kind == SH_SK_INSTANT && sh_hooks_has(b->hooks, SH_HOOK_SKILL_END)) {
            sh_hooks_emit(b->hooks, b, SH_HOOK_SKILL_END, &sc);
        }
    }
}

static void vigil_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (st->f[0] > 0.0) sh_kit_add_dp(b, u->slot, st->f[0]);
    if (rt && vigil_pack_present(rt, b, st)) {
        int32_t w = st->i[0];
        if (b->units[w].alive && st->f[6] > 0.0) {
            const ShUnitStats *ws = sh_unit_stats_fast(b, &b->units[w]);
            sh_kit_heal(b, w, w, ws->max_hp * st->f[6], false, 0.0, true);
        }
        st->flags |= SH_KIT_ST_FLAG_CHARGED;
    }
}

static bool kit_3_19_vigil(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    st->i[0] = -1;
    st->i[3] = 3;
    st->f[3] = k_tbb(ctx, 1, "def_penetrate_fixed", 175.0);
    k_on(ctx->rt, u->slot, SH_HOOK_DEPLOY, vigil_on_deploy, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_HIT, vigil_on_hit, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_DAMAGED, vigil_on_damaged, st, 0);
    if (sh_kit_unit_up(u)) vigil_ensure_wolf(ctx->rt, b, u, st);

    if (k_sel(ctx, "skchr_vigil_1")) {
        st->i[3] = 1;
        st->f[0] = k_sbb(ctx, "cost", 7.0);
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_NEVER, SH_SP_TIME,
                                   k_sbb(ctx, "sp_cost", 20.0), k_sbb(ctx, "init_sp", 8.0),
                                   false, vigil_s1_start, NULL, st);
        k_on(ctx->rt, u->slot, SH_HOOK_TICK, vigil_on_tick, st, 0);
    } else if (k_sel(ctx, "skchr_vigil_2")) {
        st->i[3] = 2;
        st->f[0] = k_sbb(ctx, "cost", 4.0);
        st->f[5] = k_sbb(ctx, "vigil_wolf_s_2.atk_scale", 2.0);
        st->f[6] = k_sbb(ctx, "vigil_wolf_s_2.hp_ratio", 0.3);
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_NEVER, SH_SP_TIME,
                                   k_sbb(ctx, "sp_cost", 15.0), k_sbb(ctx, "init_sp", 5.0),
                                   false, vigil_s2_start, NULL, st);
        k_on(ctx->rt, u->slot, SH_HOOK_TICK, vigil_on_tick, st, 0);
    } else {
        st->f[0] = k_sbb(ctx, "value", 12.0);
        st->f[1] = k_sbb(ctx, "interval", 1.5);
        st->f[2] = k_sbb(ctx, "attack@vigil_s_3.atk_scale", 0.45);
        st->f[4] = k_sbb(ctx, "cost", 1.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 30.0), k_sbb(ctx, "init_sp", 15.0),
                                    k_sbb(ctx, "duration", 15.0), NULL,
                                    vigil_s3_start, vigil_s3_end, vigil_s3_tick, st);
    }
    return true;
}

/* ---- 3_20 & 4_03 耶拉 (char_4013_kjera, Tier 3 & Tier 4 shared helper) ---- */
static void kjera_apply_brow(ShBattle *b, ShUnit *u, ShOpKitState *st) {
    if (!b || !u || !st || u->ally_idx < 0 || !b->ally_ranges) return;
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g) return;
    const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    int32_t low = 0;
    for (int32_t i = 0; i < ar->range_key_count; i++) {
        int32_t k = ar->range_keys[i];
        int32_t r = k / SH_COLS, c = k % SH_COLS;
        if (sh_grid_in_rect(g, r, c) && g->tiles[k].height == SH_HEIGHT_LOW) low++;
    }
    double atk = (low >= st->i[0]) ? st->f[4] : st->f[3];
    if (atk != 0.0) {
        ShKitBuffSpec bp;
        memset(&bp, 0, sizeof(bp));
        bp.atk_pct = atk;
        sh_kit_add_buff(b, u->slot, u->slot, "talent:kjera_brow", &bp);
    }
}

static void kjera_on_deploy(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->unit_slot != st->unit_slot) return;
    kjera_apply_brow(b, &b->units[st->unit_slot], st);
}

static void kjera_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    KitAuxSlot *ax = k_aux_get(rt, u->slot, true);
    if (!ax) return;
    ax->drone_active = true;
    ax->drone_cd = 0.0;
    ax->drone_count = st->i[1] > 0 ? st->i[1] : 2;
    if (ax->drone_count > K_DRONE_CAP) ax->drone_count = K_DRONE_CAP;
    ax->drone_restart = (st->flags & SH_KIT_ST_FLAG_FORM_ALT) != 0u;
    for (int32_t i = 0; i < K_DRONE_CAP; i++) {
        ax->drone_lock_slot[i] = -1;
        ax->drone_lock_id[i] = 0;
        ax->drone_scale[i] = -1.0;
    }
}

static void kjera_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    KitAuxSlot *ax = k_aux_get(rt, u->slot, false);
    if (!ax || !ax->drone_active || !sh_kit_unit_up(u)) return;

    ax->drone_cd = fmax(0.0, ax->drone_cd - dt);
    /* Validate & acquire locks */
    int32_t cands[SH_MAX_ENEMIES];
    int32_t cn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, cands, SH_MAX_ENEMIES);
    sh_kit_sort_targets(b, u->slot, cands, cn, SH_SORT_NEAREST_GOAL);

    bool any_lock = false;
    for (int32_t d = 0; d < ax->drone_count; d++) {
        int32_t ls = ax->drone_lock_slot[d];
        if (ls >= 0 && k_valid(b, ls) && b->units[ls].id == ax->drone_lock_id[d] &&
            sh_kit_can_target_enemy(b, u, &b->units[ls], true, false, false)) {
            any_lock = true;
        } else {
            ax->drone_lock_slot[d] = -1;
            ax->drone_lock_id[d] = 0;
            ax->drone_scale[d] = -1.0;
        }
    }
    for (int32_t d = 0; d < ax->drone_count; d++) {
        if (ax->drone_lock_slot[d] >= 0) continue;
        int32_t pick = -1;
        for (int32_t c = 0; c < cn; c++) {
            bool held = false;
            for (int32_t j = 0; j < ax->drone_count; j++) {
                if (ax->drone_lock_slot[j] == cands[c]) { held = true; break; }
            }
            if (!held) { pick = cands[c]; break; }
        }
        if (pick < 0 && cn > 0) pick = cands[0];
        if (pick >= 0) {
            ax->drone_lock_slot[d] = pick;
            ax->drone_lock_id[d] = b->units[pick].id;
            ax->drone_scale[d] = -1.0;
            any_lock = true;
        }
    }

    if (!any_lock || ax->drone_cd > 1e-9) return;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    ax->drone_cd = us->interval > 0.05 ? us->interval : 1.3;
    for (int32_t d = 0; d < ax->drone_count; d++) {
        int32_t ls = ax->drone_lock_slot[d];
        if (ls < 0 || !k_valid(b, ls) || !b->units[ls].alive) continue;
        double scale;
        if (ax->drone_restart) {
            scale = ax->drone_scale[d] < 0.0 ? SH_FUNNEL_INIT_DEFAULT : fmin(SH_FUNNEL_MAX_DEFAULT, ax->drone_scale[d] + SH_FUNNEL_DELTA_DEFAULT);
            ax->drone_scale[d] = scale;
        } else {
            scale = sh_kit_funnel_step(rt, b, u->slot, b->units[ls].id, SH_FUNNEL_INIT_DEFAULT, SH_FUNNEL_DELTA_DEFAULT, SH_FUNNEL_MAX_DEFAULT);
        }
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, scale);
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, ls, &o);
        if (b->units[ls].alive && st->f[1] > 0.0 && sh_rng_chance(&b->rng, st->f[0])) {
            sh_kit_apply_status(b, ls, u->slot, SH_STATUS_COLD, st->f[1], 0.0);
        }
    }
}

static void kjera_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason; (void)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    KitAuxSlot *ax = k_aux_get(rt, u->slot, false);
    if (ax) ax->drone_active = false;
}

static void kjera_on_damaged(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->source_slot != st->unit_slot || !k_valid(b, hctx->target_slot)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    KitAuxSlot *ax = k_aux_get(rt, st->unit_slot, false);
    if (!ax || !ax->drone_active) return;
    ShUnit *e = &b->units[hctx->target_slot];
    if (e->side == SH_SIDE_ENEMY && e->alive && st->f[1] > 0.0 && sh_rng_chance(&b->rng, st->f[0])) {
        sh_kit_apply_status(b, e->slot, st->unit_slot, SH_STATUS_COLD, st->f[1], 0.0);
    }
}

static bool kjera_install_common(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx, bool restart) {
    ShOpKitState *st = ctx->st;
    if (restart) st->flags |= SH_KIT_ST_FLAG_FORM_ALT;
    st->i[0] = (int32_t)fmax(1.0, floor(k_tbb(ctx, 0, "cnt", 2.0)));
    st->f[3] = k_tbb(ctx, 0, "atk", 0.10);
    st->f[4] = k_tbb(ctx, 0, "kjera_t_1[high].atk", st->f[3] + 0.06);
    k_on(ctx->rt, u->slot, SH_HOOK_DEPLOY, kjera_on_deploy, st, 0);
    if (sh_kit_unit_up(u)) kjera_apply_brow(b, u, st);

    if (!restart && k_sel(ctx, "skcom_atk_up[3]")) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 0.8);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 35.0), k_sbb(ctx, "init_sp", 15.0),
                                    k_sbb(ctx, "duration", 30.0), &sb, NULL, NULL, NULL, st);
    } else {
        st->i[1] = 1 + (int32_t)fmax(0.0, floor(k_sbb(ctx, "attack@cnt", 1.0)));
        st->f[0] = k_sbb(ctx, "attack@prob", 0.3);
        st->f[1] = k_sbb(ctx, "attack@cold", 2.5);
        k_on(ctx->rt, u->slot, SH_HOOK_DAMAGED, kjera_on_damaged, st, 0);
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 0.45);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 35.0), k_sbb(ctx, "init_sp", 15.0),
                                    k_sbb(ctx, "duration", 25.0), &sb,
                                    kjera_s2_start, kjera_s2_end, kjera_s2_tick, st);
    }
    return true;
}

static bool kit_3_20_kjera(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    return kjera_install_common(b, u, ctx, false);
}

/* ---- 3_21 空弦 (char_332_archet) ---- */
static void archet_on_deploy(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->unit_slot != st->unit_slot) return;
    sh_kit_add_barrier(b, st->unit_slot, st->unit_slot, "talent:archet_shield", 1, INFINITY, 0u);
    st->flags |= SH_KIT_ST_FLAG_TRIGGERED;
}

static void archet_on_tick(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    double dt = (hctx && hctx->dt > 0.0) ? hctx->dt : b->dt;

    /* T1: detect 1-hit barrier break -> grant SP */
    if ((st->flags & SH_KIT_ST_FLAG_TRIGGERED) && !sh_kit_has_buff(b, u->slot, "talent:archet_shield")) {
        st->flags &= ~SH_KIT_ST_FLAG_TRIGGERED;
        if (rt && st->f[4] > 0.0) sh_kit_grant_sp(rt, u->slot, st->f[4], SH_SP_REASON_GRANT);
    }
    /* T0: Landen Tactics (+SP to attack-SP snipers every 2.5s) */
    st->f[6] += dt;
    double iv = st->f[2] > 0.1 ? st->f[2] : 2.5;
    if (st->f[6] + 1e-9 >= iv) {
        st->f[6] -= iv;
        if (rt && k_is_first_op_of_char(b, rt, u)) {
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t as = b->ally_slots[i];
                const ShUnit *a = &b->units[as];
                if (!sh_kit_unit_up(a) || a->player_idx != u->player_idx) continue;
                if (!k_is_sniper_unit(b, rt, a)) continue;
                ShSkillRuntime *ask = sh_kit_skill_rt(rt, as);
                if (ask && ask->sp_type == SH_SP_ATTACK) {
                    sh_kit_grant_sp(rt, as, st->f[3] > 0.0 ? st->f[3] : 1.0, SH_SP_REASON_GRANT);
                }
            }
        }
    }
}

static void archet_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (!p) return;
    st->i[2] = p->multi_hit;
    st->i[3] = p->max_targets;
    p->multi_hit = st->i[0] > 0 ? st->i[0] : 3;
    if (st->i[1] > 1) p->max_targets = st->i[1];
}

static void archet_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (!p) return;
    p->multi_hit = st->i[2] > 0 ? st->i[2] : 1;
    p->max_targets = st->i[3] > 0 ? st->i[3] : 1;
}

static void archet_s1_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    ShOpKitState *st = (ShOpKitState *)user_data;
    int32_t tgts[1];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_FLYING_FIRST, 1, true, false, tgts) <= 0) return;
    int32_t ts = tgts[0];
    double cx = b->units[ts].x, cy = b->units[ts].y;
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, st->f[0] > 0.0 ? st->f[0] : 1.7);
    o.is_attack = true;
    o.is_skill = true;
    sh_kit_deal_damage(b, u->slot, ts, &o);

    int32_t more = st->i[0] > 0 ? st->i[0] : 3;
    int32_t near[SH_MAX_ENEMIES];
    int32_t nn = sh_kit_enemies_in_radius(b, u->slot, cx, cy, K_AROUND_R, true, false, false, near, SH_MAX_ENEMIES);
    sh_kit_sort_targets(b, u->slot, near, nn, SH_SORT_NEAREST_SRC);
    ShKitDmgOpts o2;
    sh_kit_dmg_opts_default(&o2, SH_DMG_PHYS, st->f[1] > 0.0 ? st->f[1] : 1.2);
    o2.is_skill = true;
    int32_t hit = 0;
    for (int32_t i = 0; i < nn && hit < more; i++) {
        if (near[i] == ts) continue;
        sh_kit_deal_damage(b, u->slot, near[i], &o2);
        hit++;
    }
}

static void archet_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    int32_t tgts[1];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_FLYING_FIRST, 1, true, false, tgts) <= 0) return;
    int32_t cur = tgts[0];
    int32_t times = st->i[0] > 0 ? st->i[0] : 5;
    bool seen[SH_MAX_UNITS];
    memset(seen, 0, sizeof(seen));
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, st->f[0] > 0.0 ? st->f[0] : 1.3);
    o.is_skill = true;
    for (int32_t n = times; n >= 1 && cur >= 0; n--) {
        seen[cur] = true;
        double cx = b->units[cur].x, cy = b->units[cur].y;
        for (int32_t h = 0; h < n && b->units[cur].alive; h++) {
            sh_kit_deal_damage(b, u->slot, cur, &o);
        }
        int32_t near[SH_MAX_ENEMIES];
        int32_t nn = sh_kit_enemies_in_radius(b, u->slot, cx, cy, K_AROUND_R, true, false, false, near, SH_MAX_ENEMIES);
        int32_t next = -1;
        double best_d = 1e9;
        for (int32_t i = 0; i < nn; i++) {
            if (seen[near[i]]) continue;
            double d = sh_body_dist(&b->units[near[i]], cx, cy);
            if (d < best_d - 1e-9) { best_d = d; next = near[i]; }
        }
        cur = next;
    }
}

static bool kit_3_21_archet(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    st->flags |= SH_KIT_ST_FLAG_LEADER_TAG0;
    st->f[2] = k_tbb(ctx, 0, "interval", 2.5);
    st->f[3] = k_tbb(ctx, 0, "sp", 1.0);
    st->f[4] = k_tbb(ctx, 1, "sp", 7.0);
    k_on(ctx->rt, u->slot, SH_HOOK_DEPLOY, archet_on_deploy, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_TICK, archet_on_tick, st, 0);
    if (sh_kit_unit_up(u)) {
        sh_kit_add_barrier(b, u->slot, u->slot, "talent:archet_shield", 1, INFINITY, 0u);
        st->flags |= SH_KIT_ST_FLAG_TRIGGERED;
    }
    double mod_aspd = k_mbb(ctx, "attack_speed", 0.0);
    if (mod_aspd > 0.0) {
        ShTraitModSpec tm;
        memset(&tm, 0, sizeof(tm));
        tm.kind = SH_TRAIT_MOD_GROUND_ASPD;
        tm.value = mod_aspd;
        tm.count = 1;
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }

    if (k_sel(ctx, "skchr_archet_1")) {
        st->f[0] = k_sbb(ctx, "atk_scale", 1.7);
        st->f[1] = k_sbb(ctx, "atk_scale_2", 1.2);
        st->i[0] = (int32_t)fmax(0.0, floor(k_sbb(ctx, "max_target", 4.0)) - 1.0);
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                   k_sbb(ctx, "sp_cost", 4.0), k_sbb(ctx, "init_sp", 0.0),
                                   true, NULL, archet_s1_attack, st);
    } else if (k_sel(ctx, "skchr_archet_2")) {
        st->f[0] = k_sbb(ctx, "atk_scale", 1.3);
        st->i[0] = (int32_t)fmax(1.0, floor(k_sbb(ctx, "times", 5.0)));
        ShSkillRuntime *sk = sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                   k_sbb(ctx, "sp_cost", 8.0), k_sbb(ctx, "init_sp", 0.0),
                                   3, false, archet_s2_start, NULL, NULL, st);
        if (sk) sk->manual = true;
    } else {
        st->i[0] = (int32_t)fmax(1.0, floor(k_sbb(ctx, "attack@times", 3.0)));
        st->i[1] = (int32_t)fmax(1.0, floor(k_sbb(ctx, "attack@max_target", 2.0)));
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 0.45);
        sb.range_extend = k_sbb(ctx, "ability_range_forward_extend", 1.0);
        static const int32_t k_archet_s3_grid[30] = {
             1, 0,  1, 1,  1, 2,  1, 3,  1, 4,
             0, 0,  0, 1,  0, 2,  0, 3,  0, 4,
            -1, 0, -1, 1, -1, 2, -1, 3, -1, 4
        };
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_ATTACK,
                                    k_sbb(ctx, "sp_cost", 18.0), k_sbb(ctx, "init_sp", 0.0),
                                    k_sbb(ctx, "duration", 20.0), &sb,
                                    archet_s3_start, archet_s3_end, NULL, st);
        if (sk) {
            sk->has_range_override = true;
            sk->range_override_count = 15;
            for (int32_t i = 0; i < 30; i++) sk->range_override_rc[i] = (int8_t)k_archet_s3_grid[i];
        }
    }
    return true;
}

/* =========================================================================
 * TIER 4 OPERATOR KITS (26 Operators: chess_char_4_01 .. chess_char_4_26)
 * ========================================================================= */

/* ---- 4_01 信仰搅拌机 (char_4194_rmixer) ---- */
static void rmixer_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) p->no_attack = true;
    st->f[10] = -1e9; /* counterReady */
    int32_t reload = st->i[2];
    if (rt && reload > 0) {
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t as = b->ally_slots[i];
            if (as == u->slot) continue;
            const ShUnit *a = &b->units[as];
            if (!sh_kit_unit_up(a) || a->kind != SH_KIND_OP || a->player_idx != u->player_idx) continue;
            if (!k_is_laterano(rt, as)) continue;
            ShSkillRuntime *ask = sh_kit_skill_rt(rt, as);
            if (ask && ask->active && ask->kind == SH_SK_AMMO) ask->ammo_left += reload;
        }
    }
}

static void rmixer_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason; (void)user_data;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) p->no_attack = false;
}

static void rmixer_s1_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    int32_t tgts[1];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, tgts) > 0) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, st->f[0] > 0.0 ? st->f[0] : 1.3);
        o.is_attack = true;
        o.is_skill = true;
        for (int32_t k = 0; k < 2 && b->units[tgts[0]].alive; k++) {
            sh_kit_deal_damage(b, u->slot, tgts[0], &o);
        }
    }
    int32_t ch = st->i[2] > 0 ? st->i[2] : 1;
    if (rt && ch > 0) {
        int32_t best = -1;
        int32_t best_seq = -1;
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t as = b->ally_slots[i];
            if (as == u->slot) continue;
            const ShUnit *a = &b->units[as];
            if (!sh_kit_unit_up(a) || a->kind != SH_KIND_OP || a->player_idx != u->player_idx) continue;
            if (!k_is_laterano(rt, as)) continue;
            if (sh_hypot_fast(a->x - u->x, a->y - u->y) > 1.5 + 1e-9) continue;
            ShSkillRuntime *ask = sh_kit_skill_rt(rt, as);
            if (!ask || !ask->active || ask->kind != SH_SK_AMMO) continue;
            if (a->deploy_seq > best_seq) { best_seq = a->deploy_seq; best = as; }
        }
        if (best >= 0) {
            ShSkillRuntime *bsk = sh_kit_skill_rt(rt, best);
            if (bsk && bsk->active && bsk->kind == SH_SK_AMMO) bsk->ammo_left += ch;
        }
    }
}

static void rmixer_on_damaged(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx) return;
    ShUnit *u = &b->units[st->unit_slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);

    /* T0: every damage dealt to enemy stacks +DEF & +ASPD */
    if (hctx->source_slot == st->unit_slot && sh_kit_unit_up(u) && k_valid(b, hctx->target_slot) &&
        b->units[hctx->target_slot].side == SH_SIDE_ENEMY && hctx->amount > 0.0) {
        ShKitBuffSpec tp;
        memset(&tp, 0, sizeof(tp));
        tp.def_flat = st->f[2];
        tp.aspd = st->f[3];
        tp.refresh = SH_REFRESH_STACK;
        tp.stacks = 1;
        tp.max_stacks = st->i[3] > 0 ? st->i[3] : 3;
        sh_kit_add_timed_buff(b, u->slot, u->slot, "rmixer:t1", st->f[4] > 0.0 ? st->f[4] : 10.0, &tp);
    }

    /* S3 counter-fire when taking damage */
    if (hctx->target_slot == st->unit_slot && st->i[0] == 3 && rt && sh_kit_unit_up(u) &&
        sh_kit_skill_active(rt, u->slot)) {
        const ShUnitStats *us = sh_unit_stats_fast(b, u);
        if (us->flags & (SH_FLAG_STUN | SH_FLAG_FREEZE | SH_FLAG_SLEEP | SH_FLAG_DISARM)) return;
        if (b->time < st->f[10] - 1e-9) return;
        st->f[10] = b->time + us->interval * (st->f[1] > 0.0 ? st->f[1] : 0.6);

        int32_t max_t = st->i[1] > 0 ? st->i[1] : 3;
        int32_t tgts[SH_MAX_ENEMIES];
        int32_t tn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, tgts, SH_MAX_ENEMIES);
        sh_kit_sort_targets(b, u->slot, tgts, tn, SH_SORT_NEAREST_GOAL);
        /* Prioritize attacker if in range */
        for (int32_t i = 1; i < tn; i++) {
            if (tgts[i] == hctx->source_slot) {
                int32_t tmp = tgts[i];
                for (int32_t j = i; j > 0; j--) tgts[j] = tgts[j - 1];
                tgts[0] = tmp;
                break;
            }
        }
        int32_t hits = tn < max_t ? tn : max_t;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 1.0);
        o.is_attack = true;
        o.is_skill = true;
        for (int32_t i = 0; i < hits; i++) sh_kit_deal_damage(b, u->slot, tgts[i], &o);
        sh_kit_consume_ammo(rt, u->slot);
    }
}

static void rmixer_on_hit(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->target_slot != st->unit_slot || st->i[0] != 2) return;
    st->f[12] = b->units[st->unit_slot].hp;
}

static void rmixer_on_fatal(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->unit_slot != st->unit_slot || hctx->prevented || st->i[0] != 2) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShSkillRuntime *sk = rt ? sh_kit_skill_rt(rt, st->unit_slot) : NULL;
    if (!sk || !sk->active || sk->kind != SH_SK_AMMO || sk->ammo_left <= 0) return;
    hctx->prevented = true;
    ShUnit *u = &b->units[st->unit_slot];
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    double pre = st->f[12] > 0.0 ? st->f[12] : 1.0;
    u->hp = fmax(1.0, fmin(us->max_hp, pre));
    int32_t cost = st->i[4] > 0 ? st->i[4] : 30;
    int32_t spent = cost < sk->ammo_left ? cost : sk->ammo_left;
    sk->ammo_left -= spent;
    if (sk->ammo_left <= 0) sh_kit_force_end_skill(rt, u->slot, SH_SK_END_AMMO);
}

static void rmixer_on_tick(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    (void)hctx;
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (!sh_kit_unit_up(u)) return;

    /* Track active attacks & shield loss for T1 */
    if (u->stat_attacks > st->i[5]) {
        st->i[5] = u->stat_attacks;
        st->f[8] = b->time; /* lastActiveAtk */
    }
    bool has_sh = sh_kit_has_buff(b, u->slot, "rmixer:shield");
    if ((st->flags & SH_KIT_ST_FLAG_TRIGGERED) && !has_sh) {
        st->flags &= ~SH_KIT_ST_FLAG_TRIGGERED;
        st->f[9] = b->time; /* shieldLostAt */
    }
    if (!has_sh) {
        double since = fmax(u->deployed_at, fmax(st->f[8], st->f[9]));
        if (b->time - since >= st->f[5] - 1e-9 && st->f[6] > 0.0) {
            const ShUnitStats *us = sh_unit_stats_fast(b, u);
            sh_kit_add_shield(b, u->slot, u->slot, "rmixer:shield", us->max_hp * st->f[6], INFINITY, 0u);
            st->flags |= SH_KIT_ST_FLAG_TRIGGERED;
        }
    }
}

static bool kit_4_01_rmixer(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    st->f[2] = k_tbb(ctx, 0, "def", 30.0);
    st->f[3] = k_tbb(ctx, 0, "attack_speed", 3.0);
    st->f[4] = k_tbb(ctx, 0, "duration", 10.0);
    st->i[3] = (int32_t)fmax(1.0, floor(k_tbb(ctx, 0, "max_stack_cnt", 3.0)));
    st->f[5] = k_tbb(ctx, 1, "interval", 8.0);
    st->f[6] = k_tbb(ctx, 1, "shield", 0.15);
    st->f[8] = -1e9;
    st->f[9] = -1e9;
    st->i[5] = u->stat_attacks;

    k_on(ctx->rt, u->slot, SH_HOOK_DAMAGED, rmixer_on_damaged, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_TICK, rmixer_on_tick, st, 0);

    /* Module SPT-Y: +range_extend (except S3) */
    double ext = k_trbb(ctx, "ability_range_forward_extend", 0.0);
    if (ext > 0.0) {
        ShKitBuffSpec rp;
        memset(&rp, 0, sizeof(rp));
        rp.range_extend = ext;
        rp.persist = true;
        sh_kit_add_buff(b, u->slot, u->slot, "module:range", &rp);
    }
    /* Module SPT-X: reveal aura */
    if (k_mod_is(ctx, "uniequip_002_rmixer")) {
        sh_kit_register_reveal_aura(ctx->rt, u->slot, 0.2);
    }

    if (k_sel(ctx, "skchr_rmixer_1")) {
        st->i[0] = 1;
        st->f[0] = k_sbb(ctx, "atk_scale", 1.3);
        st->i[2] = (int32_t)fmax(1.0, floor(k_sbb(ctx, "charge", 1.0)));
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_HIT,
                                   k_sbb(ctx, "sp_cost", 4.0), k_sbb(ctx, "init_sp", 0.0),
                                   true, NULL, rmixer_s1_attack, st);
    } else if (k_sel(ctx, "skchr_rmixer_2")) {
        st->i[0] = 2;
        st->i[4] = (int32_t)fmax(1.0, floor(k_sbb(ctx, "ammo_cost", 30.0)));
        k_on(ctx->rt, u->slot, SH_HOOK_HIT, rmixer_on_hit, st, -100);
        k_on(ctx->rt, u->slot, SH_HOOK_FATAL, rmixer_on_fatal, st, 0);
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 0.6);
        sb.def_pct = k_sbb(ctx, "def", 0.6);
        sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_TAKE_DAMAGE, SH_SP_TIME,
                                k_sbb(ctx, "sp_cost", 35.0), k_sbb(ctx, "init_sp", 15.0),
                                (int32_t)fmax(1.0, floor(k_sbb(ctx, "attack@trigger_time", 42.0))),
                                &sb, NULL, NULL, NULL, st);
    } else {
        st->i[0] = 3;
        st->i[1] = (int32_t)fmax(1.0, floor(k_sbb(ctx, "attack@max_target", 3.0)));
        st->i[2] = (int32_t)fmax(0.0, floor(k_sbb(ctx, "ammo", 8.0)));
        st->f[1] = k_sbb(ctx, "base_attack_time", 0.6);
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.hp_pct = k_sbb(ctx, "max_hp", 0.5);
        sb.atk_pct = k_sbb(ctx, "atk", 0.8);
        sb.def_pct = k_sbb(ctx, "def", 0.8);
        ShSkillRuntime *sk = sh_kit_setup_skill_ammo(ctx->rt, u->slot, SH_TRIG_TAKE_DAMAGE, SH_SP_TIME,
                                                     k_sbb(ctx, "sp_cost", 35.0), k_sbb(ctx, "init_sp", 20.0),
                                                     (int32_t)fmax(1.0, floor(k_sbb(ctx, "attack@trigger_time", 30.0))),
                                                     &sb, rmixer_s3_start, rmixer_s3_end, NULL, st);
        if (sk) sk->no_range_extend = true;
    }
    return true;
}

/* ---- 4_02 莫斯提马 (char_213_mostma) ---- */
static bool mostma_caster_filter(const ShBattle *b, const ShUnit *src, const ShUnit *target, void *user_ctx) {
    (void)user_ctx;
    ShKitRuntime *rt = sh_kit_runtime_for_unit(src);
    return k_is_caster_unit(b, rt, target);
}

static bool mostma_slow_mods(const ShBattle *b, const ShUnit *src, const ShUnit *target,
                             ShKitBuffSpec *out_spec, void *user_ctx) {
    (void)b; (void)target;
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    ShKitRuntime *rt = sh_kit_runtime_for_unit(src);
    bool s3_on = st && st->i[0] == 3 && rt && sh_kit_skill_active(rt, src->slot);
    double v = (st ? st->f[2] : -0.15) * (s3_on ? (st->f[3] > 0.0 ? st->f[3] : 3.0) : 1.0);
    memset(out_spec, 0, sizeof(*out_spec));
    out_spec->move_mul = fmax(0.05, 1.0 + v);
    return true;
}

static void mostma_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk; (void)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) p->all_in_range = true;
    if (rt) {
        k_range_push(rt, b, u, K_GRID_MOSTMA_S3, 18);
        sh_kit_sync_auras(rt);
    }
}

static void mostma_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason; (void)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) p->all_in_range = false;
    if (rt) {
        k_range_pop(rt, b, u);
        sh_kit_sync_auras(rt);
    }
}

static void mostma_s3_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    ShOpKitState *st = (ShOpKitState *)user_data;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t n = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
    for (int32_t i = 0; i < n; i++) {
        sh_kit_push_from(b, u->slot, foes[i], u->x, u->y, st->i[1], false, false);
    }
}

static void mostma_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    KitAuxSlot *ax = k_aux_get(rt, u->slot, true);
    if (ax) ax->id_count = 0;
    st->f[4] = 0.0;
}

static void mostma_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *user_data) {
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    KitAuxSlot *ax = k_aux_get(rt, u->slot, true);
    int32_t foes[SH_MAX_ENEMIES];
    int32_t n = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, true, foes, SH_MAX_ENEMIES);
    double rem = fmax(0.01, sk->time_left);
    for (int32_t i = 0; i < n; i++) {
        int32_t eid = b->units[foes[i]].id;
        if (ax && !k_aux_has_id(ax, eid)) {
            k_aux_add_id(ax, eid, b->time);
            sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_STUN, rem, 0.0);
        }
    }
    st->f[4] += dt;
    while (st->f[4] + 1e-9 >= 1.0) {
        st->f[4] -= 1.0;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, st->f[0] > 0.0 ? st->f[0] : 1.0);
        o.is_skill = true;
        for (int32_t i = 0; i < n; i++) {
            sh_kit_deal_damage(b, u->slot, foes[i], &o);
        }
    }
}

static bool kit_4_02_mostma(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[2] = k_tbb(ctx, 1, "move_speed", -0.15);
    st->f[3] = k_sbb(ctx, "talent_scale", 3.0);

    /* T0: Caster SP aura */
    sh_kit_register_sp_aura(ctx->rt, u->slot, k_tbb(ctx, 0, "sp_recovery_per_sec", 0.4),
                            mostma_caster_filter, NULL);
    /* T1: Subjective Time Dilation slow aura */
    ShKitAuraCfg ac;
    memset(&ac, 0, sizeof(ac));
    ac.key = "mostma:slow";
    ac.target_side = SH_SIDE_ENEMY;
    ac.area = SH_AURA_AREA_RANGE;
    ac.interval = 0.2;
    ac.mods_fn = mostma_slow_mods;
    ac.user_ctx = st;
    sh_kit_register_aura(ctx->rt, u->slot, &ac);

    if (k_sel(ctx, "skcom_atk_up[3]")) {
        st->i[0] = 1;
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 0.8);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 35.0), k_sbb(ctx, "init_sp", 15.0),
                                    k_sbb(ctx, "duration", 30.0), &sb, NULL, NULL, NULL, st);
    } else if (k_sel(ctx, "skchr_mostma_2")) {
        st->i[0] = 2;
        st->f[0] = k_sbb(ctx, "atk_scale", 1.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 50.0), k_sbb(ctx, "init_sp", 30.0),
                                    k_sbb(ctx, "duration", 7.0), NULL,
                                    mostma_s2_start, NULL, mostma_s2_tick, st);
    } else {
        st->i[0] = 3;
        st->i[1] = (int32_t)floor(k_sbb(ctx, "attack@force", k_sbb(ctx, "force", 0.0)));
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 1.3);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
                                                         k_sbb(ctx, "sp_cost", 80.0), k_sbb(ctx, "init_sp", 50.0),
                                                         k_sbb(ctx, "duration", 27.0), &sb,
                                                         mostma_s3_start, mostma_s3_end, NULL, st);
        k_set_trig_range(sk, K_GRID_MOSTMA_S3, 18);
        if (sk) sk->on_attack = mostma_s3_on_attack;
    }
    return true;
}

/* ---- 4_03 耶拉 (char_4013_kjera, Tier 4 hidden) ---- */
static bool kit_4_03_kjera(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    return kjera_install_common(b, u, ctx, true);
}

/* ---- 4_04 伊内丝 (char_4087_ines) ---- */
static void ines_clear_aspd(ShBattle *b, ShKitRuntime *rt, ShUnit *u, ShOpKitState *st) {
    KitAuxSlot *ax = k_aux_get(rt, u->slot, false);
    if (ax) {
        for (int32_t i = 0; i < ax->id2_count; i++) {
            ShUnit *e = k_unit_by_id(b, ax->ids2[i]);
            if (e) sh_kit_remove_buff_tag(b, e->slot, "ines:aspd");
        }
        ax->id2_count = 0;
    }
    st->f[10] = 0.0;
    sh_kit_remove_buff_tag(b, u->slot, "ines:aspdGain");
}

static void ines_refresh_atk_gain(ShBattle *b, ShUnit *u, ShOpKitState *st, KitAuxSlot *ax) {
    if (!b || !u || !st || !ax) return;
    int32_t alive_cnt = 0;
    for (int32_t i = 0; i < ax->id_count; i++) {
        ShUnit *e = k_unit_by_id(b, ax->ids[i]);
        if (e && e->alive && sh_kit_has_buff(b, e->slot, "ines:atkSteal")) alive_cnt++;
    }
    double max_g = st->f[5] > 0.0 ? st->f[5] : 1e9;
    double gain = fmin(max_g, st->f[4] * (double)alive_cnt);
    if (sh_kit_unit_up(u)) {
        ShKitBuffSpec gp;
        memset(&gp, 0, sizeof(gp));
        gp.atk_flat = gain;
        sh_kit_hold_buff(b, u->slot, u->slot, "ines:atkGain", gain > 0.0, &gp);
    }
}

static const int32_t K_GRID_INES_S2[16] = {
    1, 1,  1, 2,
    0, 0,  0, 1,  0, 2,  0, 3,
   -1, 1, -1, 2
};

static void ines_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ines_clear_aspd(b, rt, u, st);
    if (rt) k_range_push(rt, b, u, K_GRID_INES_S2, 8);
}

static void ines_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) k_range_pop(rt, b, u);
    ines_clear_aspd(b, rt, u, st);
}

static void ines_s2_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (st->f[0] > 0.0) sh_kit_add_dp(b, u->slot, st->f[0]);
    int32_t tgts[1];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, tgts) > 0) {
        double room = st->f[2] - st->f[10];
        if (room > 0.0) {
            double s = fmin(st->f[1], room);
            st->f[10] += s;
            KitAuxSlot *ax = k_aux_get(rt, u->slot, true);
            if (ax) k_aux_add_id2(ax, b->units[tgts[0]].id);
            ShKitBuffSpec ep;
            memset(&ep, 0, sizeof(ep));
            ep.aspd = -s;
            ep.refresh = SH_REFRESH_STACK;
            ep.stacks = 1;
            ep.max_stacks = 16;
            sh_kit_add_buff(b, tgts[0], u->slot, "ines:aspd", &ep);
            ShKitBuffSpec up;
            memset(&up, 0, sizeof(up));
            up.aspd = st->f[10];
            sh_kit_add_buff(b, u->slot, u->slot, "ines:aspdGain", &up);
        }
    }
}

static void ines_s1_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (st->f[0] > 0.0) sh_kit_add_dp(b, u->slot, st->f[0]);
    int32_t tgts[1];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, tgts) > 0) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 1.0);
        o.is_attack = true;
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, tgts[0], &o);
        if (b->units[tgts[0]].alive) {
            KitAuxSlot *ax = k_aux_get(rt, u->slot, true);
            const ShUnitStats *us = sh_unit_stats_fast(b, u);
            if (ax) {
                k_aux_add_dot(ax, tgts[0], b->units[tgts[0]].id, u->slot,
                              st->f[2] > 0.0 ? st->f[2] : 3.0, 1.0,
                              us->atk * (st->f[1] > 0.0 ? st->f[1] : 0.4), SH_DMG_ARTS, false, true);
            }
        }
    }
}

static void ines_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    KitAuxSlot *ax = k_aux_get(rt, u->slot, false);
    if (!ax || !ax->has_tile_bits) return;
    ax->has_tile_bits = false;
    double ax0 = st->f[11], ay0 = st->f[12], bx0 = u->x, by0 = u->y;
    double l2 = (bx0 - ax0) * (bx0 - ax0) + (by0 - ay0) * (by0 - ay0);
    double w = st->f[1] > 0.0 ? st->f[1] : 1.4;
    int32_t hits[SH_MAX_ENEMIES];
    double hit_t[SH_MAX_ENEMIES];
    int32_t hn = 0;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t es = b->enemy_slots[i];
        const ShUnit *e = &b->units[es];
        if (!sh_kit_can_target_enemy(b, u, e, true, false, false)) continue;
        double t = l2 > 1e-9 ? fmax(0.0, fmin(1.0, ((e->x - ax0) * (bx0 - ax0) + (e->y - ay0) * (by0 - ay0)) / l2)) : 0.0;
        double d = sh_body_dist(e, ax0 + t * (bx0 - ax0), ay0 + t * (by0 - ay0));
        if (d <= w + 1e-9) { hits[hn] = es; hit_t[hn] = t; hn++; }
    }
    for (int32_t i = 1; i < hn; i++) {
        int32_t ks = hits[i]; double kt = hit_t[i];
        int32_t j = i - 1;
        while (j >= 0 && hit_t[j] > kt) { hits[j + 1] = hits[j]; hit_t[j + 1] = hit_t[j]; j--; }
        hits[j + 1] = ks; hit_t[j + 1] = kt;
    }
    int32_t mt = st->i[1] > 0 ? st->i[1] : 4;
    int32_t cnt = hn < mt ? hn : mt;
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, st->f[2] > 0.0 ? st->f[2] : 1.1);
    o.is_skill = true;
    for (int32_t i = 0; i < cnt; i++) sh_kit_deal_damage(b, u->slot, hits[i], &o);
}

static void ines_on_damaged(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->source_slot != st->unit_slot || !k_valid(b, hctx->target_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    ShUnit *e = &b->units[hctx->target_slot];
    if (!sh_kit_unit_up(u) || e->side != SH_SIDE_ENEMY) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);

    /* S3: +1 DP per damage instance during S3 */
    if (st->i[0] == 3 && rt && sh_kit_skill_active(rt, u->slot) && hctx->amount > 0.0 && st->f[0] > 0.0) {
        sh_kit_add_dp(b, u->slot, st->f[0]);
    }
    /* T0: Shadow Weave (first damage on each enemy -> bind + steal flat ATK) */
    KitAuxSlot *ax = k_aux_get(rt, u->slot, true);
    if (!ax || k_aux_has_id(ax, e->id)) return;
    k_aux_add_id(ax, e->id, b->time);
    if (!e->alive) return;
    sh_kit_apply_status(b, e->slot, u->slot, SH_STATUS_BIND, st->f[3] > 0.0 ? st->f[3] : 5.0, 0.0);
    if (st->f[4] > 0.0) {
        ShKitBuffSpec sp;
        memset(&sp, 0, sizeof(sp));
        sp.atk_flat = -st->f[4];
        sh_kit_add_buff(b, e->slot, u->slot, "ines:atkSteal", &sp);
        ines_refresh_atk_gain(b, u, st, ax);
    }
}

static void ines_on_death(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || !k_valid(b, hctx->unit_slot)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    KitAuxSlot *ax = k_aux_get(rt, st->unit_slot, true);
    ShUnit *u = &b->units[st->unit_slot];

    if (b->units[hctx->unit_slot].side == SH_SIDE_ENEMY) {
        if (ax) ines_refresh_atk_gain(b, u, st, ax);
        return;
    }
    if (hctx->unit_slot != st->unit_slot) return;

    /* Release stolen ATK buffs */
    if (ax) {
        for (int32_t i = 0; i < ax->id_count; i++) {
            ShUnit *e = k_unit_by_id(b, ax->ids[i]);
            if (e) sh_kit_remove_buff_tag(b, e->slot, "ines:atkSteal");
        }
        ax->id_count = 0;
        /* Leave Shadow Sentry on current range */
        if (u->ally_idx >= 0 && b->ally_ranges) {
            memcpy(ax->tile_bits, b->ally_ranges[u->ally_idx].range_key_bits, sizeof(ax->tile_bits));
            ax->has_tile_bits = true;
            st->f[11] = u->x;
            st->f[12] = u->y;
        }
    }
    /* Module: first retreat shorter respawn */
    if (st->f[7] < 0.0 && !(st->flags & SH_KIT_ST_FLAG_FIRST_RETREAT) && isfinite(u->respawn_at)) {
        st->flags |= SH_KIT_ST_FLAG_FIRST_RETREAT;
        u->respawn_at = u->death_at + (u->respawn_at - u->death_at) * fmax(0.0, 1.0 + st->f[7]);
    }
}

static void ines_on_deploy(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->unit_slot != st->unit_slot || st->i[0] != 3) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShUnit *u = &b->units[st->unit_slot];
    if (st->flags & SH_KIT_ST_FLAG_TRIGGERED) {
        ShSkillRuntime *sk = rt ? sh_kit_skill_rt(rt, u->slot) : NULL;
        if (sk && !sk->active) {
            sk->charges = 1;
            if (sh_skill_rt_cast(sk, b, u) && b->hooks) {
        ShHookCtx sc;
        sh_hook_ctx_init(&sc);
        sc.unit_slot = u->slot;
        sc.source_slot = u->slot;
        if (sh_hooks_has(b->hooks, SH_HOOK_SKILL_START)) sh_hooks_emit(b->hooks, b, SH_HOOK_SKILL_START, &sc);
        if (!sk->active && sk->kind == SH_SK_INSTANT && sh_hooks_has(b->hooks, SH_HOOK_SKILL_END)) {
            sh_hooks_emit(b->hooks, b, SH_HOOK_SKILL_END, &sc);
        }
    }
        }
    } else {
        st->flags |= SH_KIT_ST_FLAG_TRIGGERED;
        sh_kit_retreat_self(rt, b, u->slot, 0.0);
    }
}

static void ines_on_tick(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !k_valid(b, st->unit_slot)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    KitAuxSlot *ax = k_aux_get(rt, st->unit_slot, false);
    double dt = (hctx && hctx->dt > 0.0) ? hctx->dt : b->dt;
    if (ax) k_aux_tick_dots(ax, b, dt);

    /* T1: Shadow Sentry aura (own range + lingering sentry tiles) */
    st->f[13] += dt;
    if (st->f[13] + 1e-9 < 0.2) return;
    st->f[13] = 0.0;
    ShUnit *u = &b->units[st->unit_slot];
    bool live = sh_kit_unit_up(u);
    bool has_sentry = ax && ax->has_tile_bits;
    if (!live && !has_sentry) return;

    uint64_t comb[(SH_TILES + 63) / 64];
    memset(comb, 0, sizeof(comb));
    if (live && u->ally_idx >= 0 && b->ally_ranges) {
        for (int32_t w = 0; w < (SH_TILES + 63) / 64; w++) comb[w] |= b->ally_ranges[u->ally_idx].range_key_bits[w];
    }
    if (has_sentry) {
        for (int32_t w = 0; w < (SH_TILES + 63) / 64; w++) comb[w] |= ax->tile_bits[w];
    }
    ShKitBuffSpec sp;
    memset(&sp, 0, sizeof(sp));
    sp.move_mul = fmax(0.05, 1.0 + st->f[6]);
    sp.flags = SH_FLAG_REVEAL;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t es = b->enemy_slots[i];
        if (k_unit_in_range_bits(&b->units[es], comb)) {
            sh_kit_add_timed_buff(b, es, u->slot, "ines:sentry", 0.3, &sp);
        }
    }
}

static bool kit_4_04_ines(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[3] = k_tbb(ctx, 0, "duration", 5.0);
    st->f[4] = k_tbb(ctx, 0, "steal_atk", 90.0);
    st->f[5] = k_tbb(ctx, 0, "steal_atk_max", 9999.0);
    st->f[6] = k_tbb(ctx, 1, "move_speed", -0.3);
    st->f[7] = k_trbb(ctx, "respawn_time", 0.0);

    k_on(ctx->rt, u->slot, SH_HOOK_DAMAGED, ines_on_damaged, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_DEATH, ines_on_death, st, 20);
    k_on(ctx->rt, u->slot, SH_HOOK_TICK, ines_on_tick, st, 0);

    if (k_sel(ctx, "skchr_ines_1")) {
        st->i[0] = 1;
        st->f[0] = k_sbb(ctx, "cost", 2.0);
        st->f[1] = k_sbb(ctx, "bleed_atk_scale", 0.4);
        st->f[2] = k_sbb(ctx, "bleed_duration", 3.0);
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                   k_sbb(ctx, "sp_cost", 6.0), k_sbb(ctx, "init_sp", 0.0),
                                   true, NULL, ines_s1_on_attack, st);
    } else if (k_sel(ctx, "skchr_ines_3")) {
        st->i[0] = 3;
        st->f[0] = k_sbb(ctx, "cost", 1.0);
        st->f[1] = k_sbb(ctx, "projectile_range", 1.4);
        st->f[2] = k_sbb(ctx, "atk_scale", 1.1);
        st->i[1] = (int32_t)fmax(1.0, floor(k_sbb(ctx, "max_target", 4.0)));
        k_on(ctx->rt, u->slot, SH_HOOK_DEPLOY, ines_on_deploy, st, 0);
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 1.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_NEVER, SH_SP_NONE,
                                    0.0, 0.0, k_sbb(ctx, "duration", 11.0), &sb,
                                    ines_s3_start, NULL, NULL, st);
    } else {
        st->i[0] = 2;
        st->f[0] = k_sbb(ctx, "cost", 1.0);
        st->f[1] = k_sbb(ctx, "attack@steal_atk_speed", 5.0);
        st->f[2] = k_sbb(ctx, "attack@steal_atk_speed_max", 50.0);
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 0.7);
        sb.flags = SH_FLAG_STEALTH;
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
                                                         k_sbb(ctx, "sp_cost", 16.0), k_sbb(ctx, "init_sp", 10.0),
                                                         k_sbb(ctx, "duration", 12.0), &sb,
                                                         ines_s2_start, ines_s2_end, NULL, st);
        if (sk) {
            sk->manual = true;
            sk->on_attack = ines_s2_on_attack;
            k_set_trig_range(sk, K_GRID_INES_S2, 8);
        }
    }
    return true;
}

/* ---- 4_05 蜜蜡 (char_344_beewax) ---- */
static void beewax_sync_regen(ShBattle *b, ShUnit *u, ShOpKitState *st) {
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    bool on = sh_kit_unit_up(u) && !(rt && sh_kit_skill_active(rt, u->slot));
    ShKitBuffSpec rp;
    memset(&rp, 0, sizeof(rp));
    rp.hp_regen_ratio = st->f[2];
    sh_kit_hold_buff(b, u->slot, u->slot, "beewax:regen", on, &rp);
}

static void beewax_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    k_phalanx_set_guard(b, u, true, 2.0, 20.0, st->f[3], st->f[4], false);
    beewax_sync_regen(b, u, st);
    if (!rt) return;

    int32_t ob = sh_kit_spawn_token(rt, u->slot, "token_10011_beewax_oblisk", -1, -1, (ShDir)u->dir, NULL);
    if (ob >= 0 && k_valid(b, ob)) {
        ShUnit *obu = &b->units[ob];
        int32_t foes[SH_MAX_ENEMIES];
        int32_t n = sh_kit_enemies_in_radius(b, u->slot, obu->x, obu->y, 1.5, true, false, false, foes, SH_MAX_ENEMIES);
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, st->f[0] > 0.0 ? st->f[0] : 2.0);
        o.is_skill = true;
        for (int32_t i = 0; i < n; i++) {
            sh_kit_deal_damage(b, u->slot, foes[i], &o);
            if (b->units[foes[i]].alive && st->f[1] > 0.0) {
                sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_STUN, st->f[1], 0.0);
            }
        }
    }
}

static void beewax_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    ShOpKitState *st = (ShOpKitState *)user_data;
    k_phalanx_set_guard(b, u, false, 2.0, 20.0, st->f[3], st->f[4], false);
    beewax_sync_regen(b, u, st);
}

static bool kit_4_05_beewax(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    st->f[0] = k_sbb(ctx, "atk_scale", 2.0);
    st->f[1] = k_sbb(ctx, "stun", 1.0);
    st->f[2] = k_tbb(ctx, 0, "hp_recovery_per_sec_by_max_hp_ratio", 0.04);
    st->f[3] = k_trbb(ctx, "soil_e_002[buff].def", 0.0);
    st->f[4] = k_trbb(ctx, "soil_e_002[buff].magic_resistance", 0.0);

    k_phalanx_set_guard(b, u, false, 2.0, 20.0, st->f[3], st->f[4], false);
    beewax_sync_regen(b, u, st);

    sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SEARCH, SH_SP_TIME,
                                k_sbb(ctx, "sp_cost", 25.0), k_sbb(ctx, "init_sp", 15.0),
                                k_sbb(ctx, "duration", 20.0), NULL,
                                beewax_s2_start, beewax_s2_end, NULL, st);
    return true;
}

/* ---- 4_06 寒芒克洛丝 (char_1021_kroos2) ---- */
static void kroos2_sk_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    st->i[1] = 0; /* kroosHits */
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) { st->i[3] = p->multi_hit; p->multi_hit = 2; }
}

static void kroos2_sk_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) p->multi_hit = st->i[3] > 0 ? st->i[3] : 1;
}

static void kroos2_on_hit(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->source_slot != st->unit_slot || !k_valid(b, hctx->target_slot)) return;
    if (b->units[hctx->target_slot].side != SH_SIDE_ENEMY) return;
    if (sh_rng_chance(&b->rng, st->f[0])) {
        hctx->amount *= st->f[1];
        st->flags |= SH_KIT_ST_FLAG_TRIGGERED;
    } else {
        st->flags &= ~SH_KIT_ST_FLAG_TRIGGERED;
    }
}

static void kroos2_on_damaged(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->source_slot != st->unit_slot || !k_valid(b, hctx->target_slot)) return;
    if (b->units[hctx->target_slot].side != SH_SIDE_ENEMY) return;
    if (st->i[0] == 2) {
        ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
        if (rt && sh_kit_skill_active(rt, st->unit_slot)) {
            st->i[1]++;
            if (st->i[1] >= st->i[2]) {
                ShAttackProfile *p = k_prof_mut(b, &b->units[st->unit_slot]);
                if (p && p->multi_hit < 4) p->multi_hit = 4;
            }
        }
    }
    if (st->flags & SH_KIT_ST_FLAG_TRIGGERED) {
        st->flags &= ~SH_KIT_ST_FLAG_TRIGGERED;
        if (b->units[hctx->target_slot].alive && st->f[2] > 0.0) {
            sh_kit_apply_status(b, hctx->target_slot, st->unit_slot, SH_STATUS_STUN, st->f[2], 0.0);
        }
    }
}

static bool kit_4_06_kroos2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    st->f[0] = k_tbb(ctx, 0, "prob", 0.2);
    st->f[1] = k_tbb(ctx, 0, "atk_scale", 1.5);
    st->f[2] = k_tbb(ctx, 0, "stun", 0.2);

    k_on(ctx->rt, u->slot, SH_HOOK_HIT, kroos2_on_hit, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_DAMAGED, kroos2_on_damaged, st, 0);

    if (k_sel(ctx, "skchr_kroos2_1")) {
        st->i[0] = 1;
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 0.4);
        sb.flags = SH_FLAG_CAMOU;
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                    k_sbb(ctx, "sp_cost", 30.0), k_sbb(ctx, "init_sp", 15.0),
                                    k_sbb(ctx, "duration", 20.0), &sb,
                                    kroos2_sk_start, kroos2_sk_end, NULL, st);
    } else {
        st->i[0] = 2;
        st->i[2] = (int32_t)fmax(1.0, floor(k_sbb(ctx, "attack@max_stack_count", 40.0)));
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.bat_pct = k_bat_flat(b, u, k_sbb(ctx, "base_attack_time", -0.25));
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 30.0), k_sbb(ctx, "init_sp", 15.0),
                                    k_sbb(ctx, "duration", 30.0), &sb,
                                    kroos2_sk_start, kroos2_sk_end, NULL, st);
    }
    return true;
}

/* ---- 4_07 风笛 (char_222_bpipe) ---- */
static void bpipe_on_deploy(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || !k_valid(b, hctx->unit_slot)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!rt) return;
    const ShUnit *u = &b->units[st->unit_slot];
    const ShUnit *a = &b->units[hctx->unit_slot];
    if (a->side != SH_SIDE_ALLY || a->kind != SH_KIND_OP || a->player_idx != u->player_idx) return;
    if (!k_is_pioneer_unit(b, rt, a)) return;
    sh_kit_grant_sp(rt, a->slot, st->f[3] > 0.0 ? st->f[3] : 6.0, SH_SP_REASON_INIT);
}

static void bpipe_on_hit(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->source_slot != st->unit_slot || !k_valid(b, hctx->target_slot)) return;
    ShUnit *e = &b->units[hctx->target_slot];
    if (e->side != SH_SIDE_ENEMY) return;
    /* CHG-Y module: low HP bonus */
    if (st->f[4] > 0.0 && st->f[5] > 0.0 && k_hp_ratio(b, e) < st->f[4]) {
        hctx->amount *= st->f[5];
    }
    /* T0: Precision Loading crit + extra target */
    if (st->f[1] > 0.0 && sh_rng_chance(&b->rng, st->f[1])) {
        hctx->amount *= st->f[2];
        int32_t foes[SH_MAX_ENEMIES];
        int32_t n = sh_kit_enemies_in_range(b, st->unit_slot, NULL, 0, false, true, false, foes, SH_MAX_ENEMIES);
        for (int32_t i = 0; i < n; i++) {
            if (foes[i] != hctx->target_slot && b->units[foes[i]].alive) {
                ShKitDmgOpts o;
                sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, st->f[2]);
                o.emit_hooks = false;
                sh_kit_deal_damage(b, st->unit_slot, foes[i], &o);
                break;
            }
        }
    }
}

static void bpipe_s2_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    ShOpKitState *st = (ShOpKitState *)user_data;
    int32_t tgts[1];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, false, true, tgts) > 0) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, st->f[0] > 0.0 ? st->f[0] : 1.45);
        o.is_attack = true;
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, tgts[0], &o);
    }
}

static void bpipe_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) { st->i[0] = p->multi_hit; p->multi_hit = 3; }
}

static void bpipe_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) p->multi_hit = st->i[0] > 0 ? st->i[0] : 1;
}

static bool kit_4_07_bpipe(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    st->f[1] = k_tbb(ctx, 0, "prob", 0.25);
    st->f[2] = k_tbb(ctx, 0, "atk_scale", 1.3);
    st->f[3] = k_tbb(ctx, 1, "sp", 6.0);
    st->f[4] = k_trbb(ctx, "hp_ratio", 0.0);
    st->f[5] = k_trbb(ctx, "atk_scale", 0.0);

    k_on(ctx->rt, u->slot, SH_HOOK_HIT, bpipe_on_hit, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_DEPLOY, bpipe_on_deploy, st, 0);
    /* Grant initial SP immediately to already-deployed Vanguards */
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t as = b->ally_slots[i];
        const ShUnit *a = &b->units[as];
        if (sh_kit_unit_up(a) && a->player_idx == u->player_idx && k_is_pioneer_unit(b, ctx->rt, a)) {
            sh_kit_grant_sp(ctx->rt, as, st->f[3], SH_SP_REASON_INIT);
        }
    }

    if (k_sel(ctx, "skcom_quickattack[3]")) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 0.35);
        sb.aspd = k_sbb(ctx, "attack_speed", 35.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 35.0), k_sbb(ctx, "init_sp", 15.0),
                                    k_sbb(ctx, "duration", 30.0), &sb, NULL, NULL, NULL, st);
    } else if (k_sel(ctx, "skchr_bpipe_3")) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 1.0);
        sb.def_pct = k_sbb(ctx, "def", 1.0);
        sb.block_cnt = k_sbb(ctx, "block_cnt", 1.0);
        sb.bat_pct = k_bat_flat(b, u, k_sbb(ctx, "base_attack_time", 0.7));
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 40.0), k_sbb(ctx, "init_sp", 25.0),
                                    k_sbb(ctx, "duration", 20.0), &sb,
                                    bpipe_s3_start, bpipe_s3_end, NULL, st);
    } else {
        st->f[0] = k_sbb(ctx, "atk_scale", 1.45);
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                   k_sbb(ctx, "sp_cost", 5.0), k_sbb(ctx, "init_sp", 0.0),
                                   3, true, NULL, NULL, bpipe_s2_attack, st);
    }
    return true;
}

/* ---- 4_08 瑰盐 (char_4163_rosesa) ---- */
static void rosesa_on_hit(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || !k_valid(b, hctx->target_slot)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShUnit *u = &b->units[st->unit_slot];
    ShUnit *t = &b->units[hctx->target_slot];
    if (!rt || !sh_kit_unit_up(u) || !sh_kit_skill_active(rt, u->slot)) return;
    if (t->side != SH_SIDE_ALLY || t->kind != SH_KIND_OP) return;
    if (hctx->dmg_type != SH_DMG_PHYS && hctx->dmg_type != SH_DMG_ARTS) return;
    if (!k_in_unit_range(b, u, t)) return;
    hctx->mul *= st->f[0];
    st->flags |= SH_KIT_ST_FLAG_TRIGGERED;
    st->i[0] = hctx->target_slot;
    st->i[1] = hctx->source_slot;
}

static void rosesa_on_damaged(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || !(st->flags & SH_KIT_ST_FLAG_TRIGGERED)) return;
    if (hctx->target_slot != st->i[0]) return;
    st->flags &= ~SH_KIT_ST_FLAG_TRIGGERED;
    if (!(hctx->amount > 0.0) || !k_valid(b, hctx->target_slot) || !b->units[hctx->target_slot].alive) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    KitAuxSlot *ax = k_aux_get(rt, st->unit_slot, true);
    if (!ax) return;
    double scale = fmax(1e-6, st->f[0]);
    double total = (hctx->amount * (1.0 - scale)) / scale;
    double fin = st->f[1] > 0.0 ? st->f[1] : 5.0;
    double iv = st->f[2] > 0.1 ? st->f[2] : 1.0;
    double per = total / fmax(1.0, round(fin / iv));
    k_aux_add_dot(ax, hctx->target_slot, b->units[hctx->target_slot].id,
                  st->i[1], fin, iv, per, SH_DMG_TRUE, true, false);
}

static void rosesa_on_tick(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    KitAuxSlot *ax = k_aux_get(rt, st->unit_slot, false);
    if (ax) k_aux_tick_dots(ax, b, (hctx && hctx->dt > 0.0) ? hctx->dt : b->dt);
}

static bool kit_4_08_rosesa(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    st->f[0] = k_sbb(ctx, "attack@damage_scale", 0.8);
    st->f[1] = k_sbb(ctx, "attack@final_duration", 5.0);
    st->f[2] = fmax(0.1, k_sbb(ctx, "attack@interval", 1.0));

    /* T0: own ATK -5%, ally ops in range +15% healing received */
    ShKitBuffSpec self_p;
    memset(&self_p, 0, sizeof(self_p));
    self_p.atk_pct = k_tbb(ctx, 0, "atk", -0.05);
    self_p.persist = true;
    sh_kit_add_buff(b, u->slot, u->slot, "rosesa:t1", &self_p);

    ShKitAuraCfg ac;
    memset(&ac, 0, sizeof(ac));
    ac.key = "rosesa:heal";
    ac.target_side = SH_SIDE_ALLY;
    ac.area = SH_AURA_AREA_RANGE;
    ac.interval = 0.2;
    ac.include_self = true;
    ac.ops_only = true;
    ac.spec.healing_taken_mul = k_tbb(ctx, 0, "heal_scale", 1.15);
    sh_kit_register_aura(ctx->rt, u->slot, &ac);

    k_on(ctx->rt, u->slot, SH_HOOK_HIT, rosesa_on_hit, st, -5);
    k_on(ctx->rt, u->slot, SH_HOOK_DAMAGED, rosesa_on_damaged, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_TICK, rosesa_on_tick, st, 0);

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    sb.bat_pct = k_bat_flat(b, u, k_sbb(ctx, "base_attack_time", -0.6));
    sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
                                k_sbb(ctx, "sp_cost", 40.0), k_sbb(ctx, "init_sp", 20.0),
                                k_sbb(ctx, "duration", 20.0), &sb, NULL, NULL, NULL, st);
    return true;
}

/* ---- 4_09 水月 (char_437_mizuki) ---- */
static void mizuki_trigger_t0(ShBattle *b, ShUnit *u, ShOpKitState *st, bool is_skill_atk) {
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    bool act = rt && sh_kit_skill_active(rt, u->slot) && (st->i[0] == 2 || st->i[0] == 3);
    int32_t n = st->i[1] + (act ? st->i[2] : 0);
    if (n < 1) n = 1;
    double mul = (st->i[0] == 1 && is_skill_atk) ? st->f[2] : 1.0;

    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, false, true, false, foes, SH_MAX_ENEMIES);
    sh_kit_sort_targets(b, u->slot, foes, fn, SH_SORT_LOWEST_HP);
    int32_t take = fn < n ? fn : n;
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, st->f[3] * mul);
    o.is_talent = true;
    for (int32_t i = 0; i < take; i++) {
        sh_kit_deal_damage(b, u->slot, foes[i], &o);
        if (!act || !b->units[foes[i]].alive) continue;
        if (st->i[0] == 2 && st->f[1] > 0.0) sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_BIND, st->f[1], 0.0);
        else if (st->i[0] == 3 && st->f[1] > 0.0) sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_STUN, st->f[1], 0.0);
    }
    if (st->i[0] == 3 && act && fn < 3 && st->f[6] > 0.0) {
        const ShUnitStats *us = sh_unit_stats_fast(b, u);
        sh_deal_hp_lose(b, -1, u->slot, us->max_hp * st->f[6]);
    }
}

static void mizuki_on_tick(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    (void)hctx;
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (!sh_kit_unit_up(u)) return;

    /* Trigger T0 on native attacks */
    if (u->stat_attacks > st->i[3]) {
        int32_t d = u->stat_attacks - st->i[3];
        st->i[3] = u->stat_attacks;
        for (int32_t k = 0; k < d; k++) mizuki_trigger_t0(b, u, st, false);
    }
    /* T1: ATK +10% while an enemy in range < 50% HP */
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, true, foes, SH_MAX_ENEMIES);
    bool low = false;
    for (int32_t i = 0; i < fn; i++) {
        if (k_hp_ratio(b, &b->units[foes[i]]) < st->f[4]) { low = true; break; }
    }
    ShKitBuffSpec tp;
    memset(&tp, 0, sizeof(tp));
    tp.atk_pct = st->f[5];
    sh_kit_hold_buff(b, u->slot, u->slot, "mizuki:t2", low, &tp);
}

static void mizuki_s1_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, st->f[0] > 0.0 ? st->f[0] : 2.0);
    o.is_attack = true;
    o.is_skill = true;
    sh_kit_deal_in_range(b, u->slot, NULL, 0, &o, false, true, 0, NULL);
    mizuki_trigger_t0(b, u, st, true);
}

static void mizuki_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk; (void)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) k_range_push(rt, b, u, K_GRID_X2_21, 21);
}

static void mizuki_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason; (void)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) k_range_pop(rt, b, u);
}

static bool kit_4_09_mizuki(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    st->i[1] = (int32_t)fmax(1.0, floor(k_tbb(ctx, 0, "attack@max_target", 1.0)));
    st->f[3] = k_tbb(ctx, 0, "attack@mizuki_t_1.atk_scale", 0.5);
    st->f[4] = k_tbb(ctx, 1, "hp_ratio", 0.5);
    st->f[5] = k_tbb(ctx, 1, "atk", 0.1);
    st->i[3] = u->stat_attacks;

    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) p->all_in_range = true;

    k_on(ctx->rt, u->slot, SH_HOOK_TICK, mizuki_on_tick, st, 0);

    double ms = k_mbb(ctx, "move_speed", 0.0);
    if (ms < 0.0) {
        ShTraitModSpec tm;
        memset(&tm, 0, sizeof(tm));
        tm.kind = SH_TRAIT_MOD_RANGE_SLOW;
        tm.value = -ms;
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }

    if (k_sel(ctx, "skchr_mizuki_1")) {
        st->i[0] = 1;
        st->f[0] = k_sbb(ctx, "atk_scale", 2.0);
        st->f[2] = k_sbb(ctx, "talent_scale", 2.0);
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                   k_sbb(ctx, "sp_cost", 8.0), k_sbb(ctx, "init_sp", 0.0),
                                   2, true, NULL, NULL, mizuki_s1_attack, st);
    } else if (k_sel(ctx, "skchr_mizuki_3")) {
        st->i[0] = 3;
        st->i[2] = (int32_t)fmax(1.0, floor(k_sbb(ctx, "attack@max_target", 2.0)));
        st->f[1] = k_sbb(ctx, "attack@stun", 0.7);
        st->f[6] = k_sbb(ctx, "attack@hp_ratio", 0.15);
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 1.2);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 50.0), k_sbb(ctx, "init_sp", 30.0),
                                    k_sbb(ctx, "duration", 30.0), &sb,
                                    mizuki_s3_start, mizuki_s3_end, NULL, st);
        k_set_trig_range(sk, K_GRID_MIZUKI_S3, 19);
    } else {
        st->i[0] = 2;
        st->i[2] = (int32_t)fmax(1.0, floor(k_sbb(ctx, "attack@max_target", 1.0)));
        st->f[1] = k_sbb(ctx, "attack@unmovable", 0.8);
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 0.5);
        sb.bat_pct = k_bat_flat(b, u, k_sbb(ctx, "base_attack_time", -0.7));
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 20.0), k_sbb(ctx, "init_sp", 10.0),
                                    k_sbb(ctx, "duration", 20.0), &sb, NULL, NULL, NULL, st);
    }
    return true;
}

/* ---- 4_10 阿罗玛 (char_446_aroma) ---- */
static void aroma_on_hit(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->source_slot != st->unit_slot || !k_valid(b, hctx->target_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    ShUnit *e = &b->units[hctx->target_slot];
    if (e->side != SH_SIDE_ENEMY) return;

    /* T0: first attack on enemy -> shared mark, mul, levitate */
    if (!sh_kit_has_buff(b, e->slot, "aroma:bubbled")) {
        ShKitBuffSpec mk;
        memset(&mk, 0, sizeof(mk));
        sh_kit_add_buff(b, e->slot, u->slot, "aroma:bubbled", &mk);
        ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
        KitAuxSlot *ax = k_aux_get(rt, u->slot, true);
        if (ax) k_aux_add_id(ax, e->id, b->time);
        if (st->f[1] > 0.0) hctx->mul *= st->f[1];
        if (st->f[2] > 0.0) sh_kit_apply_status(b, e->slot, u->slot, SH_STATUS_LEVITATE, st->f[2], 0.0);
    }
    /* Module distance scaling */
    if (st->f[3] > 0.0) {
        double d = sh_hypot_fast(e->x - u->x, e->y - u->y);
        double lo = st->f[4], hi = st->f[5] > lo ? st->f[5] : (lo + 4.0);
        double frac = fmax(0.0, fmin(1.0, (d - lo) / fmax(1e-6, hi - lo)));
        hctx->mul *= (1.0 + st->f[3] * frac);
    }
}

static void aroma_on_death(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->unit_slot != st->unit_slot) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    KitAuxSlot *ax = k_aux_get(rt, st->unit_slot, false);
    if (!ax) return;
    for (int32_t i = 0; i < ax->id_count; i++) {
        ShUnit *e = k_unit_by_id(b, ax->ids[i]);
        if (e) sh_kit_remove_buff_tag(b, e->slot, "aroma:bubbled");
    }
    ax->id_count = 0;
}

static void aroma_on_tick(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    (void)hctx;
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || st->i[0] != 2 || !k_valid(b, st->unit_slot)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    KitAuxSlot *ax = k_aux_get(rt, st->unit_slot, true);
    if (!ax) return;
    ShUnit *u = &b->units[st->unit_slot];

    /* Track any currently levitating enemy in ids2 */
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t es = b->enemy_slots[i];
        ShUnit *e = &b->units[es];
        if (!e->alive) continue;
        if (sh_unit_stats_fast(b, e)->flags & SH_FLAG_LEVITATE) {
            k_aux_add_id2(ax, e->id);
        }
    }
    /* Check if any tracked enemy just landed */
    int32_t w = 0;
    for (int32_t i = 0; i < ax->id2_count; i++) {
        ShUnit *e = k_unit_by_id(b, ax->ids2[i]);
        if (!e || !e->alive) continue;
        if (sh_unit_stats_fast(b, e)->flags & SH_FLAG_LEVITATE) {
            ax->ids2[w++] = ax->ids2[i];
            continue;
        }
        if (rt && sh_kit_unit_up(u) && sh_kit_skill_active(rt, u->slot) && k_in_unit_range(b, u, e)) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, st->f[0] > 0.0 ? st->f[0] : 0.65);
            o.is_skill = true;
            sh_kit_deal_damage(b, u->slot, e->slot, &o);
        }
    }
    ax->id2_count = w;
}

static void aroma_s1_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    ShOpKitState *st = (ShOpKitState *)user_data;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t n = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, st->f[0] > 0.0 ? st->f[0] : 1.5);
    o.is_attack = true;
    o.is_skill = true;
    ShKitDmgOpts fly_o;
    sh_kit_dmg_opts_default(&fly_o, SH_DMG_ARTS, st->f[6] > 0.0 ? st->f[6] : 0.55);
    fly_o.is_skill = true;
    for (int32_t i = 0; i < n; i++) {
        sh_kit_deal_damage(b, u->slot, foes[i], &o);
        if (b->units[foes[i]].alive && sh_unit_is_flying_fast(b, &b->units[foes[i]])) {
            sh_kit_deal_damage(b, u->slot, foes[i], &fly_o);
        }
    }
}

static bool kit_4_10_aroma(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[1] = k_tbb(ctx, 0, "damage_scale", 1.1);
    st->f[2] = k_tbb(ctx, 0, "levitate_duration", 2.5);
    st->f[3] = k_trbb(ctx, "damage_scale", 0.0);
    st->f[4] = k_trbb(ctx, "min_dist", 0.0);
    st->f[5] = k_trbb(ctx, "max_dist", 4.0);

    k_on(ctx->rt, u->slot, SH_HOOK_HIT, aroma_on_hit, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_DEATH, aroma_on_death, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_TICK, aroma_on_tick, st, 0);

    if (k_sel(ctx, "skchr_aroma_1")) {
        st->i[0] = 1;
        st->f[0] = k_sbb(ctx, "atk_scale", 1.5);
        st->f[6] = k_sbb(ctx, "atk_scale_to_fly", 0.55);
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                   k_sbb(ctx, "sp_cost", 8.0), k_sbb(ctx, "init_sp", 0.0),
                                   2, true, NULL, NULL, aroma_s1_attack, st);
    } else {
        st->i[0] = 2;
        st->f[0] = k_sbb(ctx, "attack@atk_scale_when_fly_finish", 0.65);
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 0.6);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 30.0), k_sbb(ctx, "init_sp", 15.0),
                                    k_sbb(ctx, "duration", 25.0), &sb, NULL, NULL, NULL, st);
    }
    return true;
}

/* ---- 4_11 凯瑟琳 (char_4162_cathy) ---- */
static bool cathy_shield_filter(const ShBattle *b, const ShUnit *src, const ShUnit *target, void *user_ctx) {
    (void)user_ctx;
    if (!target || target == src || target->kind != SH_KIND_OP) return false;
    return sh_kit_has_buff(b, target->slot, "cathy:shield");
}

static void cathy_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk; (void)user_data;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) p->no_attack = true;
}

static void cathy_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason; (void)user_data;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) p->no_attack = false;
}

static bool kit_4_11_cathy(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    if (k_sel(ctx, "skchr_cathy_1")) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "s1_atk", 0.08);
        sb.def_pct = k_sbb(ctx, "s1_def", 0.08);
        sh_kit_setup_skill_passive(ctx->rt, u->slot, &sb, NULL, NULL, st);

        ShKitAuraCfg ac;
        memset(&ac, 0, sizeof(ac));
        ac.key = "cathy:forge";
        ac.target_side = SH_SIDE_ALLY;
        ac.area = SH_AURA_AREA_GLOBAL;
        ac.interval = 0.2;
        ac.include_self = false;
        ac.ops_only = true;
        ac.filter_fn = cathy_shield_filter;
        ac.spec.atk_pct = sb.atk_pct;
        ac.spec.def_pct = sb.def_pct;
        sh_kit_register_aura(ctx->rt, u->slot, &ac);
    } else {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.hp_pct = k_sbb(ctx, "max_hp", 0.5);
        sb.def_pct = k_sbb(ctx, "def", 0.8);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 30.0), k_sbb(ctx, "init_sp", 15.0),
                                    k_sbb(ctx, "duration", 25.0), &sb,
                                    cathy_s2_start, cathy_s2_end, NULL, st);
    }
    return true;
}

/* ---- 4_12 歌蕾蒂娅 (char_474_glady) ---- */
static void glady_drag_dmg(ShBattle *b, ShUnit *u, ShOpKitState *st, int32_t eslot, double moved) {
    if (!(moved > 0.0) || !(st->f[6] > 0.0) || !k_valid(b, eslot) || !b->units[eslot].alive) return;
    double dist = st->f[7] > 1e-6 ? st->f[7] : 1.0;
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, 1.0);
    o.flat_amount = st->f[6] * moved / dist;
    o.is_skill = true;
    sh_kit_deal_damage(b, u->slot, eslot, &o);
}

static void glady_pull_self(ShBattle *b, ShUnit *u, ShOpKitState *st, int32_t eslot, int32_t force) {
    if (!k_valid(b, eslot) || !b->units[eslot].alive) return;
    int32_t eff_f = force;
    if (st->f[8] > 0.0 && st->i[3] > 0) {
        double d = sh_hypot_fast(b->units[eslot].x - u->x, b->units[eslot].y - u->y);
        if (d > st->f[8] + 1e-9) eff_f += st->i[3];
    }
    double moved = sh_kit_pull_to_front(b, u->slot, eslot, eff_f);
    glady_drag_dmg(b, u, st, eslot, moved);
}

static bool glady_abyssal_filter(const ShBattle *b, const ShUnit *src, const ShUnit *target, void *user_ctx) {
    (void)b; (void)user_ctx;
    ShKitRuntime *rt = sh_kit_runtime_for_unit(src);
    return target && (target == src || k_is_abyssal(rt, target->slot));
}

static void glady_on_hit(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || !k_valid(b, hctx->target_slot)) return;
    /* T1: bonus damage vs weight <= 3 */
    if (hctx->source_slot == st->unit_slot && b->units[hctx->target_slot].side == SH_SIDE_ENEMY) {
        if (sh_unit_stats_fast(b, &b->units[hctx->target_slot])->mass_level <= st->f[4] && st->f[5] > 0.0) {
            hctx->amount *= st->f[5];
        }
    }
}

static void glady_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    ShOpKitState *st = (ShOpKitState *)user_data;
    int32_t tgts[1];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_FARTHEST_SRC, 1, true, false, tgts) <= 0) {
        st->flags &= ~SH_KIT_ST_FLAG_ACTIVE;
        return;
    }
    int32_t ts = tgts[0];
    st->flags |= SH_KIT_ST_FLAG_ACTIVE;
    st->f[10] = b->units[ts].x;
    st->f[11] = b->units[ts].y;
    st->f[12] = 0.0;
    sh_kit_apply_status(b, ts, u->slot, SH_STATUS_BIND, sk->duration, 0.0);
}

static void glady_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    if (!(st->flags & SH_KIT_ST_FLAG_ACTIVE)) return;
    double tx = st->f[10], ty = st->f[11];
    int32_t inside[SH_MAX_ENEMIES];
    int32_t n = sh_kit_enemies_in_radius(b, u->slot, tx, ty, 1.5, true, false, false, inside, SH_MAX_ENEMIES);
    ShKitBuffSpec sl;
    memset(&sl, 0, sizeof(sl));
    sl.move_mul = fmax(0.05, 1.0 + st->f[2]);
    for (int32_t i = 0; i < n; i++) {
        sh_kit_add_timed_buff(b, inside[i], u->slot, "glady:slow", 0.25, &sl);
    }
    st->f[12] += dt;
    double iv = st->f[1] > 0.1 ? st->f[1] : 1.5;
    if (st->f[12] + 1e-9 < iv) return;
    st->f[12] -= iv;
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, st->f[0] > 0.0 ? st->f[0] : 0.85);
    o.is_skill = true;
    for (int32_t i = 0; i < n; i++) {
        sh_kit_deal_damage(b, u->slot, inside[i], &o);
        if (b->units[inside[i]].alive) {
            double moved = sh_kit_pull_toward_point(b, u->slot, inside[i], tx, ty, st->i[1], 0.05);
            glady_drag_dmg(b, u, st, inside[i], moved);
        }
    }
}

static void glady_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    if (!(st->flags & SH_KIT_ST_FLAG_ACTIVE)) return;
    st->flags &= ~SH_KIT_ST_FLAG_ACTIVE;
    if (reason == SH_SK_END_DEATH || !sh_kit_unit_up(u)) return;
    int32_t inside[SH_MAX_ENEMIES];
    int32_t n = sh_kit_enemies_in_radius(b, u->slot, st->f[10], st->f[11], 1.0, true, false, false, inside, SH_MAX_ENEMIES);
    for (int32_t i = 0; i < n; i++) glady_pull_self(b, u, st, inside[i], st->i[1]);
}

static void glady_s1_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    ShOpKitState *st = (ShOpKitState *)user_data;
    int32_t tgts[1];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, tgts) > 0) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, st->f[0] > 0.0 ? st->f[0] : 1.5);
        o.is_attack = true;
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, tgts[0], &o);
        glady_pull_self(b, u, st, tgts[0], st->i[1]);
    }
}

static void glady_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) k_range_push(rt, b, u, K_GRID_GLADY_S2, 10);
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) {
        st->i[2] = p->max_targets;
        p->max_targets = st->i[4] > 0 ? st->i[4] : 2;
        p->dmg_mul = st->f[0] > 0.0 ? st->f[0] : 1.35;
    }
}

static void glady_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) k_range_pop(rt, b, u);
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) {
        p->max_targets = st->i[2] > 0 ? st->i[2] : 1;
        p->dmg_mul = 1.0;
    }
}

static void glady_s2_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    ShOpKitState *st = (ShOpKitState *)user_data;
    int32_t tgts[4];
    int32_t mt = st->i[4] > 0 ? st->i[4] : 2;
    int32_t n = sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, mt > 4 ? 4 : mt, true, false, tgts);
    for (int32_t i = 0; i < n; i++) glady_pull_self(b, u, st, tgts[i], st->i[1]);
}

static bool kit_4_12_glady(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    st->f[4] = k_tbb(ctx, 1, "value", 3.0);
    st->f[5] = k_tbb(ctx, 1, "atk_scale", 1.3);
    st->f[6] = k_trbb(ctx, "value", 0.0);
    st->f[7] = k_trbb(ctx, "dist", 1.0);
    st->f[8] = k_mbb(ctx, "skill@range_radius", k_mbb(ctx, "attack@range_radius", 0.0));
    st->i[3] = (int32_t)floor(k_mbb(ctx, "skill@delta_force", k_mbb(ctx, "attack@delta_force", 0.0)));

    /* T0: Abyssal Hunter regen aura */
    ShKitAuraCfg ac;
    memset(&ac, 0, sizeof(ac));
    ac.key = "glady:tide";
    ac.target_side = SH_SIDE_ALLY;
    ac.area = SH_AURA_AREA_GLOBAL;
    ac.interval = 0.2;
    ac.include_self = true;
    ac.filter_fn = glady_abyssal_filter;
    ac.spec.hp_regen_ratio = k_tbb(ctx, 0, "hp_recovery_per_sec_by_max_hp_ratio", 0.025);
    sh_kit_register_aura(ctx->rt, u->slot, &ac);

    k_on(ctx->rt, u->slot, SH_HOOK_HIT, glady_on_hit, st, 0);

    if (k_sel(ctx, "skchr_glady_1")) {
        st->i[0] = 1;
        st->f[0] = k_sbb(ctx, "atk_scale", 1.5);
        st->i[1] = (int32_t)floor(k_sbb(ctx, "force", 1.0));
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                   k_sbb(ctx, "sp_cost", 5.0), k_sbb(ctx, "init_sp", 0.0),
                                   3, true, NULL, NULL, glady_s1_attack, st);
    } else if (k_sel(ctx, "skchr_glady_2")) {
        st->i[0] = 2;
        st->f[0] = k_sbb(ctx, "attack@atk_scale", 1.35);
        st->i[1] = (int32_t)floor(k_sbb(ctx, "attack@force", 1.0));
        st->i[4] = (int32_t)fmax(1.0, floor(k_sbb(ctx, "attack@max_target", 2.0)));
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.bat_pct = k_bat_flat(b, u, k_sbb(ctx, "base_attack_time", 0.5));
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
                                                         k_sbb(ctx, "sp_cost", 25.0), k_sbb(ctx, "init_sp", 10.0),
                                                         k_sbb(ctx, "duration", 20.0), &sb,
                                                         glady_s2_start, glady_s2_end, NULL, st);
        k_set_trig_range(sk, K_GRID_GLADY_S2, 10);
        if (sk) sk->on_attack = glady_s2_on_attack;
    } else {
        st->i[0] = 3;
        st->f[0] = k_sbb(ctx, "atk_scale", 0.85);
        st->f[1] = fmax(0.1, k_sbb(ctx, "interval", 1.5));
        st->f[2] = k_sbb(ctx, "move_speed", -0.5);
        st->i[1] = (int32_t)floor(k_sbb(ctx, "force", k_sbb(ctx, "attack@force", 1.0)));
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 30.0), k_sbb(ctx, "init_sp", 15.0),
                                    k_sbb(ctx, "duration", 9.0), NULL,
                                    glady_s3_start, glady_s3_end, glady_s3_tick, st);
    }
    return true;
}

/* ---- 4_13 灵知 (char_206_gnosis) ---- */
static void gnosis_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    ShOpKitState *st = (ShOpKitState *)user_data;
    bool charged = k_is_charged(sk);
    int32_t foes[SH_MAX_ENEMIES];
    int32_t n = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, st->f[0] > 0.0 ? st->f[0] : 1.3);
    o.is_skill = true;
    double cd = st->f[1] > 0.0 ? st->f[1] : 2.5;
    st->i[4] = 1; /* suppress T0 normal-attack chill during S2 skill blast */
    for (int32_t i = 0; i < n; i++) {
        sh_kit_deal_damage(b, u->slot, foes[i], &o);
        if (!b->units[foes[i]].alive) continue;
        sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_COLD, cd, 0.0);
        if (charged && b->units[foes[i]].alive) {
            sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_COLD, cd, 0.0);
        }
    }
    st->i[4] = 0;
}

static void gnosis_s1_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    ShOpKitState *st = (ShOpKitState *)user_data;
    int32_t tgts[1];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, tgts) > 0) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, st->f[0] > 0.0 ? st->f[0] : 1.35);
        o.is_attack = true;
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, tgts[0], &o);
    }
}

static void gnosis_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    KitAuxSlot *ax = k_aux_get(rt, u->slot, true);
    if (ax) ax->id_count = 0;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) { st->i[2] = p->max_targets; p->max_targets = st->i[1] > 0 ? st->i[1] : 2; }
}

static void gnosis_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *user_data) {
    (void)dt; (void)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    KitAuxSlot *ax = k_aux_get(rt, u->slot, true);
    int32_t foes[SH_MAX_ENEMIES];
    int32_t n = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, true, foes, SH_MAX_ENEMIES);
    uint32_t fh = sh_key_hash("freeze");
    for (int32_t i = 0; i < n; i++) {
        ShUnit *e = &b->units[foes[i]];
        int32_t bi = sh_unit_find_buff(b, e, fh);
        if (bi < 0) continue;
        if (ax) k_aux_add_id(ax, e->id, b->time);
        ShBuff *bf = &b->buff_pool[e->buff_ids[bi]];
        if (bf->time_left < sk->time_left) {
            bf->time_left = sk->time_left;
            if (bf->duration < sk->time_left) bf->duration = sk->time_left;
        }
    }
}

static void gnosis_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) p->max_targets = st->i[2] > 0 ? st->i[2] : 1;
    if (reason == SH_SK_END_DEATH || !sh_kit_unit_up(u)) return;

    uint32_t fh = sh_key_hash("freeze");
    int32_t foes[SH_MAX_ENEMIES];
    int32_t n = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, true, foes, SH_MAX_ENEMIES);
    bool hit_slots[SH_MAX_UNITS];
    memset(hit_slots, 0, sizeof(hit_slots));
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, st->f[0] > 0.0 ? st->f[0] : 3.0);
    o.is_skill = true;
    st->i[4] = 1; /* suppress T0 normal-attack chill during S3 shatter blast */
    for (int32_t i = 0; i < n; i++) {
        ShUnit *e = &b->units[foes[i]];
        int32_t bi = sh_unit_find_buff(b, e, fh);
        if (bi < 0) continue;
        hit_slots[foes[i]] = true;
        sh_kit_deal_damage(b, u->slot, foes[i], &o);
        if (e->alive) {
            int32_t bi2 = sh_unit_find_buff(b, e, fh);
            if (bi2 >= 0) sh_unit_remove_buff_idx(b, e, bi2);
        }
    }
    KitAuxSlot *ax = k_aux_get(rt, u->slot, false);
    if (ax) {
        for (int32_t i = 0; i < ax->id_count; i++) {
            ShUnit *e = k_unit_by_id(b, ax->ids[i]);
            if (!e || !e->alive || hit_slots[e->slot]) continue;
            int32_t bi = sh_unit_find_buff(b, e, fh);
            if (bi < 0) continue;
            sh_kit_deal_damage(b, u->slot, e->slot, &o);
            if (e->alive) {
                int32_t bi2 = sh_unit_find_buff(b, e, fh);
                if (bi2 >= 0) sh_unit_remove_buff_idx(b, e, bi2);
            }
        }
        ax->id_count = 0;
    }
    st->i[4] = 0;
}

static void gnosis_on_damaged(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || st->i[4] || hctx->source_slot != st->unit_slot || !k_valid(b, hctx->target_slot)) return;
    ShUnit *e = &b->units[hctx->target_slot];
    if (e->side == SH_SIDE_ENEMY && e->alive && st->f[2] > 0.0) {
        sh_kit_apply_status(b, e->slot, st->unit_slot, SH_STATUS_COLD, st->f[2], 0.0);
    }
}

static void gnosis_on_tick(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    double dt = (hctx && hctx->dt > 0.0) ? hctx->dt : b->dt;

    st->f[10] += dt;
    if (st->f[10] + 1e-9 < 0.1) return;
    st->f[10] = 0.0;

    /* T0: Cold/Freeze strongest fragile aura + UMD-Y elite SP */
    int32_t foes[SH_MAX_ENEMIES];
    int32_t fn = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, true, foes, SH_MAX_ENEMIES);
    bool has_elite = false;
    for (int32_t i = 0; i < fn; i++) {
        ShUnit *e = &b->units[foes[i]];
        if (sh_kit_is_elite_or_boss(b, e)) has_elite = true;
        uint64_t fl = sh_unit_stats_fast(b, e)->flags;
        double m = (fl & SH_FLAG_FREEZE) ? st->f[4] : ((fl & SH_FLAG_COLD) ? st->f[3] : 0.0);
        if (m > 1.0) {
            ShKitBuffSpec fp;
            memset(&fp, 0, sizeof(fp));
            fp.dmg_taken_mul = m;
            fp.value = m;
            ShBuff bf;
            sh_kit_buff_spec_to_buff(&fp, "gnosis:fragile", 0.2, u->slot, &bf);
            sh_unit_apply_strongest(b, e, &bf);
        }
    }
    if (st->f[7] > 0.0) {
        ShKitBuffSpec mp;
        memset(&mp, 0, sizeof(mp));
        mp.sp_recovery_flat = st->f[7];
        sh_kit_hold_buff(b, u->slot, u->slot, "gnosis:module", has_elite, &mp);
    }
    /* T1: Kjerag resist 10s after deploy */
    if (st->f[6] > 0.0 && b->time - u->deployed_at >= st->f[5] - 1e-9) {
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t as = b->ally_slots[i];
            const ShUnit *a = &b->units[as];
            if (sh_kit_unit_up(a) && a->kind == SH_KIND_OP && a->player_idx == u->player_idx &&
                (as == u->slot || k_is_kjerag(rt, as))) {
                sh_kit_apply_status(b, as, u->slot, SH_STATUS_RESIST, 0.3, st->f[6]);
            }
        }
    }
}

static bool kit_4_13_gnosis(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[2] = k_tbb(ctx, 0, "cold", 1.0);
    st->f[3] = k_tbb(ctx, 0, "damage_scale_cold", 1.25);
    st->f[4] = k_tbb(ctx, 0, "damage_scale_freeze", 1.5);
    st->f[5] = k_tbb(ctx, 1, "interval", 10.0);
    st->f[6] = sh_kit_resist_value(k_tbb(ctx, 1, "one_minus_status_resistance", -0.5));
    st->f[7] = k_trbb(ctx, "sp_recovery_per_sec", 0.0);
    st->i[3] = u->stat_attacks;

    k_on(ctx->rt, u->slot, SH_HOOK_DAMAGED, gnosis_on_damaged, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_TICK, gnosis_on_tick, st, 0);

    if (k_sel(ctx, "skchr_gnosis_1")) {
        st->i[0] = 1;
        st->f[0] = k_sbb(ctx, "atk_scale", 1.35);
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                   k_sbb(ctx, "sp_cost", 5.0), k_sbb(ctx, "init_sp", 0.0),
                                   true, NULL, gnosis_s1_attack, st);
    } else if (k_sel(ctx, "skchr_gnosis_3")) {
        st->i[0] = 3;
        st->f[0] = k_sbb(ctx, "atk_scale", 3.0);
        st->i[1] = (int32_t)fmax(1.0, floor(k_sbb(ctx, "max_target", 2.0)));
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.aspd = k_sbb(ctx, "attack_speed", 70.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 30.0), k_sbb(ctx, "init_sp", 15.0),
                                    k_sbb(ctx, "duration", 10.0), &sb,
                                    gnosis_s3_start, gnosis_s3_end, gnosis_s3_tick, st);
    } else {
        st->i[0] = 2;
        st->f[0] = k_sbb(ctx, "atk_scale", 1.3);
        st->f[1] = k_sbb(ctx, "cold", 2.5);
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                   k_sbb(ctx, "sp_cost", 10.0), k_sbb(ctx, "init_sp", 0.0),
                                   2, false, gnosis_s2_start, NULL, NULL, st);
    }
    return true;
}

/* ---- 4_14 莱恩哈特 (char_373_lionhd) ---- */
static void lionhd_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t n = sh_kit_enemies_in_range(b, u->slot, K_GRID_LIONHD_S2, 12, true, false, false, foes, SH_MAX_ENEMIES);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, st->f[0] > 0.0 ? st->f[0] : 1.7);
    o.is_skill = true;
    for (int32_t i = 0; i < n; i++) {
        sh_kit_deal_damage(b, u->slot, foes[i], &o);
        if (b->units[foes[i]].alive && fabs(st->f[1]) > 1e-12) {
            k_apply_strongest_res(b, foes[i], u->slot, "lionhd:res", st->f[2] > 0.0 ? st->f[2] : 6.0, st->f[1]);
        }
    }
}

static void lionhd_on_tick(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    (void)hctx;
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t n = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
    int32_t cap = st->i[0] > 0 ? st->i[0] : 5;
    if (n > cap) n = cap;
    ShKitBuffSpec tp;
    memset(&tp, 0, sizeof(tp));
    tp.atk_pct = st->f[3] * (double)n;
    sh_kit_hold_buff(b, u->slot, u->slot, "lionhd:t1", n > 0, &tp);
}

static bool kit_4_14_lionhd(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[3] = k_tbb(ctx, 0, "atk", 0.04);
    st->i[0] = (int32_t)fmax(1.0, floor(k_tbb(ctx, 0, "max_valid_stack_cnt", 5.0)));
    k_on(ctx->rt, u->slot, SH_HOOK_TICK, lionhd_on_tick, st, 0);

    if (k_sel(ctx, "skcom_atk_up[3]")) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 0.8);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 35.0), k_sbb(ctx, "init_sp", 15.0),
                                    k_sbb(ctx, "duration", 30.0), &sb, NULL, NULL, NULL, st);
    } else {
        st->f[0] = k_sbb(ctx, "atk_scale", 1.7);
        st->f[1] = k_sbb(ctx, "magic_resistance", -0.08);
        st->f[2] = k_sbb(ctx, "duration", 6.0);
        ShSkillRuntime *sk = sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
                                   k_sbb(ctx, "sp_cost", 12.0), k_sbb(ctx, "init_sp", 0.0),
                                   2, false, lionhd_s2_start, NULL, NULL, st);
        k_set_trig_range(sk, K_GRID_LIONHD_S2, 12);
    }
    return true;
}

/* ---- 4_15 录武官 (char_4196_reckpr) ---- */
static void reckpr_on_heal(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->source_slot != st->unit_slot || !k_valid(b, hctx->target_slot)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShUnit *t = &b->units[hctx->target_slot];
    if (rt && sh_kit_skill_active(rt, st->unit_slot) && t->alive && t->side == SH_SIDE_ALLY && t->kind == SH_KIND_OP) {
        ShKitBuffSpec gp;
        memset(&gp, 0, sizeof(gp));
        sh_kit_add_timed_buff(b, t->slot, st->unit_slot, "reckpr:guard", st->f[0] > 0.0 ? st->f[0] : 10.0, &gp);
    }
}

static void reckpr_on_damaged(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || !k_valid(b, hctx->target_slot)) return;
    ShUnit *t = &b->units[hctx->target_slot];
    if (t->side != SH_SIDE_ALLY || !t->alive || !(hctx->amount > 0.0)) return;
    if (!sh_kit_has_buff(b, t->slot, "reckpr:guard")) return;
    if (st->f[1] > 0.0) sh_kit_heal(b, st->unit_slot, t->slot, st->f[1], false, 0.0, false);
}

static void reckpr_on_skill_start(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || !k_valid(b, hctx->unit_slot) || hctx->unit_slot == st->unit_slot) return;
    ShUnit *u = &b->units[st->unit_slot];
    ShUnit *a = &b->units[hctx->unit_slot];
    if (!sh_kit_unit_up(u) || a->side != SH_SIDE_ALLY || a->kind != SH_KIND_OP) return;
    if (!k_in_unit_range(b, u, a)) return;
    if (!sh_rng_chance(&b->rng, st->f[2])) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt && !sh_kit_skill_active(rt, u->slot) && st->f[3] > 0.0) {
        sh_kit_grant_sp(rt, u->slot, st->f[3], SH_SP_REASON_GRANT);
    }
    ShKitBuffSpec tp;
    memset(&tp, 0, sizeof(tp));
    tp.aspd = st->f[4];
    tp.max_stacks = st->i[0] > 0 ? st->i[0] : 1;
    sh_kit_add_timed_buff(b, u->slot, u->slot, "reckpr:t1", st->f[5] > 0.0 ? st->f[5] : 8.0, &tp);
}

static bool kit_4_15_reckpr(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[0] = k_sbb(ctx, "attack@buff_duration", 10.0);
    st->f[1] = k_sbb(ctx, "attack@fixed_heal_value", 80.0);
    st->f[2] = k_tbb(ctx, 0, "prob", 1.0);
    st->f[3] = k_tbb(ctx, 0, "sp", 1.0);
    st->f[4] = k_tbb(ctx, 0, "attack_speed", 16.0);
    st->f[5] = k_tbb(ctx, 0, "duration", 8.0);
    st->i[0] = (int32_t)fmax(1.0, floor(k_tbb(ctx, 0, "max_stack_cnt", 1.0)));

    k_on(ctx->rt, u->slot, SH_HOOK_HEAL, reckpr_on_heal, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_DAMAGED, reckpr_on_damaged, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_SKILL_START, reckpr_on_skill_start, st, 0);

    /* PHY-X module low-HP heal bonus (LT) */
    double hs = k_trbb(ctx, "heal_scale", 0.0);
    double hr = k_trbb(ctx, "hp_ratio", 0.0);
    if (hs > 1.0 && hr > 0.0) {
        ShTraitModSpec tm;
        memset(&tm, 0, sizeof(tm));
        tm.kind = SH_TRAIT_MOD_LOW_HP_HEAL_UP;
        tm.value = hs;
        tm.secondary = hr;
        tm.flag_a = false;
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }

    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    sb.atk_pct = k_sbb(ctx, "atk", 0.45);
    sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
                                k_sbb(ctx, "sp_cost", 30.0), k_sbb(ctx, "init_sp", 15.0),
                                k_sbb(ctx, "duration", 20.0), &sb, NULL, NULL, NULL, st);
    return true;
}

/* ---- 4_16 缄默德克萨斯 (char_1028_texas2) ---- */
static void texas2_do_burst(ShBattle *b, ShUnit *u, ShOpKitState *st) {
    if (!sh_kit_unit_up(u)) return;
    if (st->i[0] == 1) {
        /* S1: passive attack riders only */
        return;
    } else if (st->i[0] == 2) {
        int32_t foes[SH_MAX_ENEMIES];
        int32_t n = sh_kit_enemies_in_range(b, u->slot, SH_KIT_GRID_NINE, 9, true, false, false, foes, SH_MAX_ENEMIES);
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, st->f[0] > 0.0 ? st->f[0] : 1.5);
        o.is_skill = true;
        for (int32_t i = 0; i < n; i++) {
            sh_kit_deal_damage(b, u->slot, foes[i], &o);
            if (b->units[foes[i]].alive && fabs(st->f[1]) > 1e-12) {
                k_apply_strongest_res(b, foes[i], u->slot, "texas2:resDown", st->f[2] > 0.0 ? st->f[2] : 8.0, st->f[1]);
            }
        }
    } else {
        /* S3: 2x appear burst + stun */
        int32_t foes[SH_MAX_ENEMIES];
        int32_t n = sh_kit_enemies_in_range(b, u->slot, SH_KIT_GRID_NINE, 9, true, false, false, foes, SH_MAX_ENEMIES);
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, st->f[0] > 0.0 ? st->f[0] : 1.15);
        o.is_skill = true;
        for (int32_t i = 0; i < n; i++) {
            for (int32_t h = 0; h < 2 && b->units[foes[i]].alive; h++) {
                sh_kit_deal_damage(b, u->slot, foes[i], &o);
            }
            if (b->units[foes[i]].alive && st->f[1] > 0.0) {
                sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_STUN, st->f[1], 0.0);
            }
        }
        st->f[12] = b->dt; /* rain acc aligned so final wave lands before skill end */
    }
}

static void texas2_sk_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    if (st->i[0] == 2) {
        ShAttackProfile *p = k_prof_mut(b, u);
        if (p) {
            st->i[2] = p->multi_hit;
            st->i[3] = (int32_t)p->dmg_type;
            p->multi_hit = 2;
            p->dmg_type = SH_DMG_ARTS;
        }
    }
    texas2_do_burst(b, u, st);
}

static void texas2_sk_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    if (st->i[0] != 3 || !sh_kit_unit_up(u)) return;
    double iv = st->f[2] > 0.1 ? st->f[2] : 1.0;
    st->f[12] += dt;
    if (st->f[12] + 1e-9 >= iv) {
        st->f[12] -= iv;
        int32_t mt = st->i[1] > 0 ? st->i[1] : 2;
        int32_t tgts[8];
        int32_t n = sh_kit_pick_n_targets(b, u->slot, SH_KIT_GRID_NINE, 9, SH_SORT_NEAREST_GOAL, mt > 8 ? 8 : mt, true, false, tgts);
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_ARTS, st->f[3] > 0.0 ? st->f[3] : 0.85);
        o.is_skill = true;
        for (int32_t i = 0; i < n; i++) {
            sh_kit_deal_damage(b, u->slot, tgts[i], &o);
            if (b->units[tgts[i]].alive && st->f[4] > 0.0) {
                sh_kit_apply_status(b, tgts[i], u->slot, SH_STATUS_STUN, st->f[4], 0.0);
            }
        }
    }
}

static void texas2_sk_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    ShOpKitState *st = (ShOpKitState *)user_data;
    if (st->i[0] == 2) {
        ShAttackProfile *p = k_prof_mut(b, u);
        if (p) {
            p->multi_hit = st->i[2] > 0 ? st->i[2] : 1;
            p->dmg_type = (uint8_t)st->i[3];
        }
    }
}

static void texas2_on_first_kill(ShBattle *b, ShUnit *u, ShOpKitState *st) {
    if ((st->flags & SH_KIT_ST_FLAG_TRIGGERED) || !sh_kit_unit_up(u)) return;
    st->flags |= SH_KIT_ST_FLAG_TRIGGERED;
    sh_kit_remove_buff_tag(b, u->slot, "texas2:swordplay");
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    sh_kit_heal(b, u->slot, u->slot, us->max_hp * (st->f[6] > 0.0 ? st->f[6] : 1.0), false, 0.0, true);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShSkillRuntime *sk = rt ? sh_kit_skill_rt(rt, u->slot) : NULL;
    if (sk) {
        if (sk->active) sh_skill_rt_end(sk, b, u, SH_SK_END_DURATION);
        sk->charges = 1;
        if (sh_skill_rt_cast(sk, b, u) && b->hooks) {
        ShHookCtx sc;
        sh_hook_ctx_init(&sc);
        sc.unit_slot = u->slot;
        sc.source_slot = u->slot;
        if (sh_hooks_has(b->hooks, SH_HOOK_SKILL_START)) sh_hooks_emit(b->hooks, b, SH_HOOK_SKILL_START, &sc);
        if (!sk->active && sk->kind == SH_SK_INSTANT && sh_hooks_has(b->hooks, SH_HOOK_SKILL_END)) {
            sh_hooks_emit(b->hooks, b, SH_HOOK_SKILL_END, &sc);
        }
    }
    }
}

static void texas2_on_kill(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->source_slot != st->unit_slot) return;
    texas2_on_first_kill(b, &b->units[st->unit_slot], st);
}

static void texas2_on_deploy(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->unit_slot != st->unit_slot) return;
    ShUnit *u = &b->units[st->unit_slot];
    st->flags &= ~SH_KIT_ST_FLAG_TRIGGERED;
    st->i[4] = u->stat_kills;
    ShKitBuffSpec sp;
    memset(&sp, 0, sizeof(sp));
    sp.aspd = st->f[7];
    sp.dmg_taken_mul = 1.0 - st->f[8];
    sh_kit_add_buff(b, u->slot, u->slot, "texas2:swordplay", &sp);
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShSkillRuntime *sk = rt ? sh_kit_skill_rt(rt, u->slot) : NULL;
    if (sk && !sk->active) {
        sk->charges = 1;
        if (sh_skill_rt_cast(sk, b, u) && b->hooks) {
        ShHookCtx sc;
        sh_hook_ctx_init(&sc);
        sc.unit_slot = u->slot;
        sc.source_slot = u->slot;
        if (sh_hooks_has(b->hooks, SH_HOOK_SKILL_START)) sh_hooks_emit(b->hooks, b, SH_HOOK_SKILL_START, &sc);
        if (!sk->active && sk->kind == SH_SK_INSTANT && sh_hooks_has(b->hooks, SH_HOOK_SKILL_END)) {
            sh_hooks_emit(b->hooks, b, SH_HOOK_SKILL_END, &sc);
        }
    }
    }
}

static void texas2_on_damaged(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->source_slot != st->unit_slot || st->i[0] != 1) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!rt || !sh_kit_skill_active(rt, st->unit_slot) || !k_valid(b, hctx->target_slot)) return;
    ShUnit *e = &b->units[hctx->target_slot];
    if (e->side != SH_SIDE_ENEMY || !e->alive) return;
    if (st->f[0] > 0.0) sh_kit_apply_status(b, e->slot, st->unit_slot, SH_STATUS_SILENCE, st->f[0], 0.0);
    KitAuxSlot *ax = k_aux_get(rt, st->unit_slot, true);
    if (ax && st->f[2] > 0.0) {
        k_aux_add_dot(ax, e->slot, e->id, st->unit_slot, st->f[1], st->f[3] > 0.1 ? st->f[3] : 1.0,
                      st->f[2], SH_DMG_ARTS, false, true);
    }
}

static void texas2_on_tick(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    KitAuxSlot *ax = k_aux_get(rt, st->unit_slot, false);
    if (ax) k_aux_tick_dots(ax, b, (hctx && hctx->dt > 0.0) ? hctx->dt : b->dt);
    if (!sh_kit_unit_up(u)) return;

    /* Native kill detection for T0 first-kill recast */
    if (u->stat_kills > st->i[4]) {
        st->i[4] = u->stat_kills;
        texas2_on_first_kill(b, u, st);
    }
    /* Module: lonely (4 cardinal tiles) -> +ATK% */
    if (st->f[9] > 0.0) {
        ShKitBuffSpec mp;
        memset(&mp, 0, sizeof(mp));
        mp.atk_pct = st->f[9];
        sh_kit_hold_buff(b, u->slot, u->slot, "texas2:module", sh_kit_unit_lonely(b, u, false), &mp);
    }
}

static bool kit_4_16_texas2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    double t0_atk = k_tbb(ctx, 0, "atk", 0.2);
    st->f[6] = k_tbb(ctx, 0, "hp_ratio", 1.0);
    st->f[7] = k_tbb(ctx, 1, "attack_speed", 8.0);
    st->f[8] = k_tbb(ctx, 1, "damage_resistance", 0.25);
    st->f[9] = k_trbb(ctx, "atk", 0.0);
    st->i[4] = u->stat_kills;

    k_on(ctx->rt, u->slot, SH_HOOK_DEPLOY, texas2_on_deploy, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_KILL, texas2_on_kill, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_TICK, texas2_on_tick, st, 0);

    double dur;
    ShKitBuffSpec sb;
    memset(&sb, 0, sizeof(sb));
    if (k_sel(ctx, "skchr_texas2_1")) {
        st->i[0] = 1;
        dur = k_sbb(ctx, "duration", 11.0);
        sb.atk_pct = t0_atk + k_sbb(ctx, "atk", 0.7);
        st->f[0] = k_sbb(ctx, "attack@silence", 5.0);
        st->f[1] = k_sbb(ctx, "attack@texas2_s_1[dot].duration", st->f[0]);
        st->f[2] = k_sbb(ctx, "attack@texas2_s_1[dot].dot_damage", 260.0);
        st->f[3] = k_sbb(ctx, "attack@texas2_s_1[dot].interval", 1.0);
        k_on(ctx->rt, u->slot, SH_HOOK_DAMAGED, texas2_on_damaged, st, 0);
    } else if (k_sel(ctx, "skchr_texas2_2")) {
        st->i[0] = 2;
        dur = k_sbb(ctx, "duration", 8.0);
        sb.atk_pct = t0_atk + k_sbb(ctx, "atk", 0.5);
        st->f[0] = k_sbb(ctx, "atk_scale", 1.5);
        st->f[1] = k_sbb(ctx, "magic_resistance", -0.15);
        st->f[2] = k_sbb(ctx, "debuff_duration", 8.0);
    } else {
        st->i[0] = 3;
        dur = k_sbb(ctx, "duration", 6.0);
        sb.atk_pct = t0_atk;
        st->f[0] = k_sbb(ctx, "appear.atk_scale", 1.15);
        st->f[1] = k_sbb(ctx, "appear.stun", 1.5);
        st->f[2] = k_sbb(ctx, "texas2_s_3[sword].interval", 1.0);
        st->f[3] = k_sbb(ctx, "atk_scale", 0.85);
        st->f[4] = k_sbb(ctx, "stun", 0.2);
        st->i[1] = (int32_t)fmax(1.0, floor(k_sbb(ctx, "max_target", 2.0)));
    }

    ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_NEVER, SH_SP_NONE,
                                                     0.0, 0.0, dur, &sb,
                                                     texas2_sk_start, texas2_sk_end, texas2_sk_tick, st);
    if (sh_kit_unit_up(u)) {
        ShKitBuffSpec sp;
        memset(&sp, 0, sizeof(sp));
        sp.aspd = st->f[7];
        sp.dmg_taken_mul = 1.0 - st->f[8];
        sh_kit_add_buff(b, u->slot, u->slot, "texas2:swordplay", &sp);
        if (sk && !sk->active) sh_skill_rt_cast(sk, b, u);
    }
    return true;
}

/* ---- 4_17 星熊 (char_136_hsguma) ---- */
static bool hsguma_tank_filter(const ShBattle *b, const ShUnit *src, const ShUnit *target, void *user_ctx) {
    (void)user_ctx;
    ShKitRuntime *rt = sh_kit_runtime_for_unit(src);
    return k_is_tank_unit(b, rt, target);
}

static void hsguma_on_hit(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->target_slot != st->unit_slot) return;
    /* T0: Tactical Armor (25% block any damage) */
    if (st->f[1] > 0.0 && sh_rng_chance(&b->rng, st->f[1])) {
        hctx->cancel = true;
    }
    /* S2 Thorns reflect (observes even blocked hits!) */
    if (st->i[0] == 2 && k_valid(b, hctx->source_slot) && b->units[hctx->source_slot].side == SH_SIDE_ENEMY &&
        b->units[hctx->source_slot].alive && st->f[0] > 0.0) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, st->f[0]);
        o.bypass_dodge = true;
        o.is_skill = true;
        sh_kit_deal_damage(b, st->unit_slot, hctx->source_slot, &o);
    }
}

static void hsguma_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) p->no_attack = true;
    if (st) st->f[4] = 0.0;
}

static void hsguma_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    if (!st || !sh_kit_unit_up(u)) return;
    st->f[4] += dt;
    while (st->f[4] + 1e-9 >= 1.0) {
        st->f[4] -= 1.0;
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 1.0);
        o.is_skill = true;
        sh_kit_deal_in_range(b, u->slot, K_GRID_FRONT1, 1, &o, false, true, 0, NULL);
    }
}

static void hsguma_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason; (void)user_data;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) p->no_attack = false;
}

static void hsguma_on_tick(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    (void)hctx;
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !(st->f[2] > 0.0) || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    ShKitBuffSpec bp;
    memset(&bp, 0, sizeof(bp));
    bp.def_pct = st->f[2];
    sh_kit_hold_buff(b, u->slot, u->slot, "hsguma:module", sh_kit_unit_up(u) && u->blocking_count > 0, &bp);
}

static bool kit_4_17_hsguma(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[1] = k_tbb(ctx, 0, "prob", 0.25);
    st->f[2] = k_trbb(ctx, "def", 0.0);
    k_on(ctx->rt, u->slot, SH_HOOK_HIT, hsguma_on_hit, st, 0);
    if (st->f[2] > 0.0) k_on(ctx->rt, u->slot, SH_HOOK_TICK, hsguma_on_tick, st, 0);

    /* T1: Tank DEF aura */
    ShKitAuraCfg ac;
    memset(&ac, 0, sizeof(ac));
    ac.key = "hsguma:def";
    ac.target_side = SH_SIDE_ALLY;
    ac.area = SH_AURA_AREA_GLOBAL;
    ac.interval = 0.2;
    ac.include_self = true;
    ac.ops_only = true;
    ac.filter_fn = hsguma_tank_filter;
    ac.spec.def_pct = k_tbb(ctx, 1, "def", 0.06);
    sh_kit_register_aura(ctx->rt, u->slot, &ac);

    if (k_sel(ctx, "skchr_hsguma_1")) {
        st->i[0] = 1;
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.def_pct = k_sbb(ctx, "def", 0.7);
        sb.atk_pct = k_sbb(ctx, "atk", 0.3);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_TAKE_DAMAGE, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 40.0), k_sbb(ctx, "init_sp", 20.0),
                                    k_sbb(ctx, "duration", 30.0), &sb, NULL, NULL, NULL, st);
    } else if (k_sel(ctx, "skchr_hsguma_3")) {
        st->i[0] = 3;
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 1.1);
        sb.def_pct = k_sbb(ctx, "def", 0.7);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 50.0), k_sbb(ctx, "init_sp", 25.0),
                                    k_sbb(ctx, "duration", 25.0), &sb,
                                    hsguma_s3_start, hsguma_s3_end, hsguma_s3_tick, st);
    } else {
        st->i[0] = 2;
        st->f[0] = k_sbb(ctx, "atk_scale", 0.65);
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.def_pct = k_sbb(ctx, "def", 0.13);
        sh_kit_setup_skill_passive(ctx->rt, u->slot, &sb, NULL, NULL, st);
    }
    return true;
}

/* ---- 4_18 泥岩 (char_311_mudrok) ---- */
static void mudrok_set_layers(ShBattle *b, ShUnit *u, ShOpKitState *st, int32_t n) {
    st->i[1] = n;
    if (n > 0) sh_kit_add_barrier(b, u->slot, u->slot, "mudrok:layers", n, INFINITY, 0u);
    else sh_kit_remove_buff_tag(b, u->slot, "mudrok:layers");
}

static void mudrok_on_deploy(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->unit_slot != st->unit_slot) return;
    st->f[10] = 0.0;
    mudrok_set_layers(b, &b->units[st->unit_slot], st, 1);
}

static void mudrok_on_hit(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->target_slot != st->unit_slot) return;
    if (k_valid(b, hctx->source_slot)) {
        if (st->f[14] > 0.0 && sh_csys_unit_has_enemy_tag(b, hctx->source_slot, K_ETAG_SARKAZ)) {
            hctx->mul *= (1.0 - st->f[14]);
        }
        if (st->f[8] > 0.0 && b->units[hctx->source_slot].blocked_by == st->unit_slot) {
            hctx->mul *= st->f[8];
        }
    }
}

static void mudrok_check_broken_layers(ShBattle *b, ShUnit *u, ShOpKitState *st) {
    int32_t bi = sh_unit_find_buff(b, u, sh_key_hash("mudrok:layers"));
    int32_t left = (bi >= 0) ? b->buff_pool[u->buff_ids[bi]].shield_hits : 0;
    int32_t broken = st->i[1] - left;
    if (broken > 0) {
        st->i[1] = left;
        const ShUnitStats *us = sh_unit_stats_fast(b, u);
        sh_kit_heal(b, u->slot, u->slot, us->max_hp * st->f[6] * (double)broken, false, 0.0, true);
        if (st->f[7] > 0.0) {
            ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
            if (rt) sh_kit_grant_sp(rt, u->slot, st->f[7] * (double)broken, SH_SP_REASON_GRANT);
        }
    }
}

static void mudrok_on_damaged(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->target_slot != st->unit_slot || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (!u->alive) return;
    mudrok_check_broken_layers(b, u, st);
}

static void mudrok_on_tick(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    double dt = (hctx && hctx->dt > 0.0) ? hctx->dt : b->dt;

    /* Fallback check for barrier layers broken without SH_HOOK_DAMAGED */
    mudrok_check_broken_layers(b, u, st);
    /* Regenerate barrier layer every 9s up to max_times */
    double iv = st->f[5] > 0.5 ? st->f[5] : 9.0;
    st->f[10] += dt;
    if (st->f[10] + 1e-9 >= iv) {
        st->f[10] -= iv;
        int32_t mx = st->i[2] > 0 ? st->i[2] : 3;
        if (st->i[1] < mx) mudrok_set_layers(b, u, st, st->i[1] + 1);
    }
    /* UNY-Y module: lonely(diag=true) -> +ATK%/DEF% */
    if (st->f[9] > 0.0 || st->f[11] > 0.0) {
        ShKitBuffSpec mp;
        memset(&mp, 0, sizeof(mp));
        mp.atk_pct = st->f[9];
        mp.def_pct = st->f[11];
        sh_kit_hold_buff(b, u->slot, u->slot, "mudrok:module", sh_kit_unit_lonely(b, u, true), &mp);
    }
}

static void mudrok_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    sh_kit_heal(b, u->slot, u->slot, us->max_hp * st->f[1], false, 0.0, true);
    int32_t foes[SH_MAX_ENEMIES];
    int32_t n = sh_kit_enemies_in_range(b, u->slot, SH_KIT_GRID_NINE, 9, false, true, false, foes, SH_MAX_ENEMIES);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, st->f[0] > 0.0 ? st->f[0] : 1.9);
    o.is_attack = true;
    o.is_skill = true;
    for (int32_t i = 0; i < n; i++) {
        sh_kit_deal_damage(b, u->slot, foes[i], &o);
        if (b->units[foes[i]].alive && st->f[2] > 0.0 && sh_rng_chance(&b->rng, st->f[2])) {
            sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_STUN, st->f[3] > 0.0 ? st->f[3] : 0.5, 0.0);
        }
    }
}

static void mudrok_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    st->flags &= ~SH_KIT_ST_FLAG_ACTIVE;
    st->f[12] = 0.0;
    ShKitBuffSpec dp;
    memset(&dp, 0, sizeof(dp));
    dp.flags = SH_FLAG_INVULNERABLE | SH_FLAG_DISARM | SH_FLAG_NO_BLOCK;
    sh_kit_add_timed_buff(b, u->slot, u->slot, "mudrok:dormant", st->f[0] + 1.0, &dp);
}

static void mudrok_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    if (st->flags & SH_KIT_ST_FLAG_ACTIVE) return;
    st->f[12] += dt;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t n = sh_kit_enemies_in_range(b, u->slot, SH_KIT_GRID_NINE, 9, true, false, false, foes, SH_MAX_ENEMIES);
    ShKitBuffSpec sl;
    memset(&sl, 0, sizeof(sl));
    sl.move_mul = fmax(0.05, 1.0 + st->f[1]);
    for (int32_t i = 0; i < n; i++) sh_kit_add_timed_buff(b, foes[i], u->slot, "mudrok:slow", 0.25, &sl);
    if (st->f[12] + 1e-9 < st->f[0]) return;
    st->flags |= SH_KIT_ST_FLAG_ACTIVE;
    sh_kit_remove_buff_tag(b, u->slot, "mudrok:dormant");
    for (int32_t i = 0; i < n; i++) {
        if (!sh_unit_is_flying_fast(b, &b->units[foes[i]]) && b->units[foes[i]].alive) {
            sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_STUN, st->f[2], 0.0);
        }
    }
    ShKitBuffSpec ap;
    memset(&ap, 0, sizeof(ap));
    ap.atk_pct = st->f[3];
    ap.def_pct = st->f[4];
    ap.bat_pct = st->f[13];
    sh_kit_add_buff(b, u->slot, u->slot, "mudrok:awake", &ap);
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) {
        st->i[3] = p->max_targets;
        int32_t bc = (int32_t)sh_unit_stats_fast(b, u)->block_cnt;
        p->max_targets = bc > 1 ? bc : 1;
    }
}

static void mudrok_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    ShOpKitState *st = (ShOpKitState *)user_data;
    st->flags &= ~SH_KIT_ST_FLAG_ACTIVE;
    sh_kit_remove_buff_tag(b, u->slot, "mudrok:dormant");
    sh_kit_remove_buff_tag(b, u->slot, "mudrok:awake");
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p && st->i[3] > 0) p->max_targets = st->i[3];
}

static bool kit_4_18_mudrok(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    st->f[5] = k_tbb(ctx, 0, "interval", 9.0);
    st->f[6] = k_tbb(ctx, 0, "hp_ratio", 0.2);
    st->f[7] = k_tbb(ctx, 0, "sp", 0.0);
    st->i[2] = (int32_t)fmax(1.0, floor(k_tbb(ctx, 0, "max_times", 3.0)));
    st->f[8] = k_trbb(ctx, "damage_scale", 0.0);
    st->f[9] = k_trbb(ctx, "atk", 0.0);
    st->f[11] = k_trbb(ctx, "def", 0.0);
    st->f[14] = k_tbb(ctx, 1, "damage_resistance", 0.30);

    k_on(ctx->rt, u->slot, SH_HOOK_DEPLOY, mudrok_on_deploy, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_HIT, mudrok_on_hit, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_DAMAGED, mudrok_on_damaged, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_TICK, mudrok_on_tick, st, 0);
    if (sh_kit_unit_up(u)) mudrok_set_layers(b, u, st, 1);

    if (k_sel(ctx, "skcom_def_up[3]")) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.def_pct = k_sbb(ctx, "def", 0.8);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_TAKE_DAMAGE, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 35.0), k_sbb(ctx, "init_sp", 15.0),
                                    k_sbb(ctx, "duration", 30.0), &sb, NULL, NULL, NULL, st);
    } else if (k_sel(ctx, "skchr_mudrok_3")) {
        st->f[0] = k_sbb(ctx, "sleep", 10.0);
        st->f[1] = k_sbb(ctx, "move_speed", -0.6);
        st->f[2] = k_sbb(ctx, "stun", 3.0);
        st->f[3] = k_sbb(ctx, "atk", 1.0);
        st->f[4] = k_sbb(ctx, "def", 0.7);
        st->f[13] = k_bat_flat(b, u, k_sbb(ctx, "base_attack_time", -0.3));
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_TAKE_DAMAGE, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 25.0), k_sbb(ctx, "init_sp", 15.0),
                                    k_sbb(ctx, "duration", 20.0), NULL,
                                    mudrok_s3_start, mudrok_s3_end, mudrok_s3_tick, st);
    } else {
        st->f[0] = k_sbb(ctx, "atk_scale", 1.9);
        st->f[1] = k_sbb(ctx, "hp_ratio", 0.04);
        st->f[2] = k_sbb(ctx, "buff_prob", 0.3);
        st->f[3] = k_sbb(ctx, "stun", 0.5);
        ShSkillRuntime *sk = sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_AUTO_RANGE, SH_SP_HIT,
                                                        k_sbb(ctx, "sp_cost", 4.0), k_sbb(ctx, "init_sp", 0.0),
                                                        false, mudrok_s2_start, NULL, st);
        if (sk) {
            sk->has_range_override = true;
            sk->range_override_count = 9;
            for (int32_t i = 0; i < 18; i++) sk->range_override_rc[i] = (int8_t)SH_KIT_GRID_NINE[i];
        }
    }
    return true;
}

/* ---- 4_19 焰尾 (char_420_flamtl) ---- */
static bool flamtl_kaz_filter(const ShBattle *b, const ShUnit *src, const ShUnit *target, void *user_ctx) {
    (void)b; (void)user_ctx;
    ShKitRuntime *rt = sh_kit_runtime_for_unit(src);
    return target && (target == src || k_is_kazimierz(rt, target->slot));
}

static void flamtl_on_hit(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->target_slot != st->unit_slot) return;
    if (hctx->dmg_type == SH_DMG_PHYS && sh_kit_has_buff(b, st->unit_slot, "flamtl:evade")) {
        sh_kit_remove_buff_tag(b, st->unit_slot, "flamtl:evade");
        hctx->cancel = true;
        st->flags |= SH_KIT_ST_FLAG_TRIGGERED; /* arm Riposte */
    }
}

static void flamtl_on_dodge(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    (void)b;
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->target_slot != st->unit_slot) return;
    st->flags |= SH_KIT_ST_FLAG_TRIGGERED;
}

static void flamtl_on_tick(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    (void)hctx;
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (!sh_kit_unit_up(u)) return;

    /* T0 Riposte: next attack after dodge deals bonus strike to all blocked enemies */
    if (u->stat_attacks > st->i[3]) {
        st->i[3] = u->stat_attacks;
        if (st->flags & SH_KIT_ST_FLAG_TRIGGERED) {
            st->flags &= ~SH_KIT_ST_FLAG_TRIGGERED;
            if (u->ally_idx >= 0 && b->ally_ranges) {
                const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
                ShKitDmgOpts o;
                sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 1.0);
                o.is_attack = true;
                for (int32_t k = 0; k < u->blocking_count; k++) {
                    sh_kit_deal_damage(b, u->slot, ar->blocking[k], &o);
                }
            }
        }
    }
    /* SOL-X module: ATK/DEF while blocking */
    if (st->f[5] > 0.0 || st->f[6] > 0.0) {
        ShKitBuffSpec mp;
        memset(&mp, 0, sizeof(mp));
        mp.atk_pct = st->f[5];
        mp.def_pct = st->f[6];
        sh_kit_hold_buff(b, u->slot, u->slot, "flamtl:module", u->blocking_count > 0, &mp);
    }
}

static void flamtl_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    if (st->f[0] > 0.0) sh_kit_add_dp(b, u->slot, st->f[0]);
    ShKitBuffSpec ep;
    memset(&ep, 0, sizeof(ep));
    sh_kit_add_buff(b, u->slot, u->slot, "flamtl:evade", &ep);
}

static void flamtl_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    if (st->f[0] > 0.0) sh_kit_add_dp(b, u->slot, st->f[0]);
    int32_t mt = st->i[1] > 0 ? st->i[1] : 6;
    int32_t tgts[12];
    int32_t n = sh_kit_pick_n_targets(b, u->slot, SH_KIT_GRID_NINE, 9, SH_SORT_NEAREST_GOAL, mt > 12 ? 12 : mt, true, false, tgts);
    ShKitDmgOpts o;
    sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, st->f[1] > 0.0 ? st->f[1] : 1.8);
    o.is_skill = true;
    for (int32_t i = 0; i < n; i++) {
        for (int32_t h = 0; h < 2 && b->units[tgts[i]].alive; h++) sh_kit_deal_damage(b, u->slot, tgts[i], &o);
        if (b->units[tgts[i]].alive && st->f[2] > 0.0) sh_kit_apply_status(b, tgts[i], u->slot, SH_STATUS_STUN, st->f[2], 0.0);
    }
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, SH_KIT_GRID_NINE, 9, false, false, allies, SH_MAX_ALLIES);
    for (int32_t i = 0; i < an; i++) {
        sh_kit_add_dodge(b, allies[i], u->slot, "flamtl:redPine", st->f[3] > 0.0 ? st->f[3] : 0.4, 0.0,
                         st->f[4] > 0.0 ? st->f[4] : 10.0);
    }
}

static void flamtl_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt && st->i[1] > 0) {
        double dur = sk->duration > 0.1 ? sk->duration : 8.0;
        double step = dur / (double)st->i[1];
        sh_kit_begin_dp_gen(rt, u->slot, step, st->i[1], st->f[0] > 0.0 ? st->f[0] : 1.0);
    }
}

static void flamtl_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *user_data) {
    (void)sk; (void)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) sh_kit_tick_dp_gen(rt, b, u->slot, dt);
}

static void flamtl_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) sh_kit_end_dp_gen(rt, b, u->slot, reason);
}

static bool kit_4_19_flamtl(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[5] = k_trbb(ctx, "atk", 0.0);
    st->f[6] = k_trbb(ctx, "def", 0.0);
    st->i[3] = u->stat_attacks;

    k_on(ctx->rt, u->slot, SH_HOOK_HIT, flamtl_on_hit, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_DODGE, flamtl_on_dodge, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_TICK, flamtl_on_tick, st, 0);

    /* T1: Kazimierz phys dodge aura */
    ShKitAuraCfg ac;
    memset(&ac, 0, sizeof(ac));
    ac.key = "flamtl:dodge";
    ac.target_side = SH_SIDE_ALLY;
    ac.area = SH_AURA_AREA_GLOBAL;
    ac.interval = 0.2;
    ac.include_self = true;
    ac.ops_only = true;
    ac.filter_fn = flamtl_kaz_filter;
    ac.spec.dodge_phys = k_tbb(ctx, 1, "prob", 0.22);
    sh_kit_register_aura(ctx->rt, u->slot, &ac);

    if (k_sel(ctx, "skchr_flamtl_1")) {
        st->f[0] = k_sbb(ctx, "cost", 6.0);
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
                                   k_sbb(ctx, "sp_cost", 18.0), k_sbb(ctx, "init_sp", 8.0),
                                   false, flamtl_s1_start, NULL, st);
    } else if (k_sel(ctx, "skchr_flamtl_2")) {
        st->f[0] = k_sbb(ctx, "cost", 11.0);
        st->f[1] = k_sbb(ctx, "atk_scale", 1.8);
        st->f[2] = k_sbb(ctx, "stun", 0.5);
        st->f[3] = k_sbb(ctx, "flamtl_s_2.prob", 0.4);
        st->f[4] = k_sbb(ctx, "flamtl_s_2.duration", 10.0);
        st->i[1] = (int32_t)fmax(1.0, floor(k_sbb(ctx, "max_target", 6.0)));
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                   k_sbb(ctx, "sp_cost", 30.0), k_sbb(ctx, "init_sp", 15.0),
                                   false, flamtl_s2_start, NULL, st);
    } else {
        st->i[1] = (int32_t)fmax(1.0, floor(k_sbb(ctx, "value", 8.0)));
        st->f[0] = k_sbb(ctx, "cost", 1.0);
        double prob = k_sbb(ctx, "prob", 0.6);
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 0.65);
        sb.bat_pct = fmax(-0.9, k_sbb(ctx, "base_attack_time", 0.7) - 1.0);
        sb.block_cnt = k_sbb(ctx, "block_cnt", 1.0);
        sb.dodge_phys = prob;
        sb.dodge_arts = prob;
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 16.0), k_sbb(ctx, "init_sp", 8.0),
                                    k_sbb(ctx, "duration", 8.0), &sb,
                                    flamtl_s3_start, flamtl_s3_end, flamtl_s3_tick, st);
    }
    return true;
}

/* ---- 4_20 远牙 (char_430_fartth) ---- */
static void fartth_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk; (void)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) k_range_push(rt, b, u, K_GRID_FARTOOTH_LINE, 21);
}

static void fartth_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason; (void)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) k_range_pop(rt, b, u);
}

static void fartth_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *user_data) {
    (void)sk; (void)dt; (void)user_data;
    /* S2: allow striking globally blocked enemies */
    if (!sh_kit_unit_up(u) || u->atk_cd > 1e-9) return;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t own_n = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
    if (own_n > 0) return;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t es = b->enemy_slots[i];
        const ShUnit *e = &b->units[es];
        if (!sh_kit_can_target_enemy(b, u, e, true, false, false)) continue;
        if (e->blocked_by >= 0 && k_valid(b, e->blocked_by) && b->units[e->blocked_by].alive) {
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, 1.0);
            o.bypass_dodge = true;
            o.is_attack = true;
            o.is_skill = true;
            sh_kit_deal_damage(b, u->slot, es, &o);
            u->atk_cd = sh_unit_stats_fast(b, u)->interval;
            break;
        }
    }
}

static void fartth_on_hit(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->source_slot != st->unit_slot || !k_valid(b, hctx->target_slot)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShUnit *u = &b->units[st->unit_slot];
    ShUnit *e = &b->units[hctx->target_slot];
    if (st->i[0] == 3 && rt && sh_kit_skill_active(rt, u->slot)) {
        double d = sh_hypot_fast(e->x - u->x, e->y - u->y);
        if (d > 4.5 && st->f[0] > 1.0) hctx->mul *= st->f[0];
    }
    if (st->f[4] > 0.0) {
        double d = sh_hypot_fast(e->x - u->x, e->y - u->y);
        double lo = st->f[5], hi = st->f[6] > lo ? st->f[6] : (lo + 3.5);
        hctx->mul *= (1.0 + st->f[4] * fmax(0.0, fmin(1.0, (d - lo) / fmax(1e-6, hi - lo))));
    }
}

static void fartth_on_damaged(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx) return;
    if (hctx->target_slot == st->unit_slot && hctx->amount > 0.0) {
        st->f[10] = b->time; /* lastHurt */
    }
    if (hctx->source_slot == st->unit_slot && st->f[3] > 0.0 && k_valid(b, hctx->target_slot)) {
        const ShUnit *e = &b->units[hctx->target_slot];
        if (e->side == SH_SIDE_ENEMY && e->alive && e->hp > 0.0) {
            ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
            if (rt) sh_kit_grant_sp(rt, st->unit_slot, st->f[3], SH_SP_REASON_GRANT);
        }
    }
}

static void fartth_on_tick(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    (void)hctx;
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    if (u->stat_taken > st->f[11] + 1e-9) {
        st->f[11] = u->stat_taken;
        st->f[10] = b->time;
    }
    bool focus = (b->time - st->f[10]) >= st->f[1] - 1e-9;
    ShKitBuffSpec fp;
    memset(&fp, 0, sizeof(fp));
    fp.atk_pct = st->f[2];
    sh_kit_hold_buff(b, u->slot, u->slot, "fartth:focus", focus, &fp);
    if (st->i[0] == 3) {
        k_try_custom_range_cast(b, u, K_GRID_FARTOOTH_LINE, 21);
    }
}

static bool kit_4_20_fartth(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[1] = k_tbb(ctx, 0, "delay", 10.0);
    st->f[2] = k_tbb(ctx, 0, "atk", 0.15);
    double taunt = k_tbb(ctx, 1, "taunt_level", -1.0);
    st->f[3] = k_trbb(ctx, "sp", 0.0);
    st->f[4] = k_trbb(ctx, "damage_scale", 0.0);
    st->f[5] = k_trbb(ctx, "min_dist", 1.0);
    st->f[6] = k_trbb(ctx, "max_dist", 4.5);
    st->f[10] = -1e9;
    st->f[11] = u->stat_taken;

    k_on(ctx->rt, u->slot, SH_HOOK_HIT, fartth_on_hit, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_DAMAGED, fartth_on_damaged, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_TICK, fartth_on_tick, st, 0);

    if (k_sel(ctx, "skcom_quickattack[3]")) {
        st->i[0] = 1;
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 0.35);
        sb.aspd = k_sbb(ctx, "attack_speed", 35.0);
        sb.taunt = taunt;
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 35.0), k_sbb(ctx, "init_sp", 15.0),
                                    k_sbb(ctx, "duration", 30.0), &sb, NULL, NULL, NULL, st);
    } else if (k_sel(ctx, "skchr_fartth_2")) {
        st->i[0] = 2;
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.aspd = k_sbb(ctx, "attack_speed", 70.0);
        sb.taunt = taunt;
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 20.0), k_sbb(ctx, "init_sp", 10.0),
                                    k_sbb(ctx, "duration", 15.0), &sb, NULL, NULL, fartth_s2_tick, st);
    } else {
        st->i[0] = 3;
        st->f[0] = k_sbb(ctx, "damage_scale", 1.25);
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 1.0);
        sb.taunt = taunt;
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(
            ctx->rt, u->slot, SH_TRIG_MANUAL, SH_SP_TIME,
            k_sbb(ctx, "sp_cost", 22.0), k_sbb(ctx, "init_sp", 12.0),
            k_sbb(ctx, "duration", 15.0), &sb,
            fartth_s3_start, fartth_s3_end, NULL, st);
        if (sk) {
            sk->has_range_override = true;
            sk->range_override_count = 21;
            for (int32_t i = 0; i < 42; i++) sk->range_override_rc[i] = (int8_t)K_GRID_FARTOOTH_LINE[i];
        }
    }
    return true;
}

/* ---- 4_21 白面鸮 (char_128_plosis) ---- */
static bool plosis_all_filter(const ShBattle *b, const ShUnit *src, const ShUnit *target, void *user_ctx) {
    (void)b; (void)src; (void)user_ctx;
    return target != NULL && target->kind != SH_KIND_DEVICE;
}

static void plosis_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk; (void)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) k_range_push(rt, b, u, K_GRID_PLOSIS_S2, 15);
}

static void plosis_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason; (void)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) k_range_pop(rt, b, u);
}

static bool kit_4_21_plosis(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    sh_kit_register_sp_aura(ctx->rt, u->slot, k_tbb(ctx, 0, "sp_recovery_per_sec", 0.3),
                            plosis_all_filter, NULL);

    if (k_sel(ctx, "skcom_heal_up[3]")) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 0.8);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 35.0), k_sbb(ctx, "init_sp", 15.0),
                                    k_sbb(ctx, "duration", 30.0), &sb, NULL, NULL, NULL, st);
    } else {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.bat_pct = k_bat_flat(b, u, k_sbb(ctx, "base_attack_time", -1.8));
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ALLY_LOW_HP, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 80.0), k_sbb(ctx, "init_sp", 50.0),
                                    k_sbb(ctx, "duration", 40.0), &sb,
                                    plosis_s2_start, plosis_s2_end, NULL, st);
        k_set_trig_range(sk, K_GRID_PLOSIS_S2, 15);
        if (sk) sk->manual = true;
    }
    return true;
}

/* ---- 4_22 银灰 (char_172_svrash) ---- */
static void svrash_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) {
        st->i[1] = p->max_targets;
        st->f[2] = p->dmg_mul;
        st->f[4] = p->projectile_speed;
        p->max_targets = st->i[0] > 0 ? st->i[0] : 4;
        p->dmg_mul = 1.0;
        p->projectile_speed = 0.0;
    }
    if (rt) k_range_push(rt, b, u, K_GRID_TRUESILVER, 16);
}

static void svrash_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) {
        p->max_targets = st->i[1] > 0 ? st->i[1] : 1;
        p->dmg_mul = st->f[2] > 0.0 ? st->f[2] : 1.0;
        p->projectile_speed = st->f[4];
    }
    if (rt) k_range_pop(rt, b, u);
}

static void svrash_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk; (void)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) k_range_push(rt, b, u, K_GRID_SELF_FRONT, 2);
}

static void svrash_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason; (void)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (rt) k_range_pop(rt, b, u);
}

static void svrash_s1_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    ShOpKitState *st = (ShOpKitState *)user_data;
    int32_t tgts[1];
    if (sh_kit_pick_n_targets(b, u->slot, NULL, 0, SH_SORT_NEAREST_GOAL, 1, true, false, tgts) > 0) {
        ShKitDmgOpts o;
        sh_kit_dmg_opts_default(&o, SH_DMG_PHYS, st->f[0] > 0.0 ? st->f[0] : 2.05);
        o.is_attack = true;
        o.is_skill = true;
        sh_kit_deal_damage(b, u->slot, tgts[0], &o);
    }
}

static void svrash_on_dmg_calc(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->source_slot != st->unit_slot || !k_valid(b, hctx->target_slot)) return;
    if (st->f[3] > 1.0 && sh_kit_is_elite_or_boss(b, &b->units[hctx->target_slot])) {
        hctx->amount *= st->f[3];
    }
}

static bool kit_4_22_svrash(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    /* T0: Leader (+10% ATK self, -10% redeploy time team) */
    ShKitBuffSpec tp;
    memset(&tp, 0, sizeof(tp));
    tp.atk_pct = k_tbb(ctx, 0, "atk", 0.1);
    tp.persist = true;
    sh_kit_add_buff(b, u->slot, u->slot, "svrash:t1", &tp);

    double r_mul = fmax(0.05, 1.0 + k_tbb(ctx, 0, "respawn_time", -0.1));
    ShKitBuffSpec lp;
    memset(&lp, 0, sizeof(lp));
    lp.redeploy_mul = r_mul;
    lp.persist = true;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t as = b->ally_slots[i];
        if (b->units[as].kind == SH_KIND_OP && b->units[as].player_idx == u->player_idx) {
            sh_kit_add_buff(b, as, u->slot, "svrash:leader", &lp);
        }
    }
    /* T1: Eagle Eyes (reveal stealth in range) */
    sh_kit_register_reveal_aura(ctx->rt, u->slot, 0.2);

    /* Lord module arts rider + elite scaling */
    double mod_arts = k_trbb(ctx, "atk_scale_m", 0.0);
    if (mod_arts > 0.0) {
        sh_kit_install_lord_arts_addition(ctx->rt, u->slot, mod_arts);
        st->f[3] = k_tbb(ctx, 0, "atk_scale", 1.0);
        if (st->f[3] > 1.0) k_on(ctx->rt, u->slot, SH_HOOK_DAMAGE_CALCULATE, svrash_on_dmg_calc, st, 0);
    }

    if (k_sel(ctx, "skchr_svrash_1")) {
        st->f[0] = k_sbb(ctx, "atk_scale", 2.05);
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_ATTACK,
                                   k_sbb(ctx, "sp_cost", 4.0), k_sbb(ctx, "init_sp", 0.0),
                                   true, NULL, svrash_s1_attack, st);
    } else if (k_sel(ctx, "skchr_svrash_2")) {
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.def_pct = k_sbb(ctx, "def", 0.7);
        sb.hp_regen_ratio = k_sbb(ctx, "hp_recovery_per_sec_by_max_hp_ratio", 0.04);
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                  k_sbb(ctx, "sp_cost", 5.0), k_sbb(ctx, "init_sp", 0.0),
                                  0.0, &sb, svrash_s2_start, svrash_s2_end, NULL, st);
    } else {
        st->i[0] = (int32_t)fmax(1.0, floor(k_sbb(ctx, "attack@max_target", 4.0)));
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.def_pct = k_sbb(ctx, "def", -0.7);
        sb.atk_pct = k_sbb(ctx, "atk", 1.25);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_CUSTOM_RANGE, SH_SP_TIME,
                                                         k_sbb(ctx, "sp_cost", 90.0), k_sbb(ctx, "init_sp", 75.0),
                                                         k_sbb(ctx, "duration", 30.0), &sb,
                                                         svrash_s3_start, svrash_s3_end, NULL, st);
        if (sk) {
            sk->manual = true;
            sk->has_range_override = true;
            sk->range_override_count = 16;
            for (int32_t i = 0; i < 32; i++) sk->range_override_rc[i] = (int8_t)K_GRID_TRUESILVER[i];
        }
    }
    return true;
}

/* ---- 4_23 百炼嘉维尔 (char_1026_gvial2) ---- */
static void gvial2_on_hit(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx) return;
    ShUnit *u = &b->units[st->unit_slot];
    /* CEN-X module: bonus ATK vs self-blocked enemy */
    if (hctx->source_slot == st->unit_slot && st->f[7] > 0.0 && k_valid(b, hctx->target_slot) &&
        b->units[hctx->target_slot].blocked_by == st->unit_slot) {
        hctx->amount *= st->f[7];
    }
    if (hctx->target_slot != st->unit_slot) return;
    /* CEN-Y module: -20% phys dmg taken above 50% HP */
    if (st->f[8] > 0.0 && st->f[9] > 0.0 && hctx->dmg_type == SH_DMG_PHYS && k_hp_ratio(b, u) > st->f[8]) {
        hctx->mul *= (1.0 - st->f[9]);
    }
    /* S3: take 50% now, defer rest into debt */
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (st->i[0] == 3 && rt && sh_kit_skill_active(rt, u->slot)) {
        hctx->mul *= (1.0 - st->f[0]);
        st->flags |= SH_KIT_ST_FLAG_TRIGGERED;
    }
}

static void gvial2_on_damaged(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShUnit *u = &b->units[st->unit_slot];
    if (st->i[0] == 1 && hctx->source_slot == st->unit_slot && rt && sh_kit_skill_active(rt, u->slot) &&
        hctx->amount > 0.0 && sh_kit_unit_up(u)) {
        sh_kit_heal(b, u->slot, u->slot, hctx->amount * st->f[0], false, 0.0, true);
    }
    if (st->i[0] == 3 && hctx->target_slot == st->unit_slot && (st->flags & SH_KIT_ST_FLAG_TRIGGERED)) {
        st->flags &= ~SH_KIT_ST_FLAG_TRIGGERED;
        if (hctx->amount > 0.0) {
            st->f[12] += (hctx->amount * st->f[0]) / fmax(0.01, 1.0 - st->f[0]);
        }
    }
}

static void gvial2_on_heal(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->target_slot != st->unit_slot) return;
    ShUnit *u = &b->units[st->unit_slot];
    hctx->amount *= (k_hp_ratio(b, u) < st->f[5] ? st->f[6] : st->f[4]);
}

static void gvial2_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk; (void)b; (void)u;
    ShOpKitState *st = (ShOpKitState *)user_data;
    st->f[12] = 0.0;
}

static void gvial2_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    double debt = st->f[12];
    st->f[12] = 0.0;
    if (reason == SH_SK_END_DEATH || !sh_kit_unit_up(u) || !(debt > 0.0)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    KitAuxSlot *ax = k_aux_get(rt, u->slot, true);
    double fin = st->f[1] > 0.1 ? st->f[1] : 20.0;
    double iv = st->f[2] > SH_TICK ? st->f[2] : 0.1;
    if (ax) k_aux_add_dot(ax, u->slot, u->id, -1, fin, iv, debt * iv / fin, SH_DMG_TRUE, true, false);
}

static void gvial2_s2_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    ShOpKitState *st = (ShOpKitState *)user_data;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t n = sh_kit_enemies_in_range(b, u->slot, NULL, 0, false, true, false, foes, SH_MAX_ENEMIES);
    for (int32_t i = 0; i < n; i++) {
        if (b->units[foes[i]].blocked_by < 0) {
            sh_kit_pull_to_front(b, u->slot, foes[i], st->i[1]);
        }
    }
}

static void gvial2_on_tick(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !k_valid(b, st->unit_slot)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    KitAuxSlot *ax = k_aux_get(rt, st->unit_slot, false);
    if (ax) k_aux_tick_dots(ax, b, (hctx && hctx->dt > 0.0) ? hctx->dt : b->dt);
    ShUnit *u = &b->units[st->unit_slot];
    if (!sh_kit_unit_up(u)) return;

    /* T0: Battle Axe ATK/DEF + extra per additional blocked enemy */
    int32_t extra = u->blocking_count > 1 ? (u->blocking_count - 1) : 0;
    ShKitBuffSpec tp;
    memset(&tp, 0, sizeof(tp));
    tp.atk_pct = st->f[3] + st->f[10] * (double)extra;
    tp.def_pct = st->f[11] + st->f[13] * (double)extra;
    sh_kit_add_buff(b, u->slot, u->slot, "gvial:t1", &tp);
}

static bool kit_4_23_gvial2(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[3]  = k_tbb(ctx, 0, "atk", 0.1);
    st->f[10] = k_tbb(ctx, 0, "atk_add", 0.04);
    st->f[11] = k_tbb(ctx, 0, "def", 0.1);
    st->f[13] = k_tbb(ctx, 0, "def_add", 0.04);
    st->f[4]  = k_tbb(ctx, 1, "heal_scale_1", 1.2);
    st->f[5]  = k_tbb(ctx, 1, "hp_ratio", 0.5);
    st->f[6]  = k_tbb(ctx, 1, "heal_scale_2", 1.4);
    st->f[7]  = k_trbb(ctx, "atk_scale", 0.0);
    st->f[8]  = k_trbb(ctx, "hp_ratio", 0.0);
    st->f[9]  = k_trbb(ctx, "damage_resistance", 0.0);

    k_on(ctx->rt, u->slot, SH_HOOK_HIT, gvial2_on_hit, st, -5);
    k_on(ctx->rt, u->slot, SH_HOOK_DAMAGED, gvial2_on_damaged, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_HEAL, gvial2_on_heal, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_TICK, gvial2_on_tick, st, 0);

    if (k_sel(ctx, "skchr_gvial2_1")) {
        st->i[0] = 1;
        st->f[0] = k_sbb(ctx, "heal_scale", 0.3);
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 0.6);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 30.0), k_sbb(ctx, "init_sp", 15.0),
                                    k_sbb(ctx, "duration", 25.0), &sb, NULL, NULL, NULL, st);
    } else if (k_sel(ctx, "skchr_gvial2_2")) {
        st->i[0] = 2;
        st->i[1] = (int32_t)floor(k_sbb(ctx, "attack@force", 1.0));
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 0.8);
        sb.def_pct = k_sbb(ctx, "def", 0.5);
        sb.range_extend = 1.0;
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
                                                         k_sbb(ctx, "sp_cost", 35.0), k_sbb(ctx, "init_sp", 15.0),
                                                         k_sbb(ctx, "duration", 30.0), &sb, NULL, NULL, NULL, st);
        k_set_trig_range(sk, K_GRID_GVIAL2_S2, 7);
        if (sk) sk->on_attack = gvial2_s2_on_attack;
    } else {
        st->i[0] = 3;
        st->f[0] = fmax(0.0, fmin(0.99, k_sbb(ctx, "damage_resistance", 0.5)));
        st->f[1] = k_sbb(ctx, "final_duration", 20.0);
        st->f[2] = fmax(SH_TICK, k_sbb(ctx, "interval", 0.1));
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 1.0);
        sb.aspd = k_sbb(ctx, "attack_speed", 40.0);
        sb.block_cnt = k_sbb(ctx, "block_cnt", 2.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 40.0), k_sbb(ctx, "init_sp", 25.0),
                                    k_sbb(ctx, "duration", 20.0), &sb,
                                    gvial2_s3_start, gvial2_s3_end, NULL, st);
    }
    return true;
}

/* ---- 4_24 卡涅利安 (char_426_billro) ---- */
static void billro_sk_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    bool charged = k_is_charged(sk);
    if (charged) st->flags |= SH_KIT_ST_FLAG_CHARGED;
    else st->flags &= ~SH_KIT_ST_FLAG_CHARGED;

    /* T0: Feast of Life self-heal on every skill start */
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    double hratio = charged ? st->f[6] : st->f[5];
    sh_kit_heal(b, u->slot, u->slot, us->max_hp * hratio, false, 0.0, true);

    bool keep_full = (st->i[0] == 1 && charged);
    k_phalanx_set_guard(b, u, true, 2.0, 20.0, st->f[8], st->f[9], keep_full);

    if (st->i[0] == 2 && charged) {
        ShKitBuffSpec cp;
        memset(&cp, 0, sizeof(cp));
        cp.atk_pct = st->f[0];
        sh_kit_add_buff(b, u->slot, u->slot, "billro:charged", &cp);
    } else if (st->i[0] == 3) {
        st->f[12] = 0.0;
        st->i[2] = 0;
        if (rt) {
            k_range_push(rt, b, u, K_GRID_X2, 25);
            KitAuxSlot *ax = k_aux_get(rt, u->slot, true);
            if (ax) ax->id_count = 0;
        }
    }
}

static void billro_sk_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    if (st->i[0] != 3) return;
    st->f[12] += dt;
    int32_t steps = (int32_t)floor(st->f[12] + 1e-9);
    if (steps > (int32_t)K_BILLRO_RAMP) steps = (int32_t)K_BILLRO_RAMP;
    if (steps != st->i[2]) {
        st->i[2] = steps;
        ShKitBuffSpec rp;
        memset(&rp, 0, sizeof(rp));
        rp.atk_pct = st->f[0] * (double)steps / K_BILLRO_RAMP;
        sh_kit_add_buff(b, u->slot, u->slot, "billro:s3atk", &rp);
    }
}

static void billro_sk_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    sh_kit_remove_buff_tag(b, u->slot, "billro:charged");
    sh_kit_remove_buff_tag(b, u->slot, "billro:s3atk");
    if (st->i[0] == 3 && rt) {
        k_range_pop(rt, b, u);
        KitAuxSlot *ax = k_aux_get(rt, u->slot, false);
        if (ax) {
            for (int32_t i = 0; i < ax->id_count; i++) {
                ShUnit *e = k_unit_by_id(b, ax->ids[i]);
                if (e) sh_kit_remove_buff_tag(b, e->slot, "billro:mark");
            }
            ax->id_count = 0;
        }
    }
    st->flags &= ~SH_KIT_ST_FLAG_CHARGED;
    k_phalanx_set_guard(b, u, false, 2.0, 20.0, st->f[8], st->f[9], false);
}

static void billro_s2_on_attack(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, bool *io_no_ammo, void *user_data) {
    (void)sk; (void)io_no_ammo;
    ShOpKitState *st = (ShOpKitState *)user_data;
    if (st->i[0] != 2) return;
    int32_t foes[SH_MAX_ENEMIES];
    int32_t n = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, false, foes, SH_MAX_ENEMIES);
    bool ch = (st->flags & SH_KIT_ST_FLAG_CHARGED) != 0u;
    for (int32_t i = 0; i < n; i++) {
        sh_kit_apply_status(b, foes[i], u->slot, ch ? SH_STATUS_BIND : SH_STATUS_SLUGGISH,
                            ch ? st->f[2] : st->f[1], 0.0);
    }
}

static void billro_on_hit(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->source_slot != st->unit_slot || !k_valid(b, hctx->target_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    ShUnit *e = &b->units[hctx->target_slot];
    if (e->side != SH_SIDE_ENEMY) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);

    /* Module PLX-Y: +per dmg per enemy in range */
    if (st->f[10] > 0.0) {
        int32_t foes[SH_MAX_ENEMIES];
        int32_t n = sh_kit_enemies_in_range(b, u->slot, NULL, 0, true, false, true, foes, SH_MAX_ENEMIES);
        if (n > st->i[3]) n = st->i[3];
        if (n > 0) hctx->mul *= (1.0 + st->f[10] * (double)n);
    }
    /* S3 charged mark before damage */
    if (st->i[0] == 3 && rt && sh_kit_skill_active(rt, u->slot) && (st->flags & SH_KIT_ST_FLAG_CHARGED)) {
        ShKitBuffSpec mk;
        memset(&mk, 0, sizeof(mk));
        mk.refresh = SH_REFRESH_STACK;
        mk.stacks = 1;
        mk.max_stacks = K_BILLRO_MAX_STK;
        ShSkillRuntime *sk = sh_kit_skill_rt(rt, u->slot);
        double rem = (sk && sk->time_left > 0.1) ? (sk->time_left + 0.1) : 1.0;
        sh_kit_add_timed_buff(b, e->slot, u->slot, "billro:mark", rem, &mk);
        KitAuxSlot *ax = k_aux_get(rt, u->slot, true);
        if (ax) k_aux_add_id(ax, e->id, b->time);
    }
    int32_t stacks = sh_kit_buff_stacks(b, e->slot, "billro:mark");
    if (st->i[0] == 3 && stacks > 0 && st->f[1] > 0.0) {
        hctx->mul *= (1.0 + st->f[1] * (double)stacks);
    }
}

static void billro_on_tick(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    (void)hctx;
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShSkillRuntime *sk = rt ? sh_kit_skill_rt(rt, u->slot) : NULL;
    bool t2_on = sk && sk->charges >= 1 && !sk->active;
    ShKitBuffSpec tp;
    memset(&tp, 0, sizeof(tp));
    tp.sp_recovery_flat = st->f[7];
    sh_kit_hold_buff(b, u->slot, u->slot, "billro:t2", t2_on, &tp);
}

static bool kit_4_24_billro(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    st->f[5] = k_tbb(ctx, 0, "heal_scale", 0.4);
    st->f[6] = k_tbb(ctx, 0, "billro_t_1[enhance].heal_scale", 0.8);
    st->f[7] = k_tbb(ctx, 1, "sp_recovery_per_sec", 0.6);
    st->f[8] = k_trbb(ctx, "billro_e_002[buff].def", 0.0);
    st->f[9] = k_trbb(ctx, "billro_e_002[buff].magic_resistance", 0.0);
    st->f[10] = k_mbb(ctx, "damage_scale", 0.0);
    st->i[3] = (int32_t)fmax(1.0, floor(k_mbb(ctx, "max_valid_stack_cnt", 5.0)));

    k_phalanx_set_guard(b, u, false, 2.0, 20.0, st->f[8], st->f[9], false);
    k_on(ctx->rt, u->slot, SH_HOOK_HIT, billro_on_hit, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_TICK, billro_on_tick, st, 0);

    if (k_sel(ctx, "skchr_billro_1")) {
        st->i[0] = 1;
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.atk_pct = k_sbb(ctx, "atk", 0.7);
        sb.def_pct = k_sbb(ctx, "def", 0.7);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SEARCH, SH_SP_TIME,
                                                         k_sbb(ctx, "sp_cost", 15.0), k_sbb(ctx, "init_sp", 0.0),
                                                         k_sbb(ctx, "duration", 20.0), &sb,
                                                         billro_sk_start, billro_sk_end, NULL, st);
        if (sk) sk->max_charges = 2;
    } else if (k_sel(ctx, "skchr_billro_3")) {
        st->i[0] = 3;
        st->f[0] = k_sbb(ctx, "atk", 1.4);
        st->f[1] = k_sbb(ctx, "attack@damage_scale", 0.2);
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_ACTIVE_RANGE, SH_SP_TIME,
                                                         k_sbb(ctx, "sp_cost", 25.0), k_sbb(ctx, "init_sp", 0.0),
                                                         k_sbb(ctx, "duration", 25.0), NULL,
                                                         billro_sk_start, billro_sk_end, billro_sk_tick, st);
        if (sk) sk->max_charges = 2;
    } else {
        st->i[0] = 2;
        st->f[0] = k_sbb(ctx, "atk", 0.1);
        st->f[1] = k_sbb(ctx, "attack@sluggish", 0.3);
        st->f[2] = k_sbb(ctx, "attack@root", 0.3);
        ShKitBuffSpec sb;
        memset(&sb, 0, sizeof(sb));
        sb.bat_pct = k_bat_flat(b, u, k_sbb(ctx, "base_attack_time", -0.8));
        ShSkillRuntime *sk = sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SEARCH, SH_SP_TIME,
                                                         k_sbb(ctx, "sp_cost", 15.0), k_sbb(ctx, "init_sp", 0.0),
                                                         k_sbb(ctx, "duration", 15.0), &sb,
                                                         billro_sk_start, billro_sk_end, NULL, st);
        if (sk) { sk->max_charges = 2; sk->on_attack = billro_s2_on_attack; }
    }
    return true;
}

/* ---- 4_25 魔王 (char_4134_cetsyr) ---- */
static bool cetsyr_take_mote(KitAuxSlot *ax, double now, double cd) {
    if (!ax) return false;
    for (int32_t i = 0; i < ax->mote_count; i++) {
        if (ax->mote_ready_at[i] <= now + 1e-9) {
            ax->mote_ready_at[i] = now + cd;
            return true;
        }
    }
    return false;
}

static void cetsyr_s1_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk; (void)b; (void)u;
    ShOpKitState *st = (ShOpKitState *)user_data;
    st->f[11] = st->f[0]; /* active bard aura ratio */
}

static void cetsyr_s1_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)b; (void)u; (void)reason;
    ShOpKitState *st = (ShOpKitState *)user_data;
    st->f[11] = SH_BARD_AURA_RATIO;
}

static void cetsyr_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    KitAuxSlot *ax = k_aux_get(rt, u->slot, true);
    if (ax) {
        int32_t cap = st->i[1] + 3;
        if (cap > K_MOTE_CAP) cap = K_MOTE_CAP;
        ax->mote_count = cap;
        for (int32_t i = 0; i < cap; i++) ax->mote_ready_at[i] = -1e9;
        ax->id_count = 0;
    }
}

static void cetsyr_s2_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *user_data) {
    (void)sk; (void)dt;
    ShOpKitState *st = (ShOpKitState *)user_data;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, true, false, allies, SH_MAX_ALLIES);
    for (int32_t i = 0; i < an; i++) {
        sh_kit_inspire_stat(b, allies[i], u->slot, SH_INSPIRE_ATK, us->atk * st->f[0], 0.3);
    }
}

static void cetsyr_s2_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    KitAuxSlot *ax = k_aux_get(rt, u->slot, false);
    if (ax) {
        ax->mote_count = st->i[1];
        ax->id_count = 0;
    }
}

static void cetsyr_s3_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    st->f[11] = st->f[0];
    st->f[12] = 0.0;
    if (rt) k_range_push(rt, b, u, K_GRID_X2_21, 21);
}

static void cetsyr_s3_tick(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, double dt, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, true, false, allies, SH_MAX_ALLIES);
    for (int32_t i = 0; i < an; i++) {
        sh_kit_inspire_stat(b, allies[i], u->slot, SH_INSPIRE_HP, us->max_hp * st->f[1], 0.3);
    }
    st->f[12] += dt;
    double iv = st->f[2] > 0.5 ? st->f[2] : 2.0;
    if (st->f[12] + 1e-9 < iv) return;
    st->f[12] -= iv;
    int32_t pool[SH_MAX_ALLIES];
    int32_t pn = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, false, pool, SH_MAX_ALLIES);
    if (pn < 2) return;
    double sum_hp = 0.0, sum_max = 0.0;
    for (int32_t i = 0; i < pn; i++) {
        ShUnit *a = &b->units[pool[i]];
        const ShUnitStats *as = sh_unit_stats_fast(b, a);
        sum_hp += a->hp;
        sum_max += as->max_hp;
    }
    if (!(sum_max > 0.0)) return;
    double ratio = fmin(1.0, sum_hp / sum_max);
    for (int32_t i = 0; i < pn; i++) {
        ShUnit *a = &b->units[pool[i]];
        const ShUnitStats *as = sh_unit_stats_fast(b, a);
        a->hp = fmax(1.0, fmin(as->max_hp, as->max_hp * ratio));
    }
}

static void cetsyr_s3_end(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, ShSkillEndReason reason, void *user_data) {
    (void)sk; (void)reason;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    st->f[11] = SH_BARD_AURA_RATIO;
    if (rt) k_range_pop(rt, b, u);
}

static void cetsyr_on_tick(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !k_valid(b, st->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    double dt = (hctx && hctx->dt > 0.0) ? hctx->dt : b->dt;

    st->f[13] += dt;
    if (st->f[13] + 1e-9 < 0.25) return;
    st->f[13] -= 0.25;

    bool sk_on = rt && sh_kit_skill_active(rt, u->slot);
    const ShUnitStats *us = sh_unit_stats_fast(b, u);

    /* Bard hp_regen aura (boosted x1.5 on allies holding cetsyr:mote) */
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, false, false, allies, SH_MAX_ALLIES);
    for (int32_t i = 0; i < an; i++) {
        double reg = us->atk * st->f[11];
        if (sh_kit_has_buff(b, allies[i], "cetsyr:mote")) reg *= st->f[6];
        ShKitBuffSpec rp;
        memset(&rp, 0, sizeof(rp));
        rp.hp_regen = reg;
        sh_kit_add_timed_buff(b, allies[i], u->slot, "bard:regen", 0.5, &rp);
    }

    /* Motes */
    KitAuxSlot *ax = k_aux_get(rt, u->slot, true);
    if (ax) {
        double cd = (st->i[0] == 1 && sk_on) ? st->f[1] : st->f[4];
        if (st->i[0] == 2 && sk_on) {
            int32_t foes[SH_MAX_ENEMIES];
            int32_t fn = sh_kit_enemies_in_radius(b, u->slot, u->x, u->y, st->f[2] > 0.0 ? st->f[2] : 2.0,
                                                  true, false, false, foes, SH_MAX_ENEMIES);
            ShKitDmgOpts o;
            sh_kit_dmg_opts_default(&o, SH_DMG_TRUE, st->f[3] > 0.0 ? st->f[3] : 2.2);
            o.is_skill = true;
            for (int32_t i = 0; i < fn; i++) {
                int32_t eid = b->units[foes[i]].id;
                int32_t hi = k_aux_find_id(ax, eid);
                if (hi >= 0 && ax->times[hi] > b->time + 1e-9) continue;
                if (!cetsyr_take_mote(ax, b->time, cd)) break;
                k_aux_add_id(ax, eid, b->time + K_MOTE_GAP);
                sh_kit_deal_damage(b, u->slot, foes[i], &o);
                if (b->units[foes[i]].alive && st->f[10] > 0.0) {
                    sh_kit_apply_status(b, foes[i], u->slot, SH_STATUS_BIND, st->f[10], 0.0);
                }
            }
        } else {
            bool keep = (st->i[0] == 3 && sk_on);
            int32_t near[SH_MAX_ALLIES];
            int32_t nn = sh_kit_allies_in_radius(b, u->slot, u->x, u->y, st->f[5] > 0.0 ? st->f[5] : 1.15,
                                                 true, true, near, SH_MAX_ALLIES);
            for (int32_t i = 0; i < nn; i++) {
                if (sh_kit_has_buff(b, near[i], "cetsyr:mote")) continue;
                if (!keep && !cetsyr_take_mote(ax, b->time, cd)) break;
                ShKitBuffSpec mp;
                memset(&mp, 0, sizeof(mp));
                sh_kit_add_timed_buff(b, near[i], u->slot, "cetsyr:mote", st->f[7] > 0.0 ? st->f[7] : 6.0, &mp);
                if (st->f[8] > 0.0) sh_kit_heal(b, u->slot, near[i], us->atk * st->f[8], false, 0.0, false);
            }
        }
    }

    /* Module: >= cnt other ops in range -> +ATK% */
    if (st->f[9] > 0.0) {
        int32_t ops[SH_MAX_ALLIES];
        int32_t on = sh_kit_allies_in_range(b, u->slot, NULL, 0, true, true, ops, SH_MAX_ALLIES);
        ShKitBuffSpec mp;
        memset(&mp, 0, sizeof(mp));
        mp.atk_pct = st->f[9];
        sh_kit_hold_buff(b, u->slot, u->slot, "cetsyr:module", on >= st->i[2], &mp);
    }
}

static bool kit_4_25_cetsyr(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    ShOpKitState *st = ctx->st;
    st->flags |= SH_KIT_ST_FLAG_NO_INSPIRE;
    ShAttackProfile *p = k_prof_mut(b, u);
    if (p) p->no_attack = true;

    st->i[1] = (int32_t)fmax(1.0, floor(k_tbb(ctx, 0, "cnt", 3.0)));
    if (st->i[1] > K_MOTE_CAP) st->i[1] = K_MOTE_CAP;
    st->f[4] = k_tbb(ctx, 0, "cooldown", 6.0);
    st->f[5] = k_tbb(ctx, 0, "range_radius", 1.15);
    st->f[6] = k_tbb(ctx, 0, "attack@trait_mul", 1.5);
    st->f[7] = k_tbb(ctx, 0, "talent_duration", 6.0);
    st->f[8] = k_tbb(ctx, 0, "heal_scale", 0.0);
    st->f[9] = k_mbb(ctx, "atk", 0.0);
    st->i[2] = (int32_t)fmax(1.0, floor(k_mbb(ctx, "cnt", 2.0)));
    st->f[11] = SH_BARD_AURA_RATIO;

    KitAuxSlot *ax = k_aux_get(ctx->rt, u->slot, true);
    if (ax) {
        ax->mote_count = st->i[1];
        for (int32_t i = 0; i < ax->mote_count; i++) ax->mote_ready_at[i] = -1e9;
    }
    k_on(ctx->rt, u->slot, SH_HOOK_TICK, cetsyr_on_tick, st, 0);

    if (k_sel(ctx, "skchr_cetsyr_1")) {
        st->i[0] = 1;
        st->f[0] = k_sbb(ctx, "attack@atk_to_hp_recovery_ratio", 0.2);
        st->f[1] = k_sbb(ctx, "talent_cool_down", 3.0);
        sh_kit_setup_skill_toggle(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
                                  k_sbb(ctx, "sp_cost", 35.0), k_sbb(ctx, "init_sp", 0.0),
                                  0.0, NULL, cetsyr_s1_start, cetsyr_s1_end, NULL, st);
    } else if (k_sel(ctx, "skchr_cetsyr_2")) {
        st->i[0] = 2;
        st->f[0] = k_sbb(ctx, "attack@atk", 0.65);
        st->f[2] = k_sbb(ctx, "outside_radius", 2.0);
        st->f[3] = k_sbb(ctx, "atk_scale", 2.2);
        st->f[10] = k_sbb(ctx, "unmoveable_duration", 3.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 35.0), k_sbb(ctx, "init_sp", 15.0),
                                    k_sbb(ctx, "duration", 20.0), NULL,
                                    cetsyr_s2_start, cetsyr_s2_end, cetsyr_s2_tick, st);
    } else {
        st->i[0] = 3;
        st->f[0] = k_sbb(ctx, "attack@atk_to_hp_recovery_ratio", 0.65);
        st->f[1] = k_sbb(ctx, "max_hp", 0.65);
        st->f[2] = k_sbb(ctx, "attack@cetsyr_s_3[cal_hp_ratio].interval", 2.0);
        sh_kit_setup_skill_duration(ctx->rt, u->slot, SH_TRIG_SP_FULL, SH_SP_TIME,
                                    k_sbb(ctx, "sp_cost", 50.0), k_sbb(ctx, "init_sp", 25.0),
                                    k_sbb(ctx, "duration", 30.0), NULL,
                                    cetsyr_s3_start, cetsyr_s3_end, cetsyr_s3_tick, st);
    }
    return true;
}

/* ---- 4_26 华法琳 (char_171_bldsk) ---- */
static void bldsk_apply_plasma(ShBattle *b, ShKitRuntime *rt, ShUnit *src, int32_t dst_slot, ShOpKitState *st) {
    if (!k_valid(b, dst_slot) || !b->units[dst_slot].alive) return;
    ShKitBuffSpec pp;
    memset(&pp, 0, sizeof(pp));
    pp.atk_pct = st->f[0];
    double dur = st->f[1] > 0.0 ? st->f[1] : 15.0;
    sh_kit_add_timed_buff(b, dst_slot, src->slot, "bldsk:plasma", dur, &pp);
    KitAuxSlot *ax = k_aux_get(rt, src->slot, true);
    if (ax) {
        const ShUnitStats *ts = sh_unit_stats_fast(b, &b->units[dst_slot]);
        k_aux_add_dot(ax, dst_slot, b->units[dst_slot].id, -1, dur,
                      st->f[2] > 0.1 ? st->f[2] : 1.0,
                      ts->max_hp * (st->f[3] > 0.0 ? st->f[3] : 0.03),
                      SH_DMG_TRUE, true, true);
    }
}

static void bldsk_s2_start(ShSkillRuntime *sk, ShBattle *b, ShUnit *u, void *user_data) {
    (void)sk;
    ShOpKitState *st = (ShOpKitState *)user_data;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    bldsk_apply_plasma(b, rt, u, u->slot, st);
    int32_t allies[SH_MAX_ALLIES];
    int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, true, false, allies, SH_MAX_ALLIES);
    int32_t pick = sh_kit_pick_random_target(b, allies, an);
    if (pick >= 0) bldsk_apply_plasma(b, rt, u, pick, st);
}

static void bldsk_before_attack(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->source_slot != st->unit_slot) return;
    ShUnit *u = &b->units[st->unit_slot];
    if (!sh_kit_unit_up(u)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    ShSkillRuntime *sk = rt ? sh_kit_skill_rt(rt, u->slot) : NULL;
    if (!sk || sk->charges < 1 || sk->pending_attack) return;
    if (sh_unit_stats_fast(b, u)->flags & (SH_FLAG_STUN | SH_FLAG_SILENCE)) return;
    int32_t ts = hctx->target_slot;
    if (!k_valid(b, ts) || b->units[ts].side != SH_SIDE_ALLY || !b->units[ts].alive) return;
    if (!(k_hp_ratio(b, &b->units[ts]) < SH_KIT_HALF_HP - 1e-9)) return;
    if (sh_skill_rt_cast(sk, b, u)) {
        st->i[0] = ts;
        if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_SKILL_START)) {
            ShHookCtx sc;
            sh_hook_ctx_init(&sc);
            sc.unit_slot = u->slot;
            sc.source_slot = u->slot;
            sh_hooks_emit(b->hooks, b, SH_HOOK_SKILL_START, &sc);
        }
    }
}

static void bldsk_on_heal(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || hctx->source_slot != st->unit_slot) return;
    if (st->i[0] < 0 || hctx->target_slot != st->i[0] || !k_valid(b, hctx->target_slot)) return;
    st->i[0] = -1;
    double ratio = st->f[0] > 0.0 ? st->f[0] : 0.15;
    if (ratio > 0.0) {
        hctx->amount += sh_unit_stats_fast(b, &b->units[hctx->target_slot])->max_hp * ratio;
    }
}

static void bldsk_on_death(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st || !hctx || !k_valid(b, hctx->unit_slot)) return;
    ShUnit *u = &b->units[st->unit_slot];
    ShUnit *e = &b->units[hctx->unit_slot];
    if (e->side != SH_SIDE_ENEMY || !sh_kit_unit_up(u) || !k_in_unit_range(b, u, e)) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    if (!rt) return;
    if (st->f[4] > 0.0) sh_kit_grant_sp(rt, u->slot, st->f[4], SH_SP_REASON_GRANT);
    if (st->f[5] > 0.0) {
        int32_t allies[SH_MAX_ALLIES];
        int32_t an = sh_kit_allies_in_range(b, u->slot, NULL, 0, true, false, allies, SH_MAX_ALLIES);
        int32_t elig[SH_MAX_ALLIES];
        int32_t en = 0;
        for (int32_t i = 0; i < an; i++) {
            ShSkillRuntime *ask = sh_kit_skill_rt(rt, allies[i]);
            if (ask && ask->kind != SH_SK_PASSIVE) elig[en++] = allies[i];
            else if (!ask && b->units[allies[i]].has_skill) elig[en++] = allies[i];
        }
        int32_t pick = sh_kit_pick_random_target(b, elig, en);
        if (pick >= 0) sh_kit_grant_sp(rt, pick, st->f[5], SH_SP_REASON_GRANT);
    }
}

static void bldsk_on_tick(ShBattle *b, ShHookCtx *hctx, void *user_ctx) {
    ShOpKitState *st = (ShOpKitState *)user_ctx;
    if (!st) return;
    ShKitRuntime *rt = sh_kit_runtime_for_battle(b);
    KitAuxSlot *ax = k_aux_get(rt, st->unit_slot, false);
    if (ax) k_aux_tick_dots(ax, b, (hctx && hctx->dt > 0.0) ? hctx->dt : b->dt);
}

static bool kit_4_26_bldsk(ShBattle *b, ShUnit *u, ShOpKitCtx *ctx) {
    (void)b;
    ShOpKitState *st = ctx->st;
    st->f[4] = k_tbb(ctx, 0, "bldsk_t_1[self].sp", 2.0);
    st->f[5] = k_tbb(ctx, 0, "bldsk_t_1[rand].sp", 2.0);

    k_on(ctx->rt, u->slot, SH_HOOK_DEATH, bldsk_on_death, st, 0);
    k_on(ctx->rt, u->slot, SH_HOOK_TICK, bldsk_on_tick, st, 0);

    /* PHY-X module low-HP heal bonus (LE) */
    double hs = k_trbb(ctx, "heal_scale", 0.0);
    double hr = k_trbb(ctx, "hp_ratio", 0.0);
    if (hs > 1.0 && hr > 0.0) {
        ShTraitModSpec tm;
        memset(&tm, 0, sizeof(tm));
        tm.kind = SH_TRAIT_MOD_LOW_HP_HEAL_UP;
        tm.value = hs;
        tm.secondary = hr;
        tm.flag_a = true;
        sh_kit_install_trait_mod(ctx->rt, u->slot, &tm);
    }

    if (k_sel(ctx, "skchr_bldsk_2")) {
        st->f[0] = k_sbb(ctx, "atk", 0.45);
        st->f[1] = k_sbb(ctx, "duration", 15.0);
        st->f[2] = k_sbb(ctx, "interval", 1.0);
        st->f[3] = k_sbb(ctx, "hp_ratio", 0.03);
        sh_kit_setup_skill_instant(ctx->rt, u->slot, SH_TRIG_DEFAULT, SH_SP_TIME,
                                   k_sbb(ctx, "sp_cost", 60.0), k_sbb(ctx, "init_sp", 30.0),
                                   false, bldsk_s2_start, NULL, st);
    } else {
        st->i[0] = -1;
        st->f[0] = k_sbb(ctx, "hp_ratio", 0.15);
        int32_t max_ch = (int32_t)floor(k_sbb(ctx, "ct", k_sbb(ctx, "max_charge_time", ctx->golden ? 3.0 : 2.0)));
        if (max_ch < 1) max_ch = 2;
        sh_kit_setup_skill_charges(ctx->rt, u->slot, SH_TRIG_NEVER, SH_SP_ATTACK,
                                   k_sbb(ctx, "sp_cost", 4.0), k_sbb(ctx, "init_sp", 0.0),
                                   max_ch, true, NULL, NULL, NULL, st);
        k_on(ctx->rt, u->slot, SH_HOOK_BEFORE_ATTACK, bldsk_before_attack, st, 0);
        k_on(ctx->rt, u->slot, SH_HOOK_HEAL, bldsk_on_heal, st, 10);
    }
    return true;
}

/* =========================================================================
 * Registration Entry Point (ALL 47 Tier 3 & Tier 4 Operator Kits)
 * ========================================================================= */

static const ShOpKitEntry k_tier3_4_kits[] = {
    /* Tier 3 (21 operators) */
    { "char_103_angel",   "chess_char_3_01_a", 3, kit_3_01_angel,  "skchr_angel_3"  },
    { "char_294_ayer",    "chess_char_3_02_a", 3, kit_3_02_ayer,   "skchr_ayer_2"   },
    { "char_308_swire",   "chess_char_3_03_a", 3, kit_3_03_swire,  "skchr_swire_2"  },
    { "char_1033_swire2", "chess_char_3_04_a", 3, kit_3_04_swire2, "skchr_swire2_2" },
    { "char_263_skadi",   "chess_char_3_05_a", 3, kit_3_05_skadi,  "skchr_skadi_3"  },
    { "char_4148_philae", "chess_char_3_06_a", 3, kit_3_06_philae, "skchr_philae_2" },
    { "char_4036_forcer", "chess_char_3_07_a", 3, kit_3_07_forcer, "skchr_forcer_2" },
    { "char_388_mint",    "chess_char_3_08_a", 3, kit_3_08_mint,   "skchr_mint_2"   },
    { "char_4079_haini",  "chess_char_3_09_a", 3, kit_3_09_haini,  "skchr_haini_2"  },
    { "char_440_pinecn",  "chess_char_3_10_a", 3, kit_3_10_pinecn, "skchr_pinecn_2" },
    { "char_4211_snhunt", "chess_char_3_11_a", 3, kit_3_11_snhunt, "skchr_snhunt_2" },
    { "char_423_blemsh",  "chess_char_3_12_a", 3, kit_3_12_blemsh, "skchr_blemsh_3" },
    { "char_4054_malist", "chess_char_3_13_a", 3, kit_3_13_malist, "skchr_malist_2" },
    { "char_174_slbell",  "chess_char_3_14_a", 3, kit_3_14_slbell, "skchr_slbell_2" },
    { "char_254_vodfox",  "chess_char_3_15_a", 3, kit_3_15_vodfox, "skchr_vodfox_2" },
    { "char_150_snakek",  "chess_char_3_16_a", 3, kit_3_16_snakek, "skchr_snakek_2" },
    { "char_126_shotst",  "chess_char_3_17_a", 3, kit_3_17_shotst, "skchr_shotst_2" },
    { "char_4026_vulpis", "chess_char_3_18_a", 3, kit_3_18_vulpis, "skchr_vulpis_3" },
    { "char_427_vigil",   "chess_char_3_19_a", 3, kit_3_19_vigil,  "skchr_vigil_3"  },
    { "char_4013_kjera",  "chess_char_3_20_a", 3, kit_3_20_kjera,  "skchr_kjera_2"  },
    { "char_332_archet",  "chess_char_3_21_a", 3, kit_3_21_archet, "skchr_archet_3" },

    /* Tier 4 (26 operators) */
    { "char_4194_rmixer", "chess_char_4_01_a", 4, kit_4_01_rmixer, "skchr_rmixer_3" },
    { "char_213_mostma",  "chess_char_4_02_a", 4, kit_4_02_mostma, "skchr_mostma_3" },
    { "char_4013_kjera",  "chess_char_4_03_a", 4, kit_4_03_kjera,  "skchr_kjera_2"  },
    { "char_4087_ines",   "chess_char_4_04_a", 4, kit_4_04_ines,   "skchr_ines_2"   },
    { "char_344_beewax",  "chess_char_4_05_a", 4, kit_4_05_beewax, "skchr_beewax_2" },
    { "char_1021_kroos2", "chess_char_4_06_a", 4, kit_4_06_kroos2, "skchr_kroos2_2" },
    { "char_222_bpipe",   "chess_char_4_07_a", 4, kit_4_07_bpipe,  "skchr_bpipe_2"  },
    { "char_4163_rosesa", "chess_char_4_08_a", 4, kit_4_08_rosesa, "skchr_rosesa_2" },
    { "char_437_mizuki",  "chess_char_4_09_a", 4, kit_4_09_mizuki, "skchr_mizuki_2" },
    { "char_446_aroma",   "chess_char_4_10_a", 4, kit_4_10_aroma,  "skchr_aroma_2"  },
    { "char_4162_cathy",  "chess_char_4_11_a", 4, kit_4_11_cathy,  "skchr_cathy_2"  },
    { "char_474_glady",   "chess_char_4_12_a", 4, kit_4_12_glady,  "skchr_glady_3"  },
    { "char_206_gnosis",  "chess_char_4_13_a", 4, kit_4_13_gnosis, "skchr_gnosis_2" },
    { "char_373_lionhd",  "chess_char_4_14_a", 4, kit_4_14_lionhd, "skchr_lionhd_2" },
    { "char_4196_reckpr", "chess_char_4_15_a", 4, kit_4_15_reckpr, "skchr_reckpr_2" },
    { "char_1028_texas2", "chess_char_4_16_a", 4, kit_4_16_texas2, "skchr_texas2_3" },
    { "char_136_hsguma",  "chess_char_4_17_a", 4, kit_4_17_hsguma, "skchr_hsguma_2" },
    { "char_311_mudrok",  "chess_char_4_18_a", 4, kit_4_18_mudrok, "skchr_mudrok_2" },
    { "char_420_flamtl",  "chess_char_4_19_a", 4, kit_4_19_flamtl, "skchr_flamtl_3" },
    { "char_430_fartth",  "chess_char_4_20_a", 4, kit_4_20_fartth, "skchr_fartth_3" },
    { "char_128_plosis",  "chess_char_4_21_a", 4, kit_4_21_plosis, "skchr_plosis_2" },
    { "char_172_svrash",  "chess_char_4_22_a", 4, kit_4_22_svrash, "skchr_svrash_3" },
    { "char_1026_gvial2", "chess_char_4_23_a", 4, kit_4_23_gvial2, "skchr_gvial2_3" },
    { "char_426_billro",  "chess_char_4_24_a", 4, kit_4_24_billro, "skchr_billro_2" },
    { "char_4134_cetsyr", "chess_char_4_25_a", 4, kit_4_25_cetsyr, "skchr_cetsyr_3" },
    { "char_171_bldsk",   "chess_char_4_26_a", 4, kit_4_26_bldsk,  "skchr_bldsk_1"  },
};

_Static_assert(sizeof(k_tier3_4_kits) / sizeof(k_tier3_4_kits[0]) == 47,
               "Tier 3 & Tier 4 registry must contain exactly 47 operator kits");

static void k34_reset_battle(const ShBattle *b, const ShKitRuntime *rt) {
    for (int32_t i = 0; i < K_AUX_CAP; i++) {
        if (g_aux_pool[i].used && ((b && g_aux_pool[i].battle == b) || (rt && g_aux_pool[i].rt == rt))) {
            g_aux_pool[i].used = false;
        }
    }
    if (b) {
        for (int32_t i = 0; i < K_RANGE_BK_CAP; i++) {
            if (g_range_bk[i].active && g_range_bk[i].battle == b) {
                g_range_bk[i].active = false;
            }
        }
    }
}

SH_API void sh_opkits_register_tier3_4(ShOpKitRegistry *reg) {
    sh_kit_register_reset_cb(k34_reset_battle);
    if (!reg) reg = sh_opkit_registry_default();
    sh_opkit_register_batch(reg, k_tier3_4_kits,
                            (int32_t)(sizeof(k_tier3_4_kits) / sizeof(k_tier3_4_kits[0])));
}
