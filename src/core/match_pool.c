/* src/core/match_pool.c — Pure C23 Shared Card Pool, Shared Item Pool,
 * Static Pool Split, and Match Economy / Prep Engine (100% RNG-exact parity). */

#include "stronghold/sh_match.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * Internal Helpers
 * ========================================================================= */

static void sort_i32_asc(int32_t *arr, int32_t n) {
    for (int32_t i = 1; i < n; i++) {
        int32_t key = arr[i];
        int32_t j = i - 1;
        while (j >= 0 && arr[j] > key) {
            arr[j + 1] = arr[j];
            j--;
        }
        arr[j + 1] = key;
    }
}

static bool i32_in_array(const int32_t *arr, int32_t n, int32_t val) {
    for (int32_t i = 0; i < n; i++) {
        if (arr[i] == val) return true;
    }
    return false;
}

static const ShBondMeta *find_bond_meta(const ShBondMeta *bonds, int32_t num_bonds, int32_t id) {
    for (int32_t i = 0; i < num_bonds; i++) {
        if (bonds[i].id == id) return &bonds[i];
    }
    return NULL;
}

/* Exact port of sample(arr, n, rng): copies arr, ALWAYS shuffles via sh_rng_shuffle_i32,
 * and outputs min(max(0, n), len) prefix elements. */
static int32_t sample_i32(const int32_t *src, int32_t len, int32_t n, ShRng *rng, int32_t *out) {
    int32_t tmp[SH_MAX_BOND_DEFS];
    if (len > SH_MAX_BOND_DEFS) len = SH_MAX_BOND_DEFS;
    for (int32_t i = 0; i < len; i++) tmp[i] = src[i];
    sh_rng_shuffle_i32(rng, tmp, len);
    int32_t take = n;
    if (take < 0) take = 0;
    if (take > len) take = len;
    for (int32_t i = 0; i < take; i++) out[i] = tmp[i];
    return take;
}

static int16_t clamp_i16(int32_t v) {
    if (v > INT16_MAX) return INT16_MAX;
    if (v < INT16_MIN) return INT16_MIN;
    return (int16_t)v;
}

/* =========================================================================
 * Section 1: Per-Match Disabled Bond Draw & Chess Banning
 * ========================================================================= */

int32_t sh_banned_chess_for_bonds(const ShBondMeta *bonds, int32_t num_bonds,
                                  const ShChessBonds *chess_list, int32_t num_chess,
                                  const int32_t *drawn, int32_t drawn_count,
                                  const int32_t *static_off, int32_t static_off_count,
                                  bool regulation_bond_draw,
                                  int32_t *out_banned, int32_t max_banned) {
    if (!chess_list || num_chess <= 0) return 0;

    int32_t off[SH_MAX_BOND_DEFS * 2];
    int32_t off_count = 0;
    for (int32_t i = 0; i < drawn_count && off_count < SH_MAX_BOND_DEFS * 2; i++) {
        off[off_count++] = drawn[i];
    }
    for (int32_t i = 0; i < static_off_count && off_count < SH_MAX_BOND_DEFS * 2; i++) {
        off[off_count++] = static_off[i];
    }

    int32_t banned_count = 0;
    for (int32_t i = 0; i < num_chess; i++) {
        const ShChessBonds *c = &chess_list[i];
        int32_t bc = c->bond_count;
        if (bc > 4) bc = 4;
        if (bc <= 0) continue;

        bool excluded = false;
        if (!regulation_bond_draw) {
            excluded = true;
            for (int32_t k = 0; k < bc; k++) {
                if (!i32_in_array(off, off_count, c->bonds[k])) {
                    excluded = false;
                    break;
                }
            }
        } else {
            int32_t core_bonds[4];
            int32_t core_cnt = 0;
            for (int32_t k = 0; k < bc; k++) {
                const ShBondMeta *bm = find_bond_meta(bonds, num_bonds, c->bonds[k]);
                if (bm && bm->is_core) core_bonds[core_cnt++] = c->bonds[k];
            }
            const int32_t *rel = core_cnt > 0 ? core_bonds : c->bonds;
            int32_t rel_cnt = core_cnt > 0 ? core_cnt : bc;
            excluded = true;
            for (int32_t k = 0; k < rel_cnt; k++) {
                if (!i32_in_array(off, off_count, rel[k])) {
                    excluded = false;
                    break;
                }
            }
        }

        if (excluded) {
            if (out_banned && banned_count < max_banned) {
                out_banned[banned_count] = c->chess_id;
            }
            banned_count++;
        }
    }
    return banned_count;
}

void sh_draw_disabled_bonds(const ShBondMeta *bonds, int32_t num_bonds,
                            const ShChessBonds *chess_list, int32_t num_chess,
                            int32_t n_core, int32_t n_addon,
                            bool regulation_bond_draw, bool is_solo,
                            ShRng *rng, ShDisabledBondsResult *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->choice_picked = -1;
    if (!bonds || num_bonds <= 0 || !rng) return;

    int32_t core[SH_MAX_BOND_DEFS];
    int32_t addon[SH_MAX_BOND_DEFS];
    int32_t core_cnt = 0;
    int32_t addon_cnt = 0;

    for (int32_t i = 0; i < num_bonds && i < SH_MAX_BOND_DEFS; i++) {
        const ShBondMeta *b = &bonds[i];
        if (b->static_off) {
            if (out->static_off_count < SH_MAX_BOND_DEFS) {
                out->static_off[out->static_off_count++] = b->id;
            }
            continue;
        }
        if (b->weight > 0) {
            if (b->is_core) core[core_cnt++] = b->id;
            else addon[addon_cnt++] = b->id;
        }
    }
    sort_i32_asc(out->static_off, out->static_off_count);

    if (regulation_bond_draw) {
        int32_t shuffled_core[SH_MAX_BOND_DEFS];
        int32_t sc_len = sample_i32(core, core_cnt, core_cnt, rng, shuffled_core);
        int32_t half = sc_len / 2;

        if (is_solo) {
            out->has_choice = true;
            out->choice_group_len = half;
            out->choice_picked = -1;
            for (int32_t i = 0; i < half; i++) {
                out->choice_groups[0][i] = shuffled_core[i];
                out->choice_groups[1][i] = shuffled_core[half + i];
            }
        } else {
            int32_t take_core = n_core;
            if (take_core < 0) take_core = 0;
            if (take_core > sc_len) take_core = sc_len;
            for (int32_t i = 0; i < take_core; i++) {
                out->drawn[out->drawn_count++] = shuffled_core[i];
            }
        }

        int32_t addon_off[SH_MAX_BOND_DEFS];
        int32_t addon_off_cnt = sample_i32(addon, addon_cnt, n_addon, rng, addon_off);
        for (int32_t i = 0; i < addon_off_cnt && out->drawn_count < SH_MAX_BOND_DEFS; i++) {
            out->drawn[out->drawn_count++] = addon_off[i];
        }
        sort_i32_asc(out->drawn, out->drawn_count);
    } else {
        int32_t core_off[SH_MAX_BOND_DEFS];
        int32_t addon_off[SH_MAX_BOND_DEFS];
        int32_t core_off_cnt = sample_i32(core, core_cnt, n_core, rng, core_off);
        int32_t addon_off_cnt = sample_i32(addon, addon_cnt, n_addon, rng, addon_off);
        for (int32_t i = 0; i < core_off_cnt && out->drawn_count < SH_MAX_BOND_DEFS; i++) {
            out->drawn[out->drawn_count++] = core_off[i];
        }
        for (int32_t i = 0; i < addon_off_cnt && out->drawn_count < SH_MAX_BOND_DEFS; i++) {
            out->drawn[out->drawn_count++] = addon_off[i];
        }
        sort_i32_asc(out->drawn, out->drawn_count);
    }

    out->banned_count = sh_banned_chess_for_bonds(
        bonds, num_bonds, chess_list, num_chess,
        out->drawn, out->drawn_count,
        out->static_off, out->static_off_count,
        regulation_bond_draw,
        out->banned, SH_MAX_CHESS_DEFS
    );
}

/* =========================================================================
 * Section 2: Pool Group Sizing (shared/poolPlan.js)
 * ========================================================================= */

double sh_pool_scale(int32_t n) {
    return (n > SH_MAX_SEATS) ? ((double)n / (double)SH_MAX_SEATS) : 1.0;
}

bool sh_auto_pool_sizes(int32_t count, bool experimental, bool independent,
                        bool fixed_chunks, bool legacy_six,
                        int32_t *out_sizes, int32_t *out_groups, double *out_scale) {
    if (count <= 0) {
        if (out_groups) *out_groups = 0;
        if (out_scale) *out_scale = 1.0;
        return false;
    }

    const bool chunked = experimental && fixed_chunks && !independent;
    const bool enlarged = experimental && !independent && !chunked &&
                          (count == 5 || (count == 6 && legacy_six));
    const int32_t groups = independent
        ? count
        : ((chunked || (experimental && !enlarged && count >= 6)) ? ((count + 3) / 4) : 1);

    if (out_sizes) {
        if (chunked) {
            for (int32_t i = 0; i < groups; i++) {
                int32_t rem = count - i * 4;
                out_sizes[i] = rem < 4 ? rem : 4;
            }
        } else {
            int32_t base = count / groups;
            int32_t extra = count % groups;
            for (int32_t i = 0; i < groups; i++) {
                out_sizes[i] = base + (i < extra ? 1 : 0);
            }
        }
    }

    if (out_groups) *out_groups = groups;
    if (out_scale) *out_scale = enlarged ? ((double)count / 4.0) : 1.0;
    return enlarged;
}

int32_t sh_canonical_pool_plan(const int32_t *plan, int32_t capacity, int32_t *out_plan) {
    if (!plan || !out_plan || capacity <= 0 || capacity > SH_MAX_PLAYER_CAPACITY) return 0;
    int32_t seen_key[SH_MAX_PLAYER_CAPACITY];
    int32_t seen_cnt = 0;

    for (int32_t i = 0; i < capacity; i++) {
        int32_t p = plan[i];
        int32_t mapped = -1;
        for (int32_t k = 0; k < seen_cnt; k++) {
            if (seen_key[k] == p) {
                mapped = k;
                break;
            }
        }
        if (mapped < 0) {
            mapped = seen_cnt;
            seen_key[seen_cnt++] = p;
        }
        out_plan[i] = mapped;
    }
    return seen_cnt;
}

/* =========================================================================
 * Section 3: Compact Flat-Array ShSharedPool & ShPoolShare
 * ========================================================================= */

bool sh_shared_pool_init(ShSharedPool *pool, int32_t num_chess,
                         const int32_t *ids, const int32_t *base_copies,
                         const uint8_t *tiers, const uint8_t *banned_flags,
                         double scale) {
    if (!pool) return false;
    if (num_chess < 0 || num_chess > SH_MAX_CHESS_DEFS) return false;
    if (!isfinite(scale) || scale < 1.0 || scale > SH_MAX_POOL_SCALE) return false;

    memset(pool, 0, sizeof(*pool));
    pool->parent = NULL;
    pool->scale = scale;
    pool->num_chess = num_chess;
    pool->seat_player_id = -1;

    for (int32_t i = 0; i < num_chess; i++) {
        ShPoolEntry *e = &pool->entries[i];
        e->id = ids ? ids[i] : i;
        e->tier = tiers ? tiers[i] : 1;
        if (banned_flags && banned_flags[i]) {
            e->cap = 0;
            e->left = 0;
            e->active = 0;
            continue;
        }
        int32_t base = base_copies ? base_copies[i] : 0;
        int32_t cap = (scale == 1.0) ? base : (int32_t)ceil((double)base * scale);
        if (cap <= 0) {
            e->cap = 0;
            e->left = 0;
            e->active = 0;
            continue;
        }
        e->cap = cap;
        e->left = cap;
        e->active = 1;
    }
    return true;
}

void sh_pool_share_init(ShPoolShare *share, ShSharedPool *parent_group_pool, int32_t seat_player_id) {
    if (!share || !parent_group_pool) return;
    memset(share, 0, sizeof(*share));
    share->parent = parent_group_pool;
    share->scale = 1.0;
    share->num_chess = parent_group_pool->num_chess;
    share->seat_player_id = seat_player_id;

    for (int32_t i = 0; i < parent_group_pool->num_chess; i++) {
        const ShPoolEntry *pe = &parent_group_pool->entries[i];
        ShPoolEntry *se = &share->entries[i];
        se->id = pe->id;
        se->tier = pe->tier;
        se->cap = 0;
        se->left = 0;
        se->active = pe->active;
    }
}

bool sh_pool_has(const ShSharedPool *pool, int32_t chess_idx) {
    if (!pool || chess_idx < 0 || chess_idx >= pool->num_chess) return false;
    return pool->entries[chess_idx].active != 0;
}

int32_t sh_pool_cap(const ShSharedPool *pool, int32_t chess_idx) {
    if (!pool || chess_idx < 0 || chess_idx >= pool->num_chess) return 0;
    const ShPoolEntry *e = &pool->entries[chess_idx];
    return e->active ? e->cap : 0;
}

int32_t sh_pool_left(const ShSharedPool *pool, int32_t chess_idx) {
    if (!pool || chess_idx < 0 || chess_idx >= pool->num_chess) return 0;
    const ShPoolEntry *e = &pool->entries[chess_idx];
    if (!e->active || e->left <= 0) return 0;
    return e->left;
}

int32_t sh_pool_raw_left(const ShSharedPool *pool, int32_t chess_idx) {
    if (!pool || chess_idx < 0 || chess_idx >= pool->num_chess) return 0;
    const ShPoolEntry *e = &pool->entries[chess_idx];
    return e->active ? e->left : 0;
}

int32_t sh_pool_total_left(const ShSharedPool *pool) {
    if (!pool) return 0;
    int32_t total = 0;
    for (int32_t i = 0; i < pool->num_chess; i++) {
        const ShPoolEntry *e = &pool->entries[i];
        if (e->active && e->left > 0) total += e->left;
    }
    return total;
}

int32_t sh_shared_pool_take(ShSharedPool *pool, int32_t chess_idx, int32_t n, bool overdraw) {
    if (!pool || chess_idx < 0 || chess_idx >= pool->num_chess || n <= 0) return 0;
    ShPoolEntry *e = &pool->entries[chess_idx];
    if (!e->active) return 0;

    int32_t avail = e->left > 0 ? e->left : 0;
    int32_t k = overdraw ? n : (n < avail ? n : avail);
    e->left -= k;
    if (k != 0 && pool->parent) {
        pool->parent->entries[chess_idx].left -= k;
    }
    return k;
}

int32_t sh_shared_pool_give(ShSharedPool *pool, int32_t chess_idx, int32_t n) {
    if (!pool || chess_idx < 0 || chess_idx >= pool->num_chess || n <= 0) return 0;
    ShPoolEntry *e = &pool->entries[chess_idx];
    if (!e->active) return 0;

    int32_t room = e->cap - e->left;
    int32_t k = n < room ? n : room;
    if (k < 0) k = 0;
    e->left += k;
    if (k != 0 && pool->parent) {
        pool->parent->entries[chess_idx].left += k;
    }
    return k;
}

int32_t sh_shared_pool_roll(const ShSharedPool *pool, ShRng *rng, const ShPoolRollOpts *opts) {
    if (!pool || !rng) return -1;

    const int32_t max_tier = (opts && opts->max_tier > 0) ? opts->max_tier : SH_MAX_TIERS;
    const int32_t exact_tier = (opts && opts->exact_tier >= 1) ? opts->exact_tier : -1;
    const ShPoolFilterFn filter = opts ? opts->filter : NULL;
    void *filter_ctx = opts ? opts->filter_ctx : NULL;
    const ShExtraPoolEntry *extra = opts ? opts->extra : NULL;
    const int32_t extra_count = (opts && extra && opts->extra_count > 0) ? opts->extra_count : 0;
    const bool ignore_counts = opts ? opts->ignore_counts : false;
    const double *tilt_weights = opts ? opts->tilt_weights : NULL;
    const double *extra_tilt_weights = opts ? opts->extra_tilt_weights : NULL;
    const ShPoolTiltFn tilt_fn = opts ? opts->tilt_fn : NULL;
    void *tilt_ctx = opts ? opts->tilt_ctx : NULL;
    const bool use_tilt = (tilt_fn != NULL || tilt_weights != NULL || extra_tilt_weights != NULL);

    /* Stack-allocated eligible buffers (zero heap allocation) */
    enum { MAX_EL = SH_MAX_CHESS_DEFS + 64 };
    int32_t el_id[MAX_EL];
    double  el_w[MAX_EL];
    uint8_t el_tier[MAX_EL];
    int32_t el_cnt = 0;

    /* Scan main pool entries in deterministic insertion order */
    for (int32_t i = 0; i < pool->num_chess && el_cnt < MAX_EL; i++) {
        const ShPoolEntry *e = &pool->entries[i];
        if (!e->active) continue;
        if (!ignore_counts && e->left <= 0) continue;
        if (exact_tier >= 1 ? ((int32_t)e->tier != exact_tier) : ((int32_t)e->tier > max_tier)) continue;
        if (filter && !filter(e->id, e, filter_ctx)) continue;

        double w = ignore_counts ? 1.0 : (double)e->left;
        if (!tilt_fn && tilt_weights) {
            double tw = tilt_weights[i];
            w = (isfinite(tw) && tw > 0.0) ? tw : 0.0;
        }
        el_id[el_cnt] = e->id;
        el_w[el_cnt] = w;
        el_tier[el_cnt] = e->tier;
        el_cnt++;
    }

    /* Scan optional extra private DIY stock entries after pool entries */
    for (int32_t k = 0; k < extra_count && el_cnt < MAX_EL; k++) {
        const ShExtraPoolEntry *ex = &extra[k];
        if (!ignore_counts && ex->left <= 0) continue;
        if (exact_tier >= 1) {
            if ((int32_t)ex->tier != exact_tier) continue;
        } else {
            if ((int32_t)ex->tier > max_tier && ex->tier_exempt != 1) continue;
        }
        if (filter) {
            ShPoolEntry synth = { .id = ex->id, .cap = ex->left, .left = ex->left, .tier = ex->tier, .active = 1 };
            if (!filter(ex->id, &synth, filter_ctx)) continue;
        }

        double w = ignore_counts ? 1.0 : (double)ex->left;
        if (!tilt_fn && extra_tilt_weights) {
            double tw = extra_tilt_weights[k];
            w = (isfinite(tw) && tw > 0.0) ? tw : 0.0;
        }
        el_id[el_cnt] = ex->id;
        el_w[el_cnt] = w;
        el_tier[el_cnt] = ex->tier;
        el_cnt++;
    }

    if (el_cnt == 0) return -1;

    if (tilt_fn) {
        tilt_fn(el_id, el_w, el_tier, el_cnt, tilt_ctx);
    }

    double total = 0.0;
    for (int32_t i = 0; i < el_cnt; i++) {
        if (use_tilt) {
            double w = (isfinite(el_w[i]) && el_w[i] > 0.0) ? el_w[i] : 0.0;
            el_w[i] = w;
            total += w;
        } else {
            total += el_w[i];
        }
    }

    /* 0 RNG draws when total <= 0 */
    if (!(total > 0.0)) return -1;

    /* Exact 1 RNG draw */
    double r = sh_rng_next(rng) * total;
    if (use_tilt) {
        int32_t last = -1;
        for (int32_t i = 0; i < el_cnt; i++) {
            double w = el_w[i];
            if (w > 0.0) {
                last = el_id[i];
                r -= w;
                if (r < 0.0) return el_id[i];
            }
        }
        return last;
    } else {
        for (int32_t i = 0; i < el_cnt; i++) {
            r -= el_w[i];
            if (r < 0.0) return el_id[i];
        }
        return el_id[el_cnt - 1];
    }
}

int32_t sh_shared_pool_tier_shares(const ShSharedPool *pool, int32_t max_tier,
                                   double out_shares[SH_MAX_TIERS + 1]) {
    if (!out_shares) return 0;
    for (int32_t t = 0; t <= SH_MAX_TIERS; t++) out_shares[t] = 0.0;
    if (!pool) return 0;

    int32_t sum_by_tier[SH_MAX_TIERS + 1] = {0};
    int32_t total = 0;
    for (int32_t i = 0; i < pool->num_chess; i++) {
        const ShPoolEntry *e = &pool->entries[i];
        if (!e->active || e->left <= 0) continue;
        if ((int32_t)e->tier > max_tier || e->tier < 1 || e->tier > SH_MAX_TIERS) continue;
        sum_by_tier[e->tier] += e->left;
        total += e->left;
    }

    if (total <= 0) return 0;
    int32_t active_tiers = 0;
    for (int32_t t = 1; t <= SH_MAX_TIERS; t++) {
        if (sum_by_tier[t] > 0) {
            out_shares[t] = (double)sum_by_tier[t] / (double)total;
            active_tiers++;
        }
    }
    return active_tiers;
}

/* =========================================================================
 * Section 4: Compact ShSharedItemPool & rollItem
 * ========================================================================= */

bool sh_item_pool_init(ShSharedItemPool *pool, int32_t num_items,
                       const int32_t *base_caps, const uint8_t *tiers,
                       const uint8_t *is_golden, const int16_t *base_item_idx,
                       const int16_t *give_bond_id, const uint8_t *shop_eligible,
                       double scale) {
    if (!pool) return false;
    if (num_items < 0 || num_items > SH_MAX_ITEM_DEFS) return false;
    if (!isfinite(scale) || scale < 1.0 || scale > SH_MAX_POOL_SCALE) return false;

    memset(pool, 0, sizeof(*pool));
    pool->scale = scale;
    pool->num_items = num_items;
    pool->has_custom_caps = 0;

    for (int32_t i = 0; i < num_items; i++) {
        int32_t bc = base_caps ? base_caps[i] : SH_ITEM_UNCAPPED;
        pool->base_cap[i] = (bc < 0) ? (int16_t)SH_ITEM_UNCAPPED : clamp_i16(bc);
        pool->held[i] = 0;
        pool->debt[i] = 0;
        pool->base_item_idx[i] = base_item_idx ? base_item_idx[i] : (int16_t)i;
        pool->give_bond_id[i] = give_bond_id ? give_bond_id[i] : (int16_t)-1;
        pool->is_golden[i] = is_golden ? (is_golden[i] ? 1 : 0) : 0;
        pool->tier[i] = tiers ? tiers[i] : 1;
        pool->shop_eligible[i] = shop_eligible ? (shop_eligible[i] ? 1 : 0) : 1;
    }
    return true;
}

static inline int32_t item_base_of(const ShSharedItemPool *pool, int32_t item_idx) {
    int32_t b = pool->base_item_idx[item_idx];
    if (b < 0 || b >= pool->num_items) return item_idx;
    return b;
}

int32_t sh_item_pool_need(const ShSharedItemPool *pool, int32_t item_idx) {
    if (!pool || item_idx < 0 || item_idx >= pool->num_items) return 1;
    return pool->is_golden[item_idx] ? 2 : 1;
}

bool sh_item_pool_has_cap(const ShSharedItemPool *pool, int32_t item_idx) {
    if (!pool || item_idx < 0 || item_idx >= pool->num_items) return false;
    int32_t b = item_base_of(pool, item_idx);
    return pool->base_cap[b] >= 0;
}

int32_t sh_item_pool_cap(const ShSharedItemPool *pool, int32_t item_idx) {
    if (!pool || item_idx < 0 || item_idx >= pool->num_items) return INT32_MAX;
    int32_t b = item_base_of(pool, item_idx);
    int32_t bc = pool->base_cap[b];
    if (bc < 0) return INT32_MAX;
    if (pool->has_custom_caps || pool->scale == 1.0) return bc;
    return (int32_t)ceil((double)bc * pool->scale);
}

int32_t sh_item_pool_held(const ShSharedItemPool *pool, int32_t item_idx) {
    if (!pool || item_idx < 0 || item_idx >= pool->num_items) return 0;
    int32_t b = item_base_of(pool, item_idx);
    return pool->held[b];
}

int32_t sh_item_pool_raw_left(const ShSharedItemPool *pool, int32_t item_idx) {
    if (!pool || item_idx < 0 || item_idx >= pool->num_items) return INT32_MAX;
    if (!sh_item_pool_has_cap(pool, item_idx)) return INT32_MAX;
    int32_t b = item_base_of(pool, item_idx);
    return sh_item_pool_cap(pool, item_idx) - (int32_t)pool->held[b];
}

int32_t sh_item_pool_left(const ShSharedItemPool *pool, int32_t item_idx) {
    int32_t raw = sh_item_pool_raw_left(pool, item_idx);
    if (raw == INT32_MAX) return INT32_MAX;
    return raw > 0 ? raw : 0;
}

bool sh_item_pool_can_gain(const ShSharedItemPool *pool, int32_t item_idx) {
    if (!pool || item_idx < 0 || item_idx >= pool->num_items) return false;
    if (!sh_item_pool_has_cap(pool, item_idx)) return true;
    return sh_item_pool_left(pool, item_idx) >= sh_item_pool_need(pool, item_idx);
}

int32_t sh_item_pool_debt_of(const ShSharedItemPool *pool, int32_t item_idx) {
    if (!pool || item_idx < 0 || item_idx >= pool->num_items) return 0;
    int32_t b = item_base_of(pool, item_idx);
    return pool->debt[b];
}

int32_t sh_item_pool_on_add(ShSharedItemPool *pool, int32_t item_idx) {
    if (!pool || item_idx < 0 || item_idx >= pool->num_items) return 0;
    int32_t b = item_base_of(pool, item_idx);
    int32_t nh = (int32_t)pool->held[b] + sh_item_pool_need(pool, item_idx);
    pool->held[b] = clamp_i16(nh);
    return pool->held[b];
}

int32_t sh_item_pool_on_remove(ShSharedItemPool *pool, int32_t item_idx) {
    if (!pool || item_idx < 0 || item_idx >= pool->num_items) return 0;
    int32_t b = item_base_of(pool, item_idx);
    int32_t nh = (int32_t)pool->held[b] - sh_item_pool_need(pool, item_idx);
    if (nh < 0) nh = 0;
    pool->held[b] = (int16_t)nh;
    return pool->held[b];
}

int32_t sh_item_pool_owe(ShSharedItemPool *pool, int32_t item_idx, int32_t copies) {
    if (!pool || item_idx < 0 || item_idx >= pool->num_items || copies <= 0) return 0;
    int32_t b = item_base_of(pool, item_idx);
    if (pool->base_cap[b] < 0) return 0;
    int32_t nd = (int32_t)pool->debt[b] + copies;
    pool->debt[b] = clamp_i16(nd);
    return copies;
}

int32_t sh_item_pool_repay(ShSharedItemPool *pool, int32_t item_idx, int32_t copies) {
    if (!pool || item_idx < 0 || item_idx >= pool->num_items || copies <= 0) return 0;
    int32_t b = item_base_of(pool, item_idx);
    int32_t cur = pool->debt[b];
    if (cur <= 0) return 0;
    int32_t k = copies < cur ? copies : cur;
    pool->debt[b] = (int16_t)(cur - k);
    return k;
}

int32_t sh_item_pool_pick(const ShSharedItemPool *pool, ShRng *rng,
                          const int32_t *ids, int32_t id_count,
                          const double *weights) {
    if (!pool || !rng || !ids || id_count <= 0) return -1;

    uint64_t seen[4] = {0, 0, 0, 0};
    int32_t list[SH_MAX_ITEM_DEFS];
    double  wlist[SH_MAX_ITEM_DEFS];
    int32_t cnt = 0;
    double  total = 0.0;

    for (int32_t i = 0; i < id_count && cnt < SH_MAX_ITEM_DEFS; i++) {
        int32_t id = ids[i];
        if (id < 0 || id >= pool->num_items) continue;
        uint64_t bit = UINT64_C(1) << (uint32_t)(id & 63);
        int32_t word = id >> 6;
        if (seen[word] & bit) continue;
        seen[word] |= bit;

        if (!sh_item_pool_can_gain(pool, id)) continue;
        double w = 1.0;
        if (weights) {
            double raw_w = weights[id];
            w = (isfinite(raw_w) && raw_w > 0.0) ? raw_w : 0.0;
        }
        list[cnt] = id;
        wlist[cnt] = w;
        total += w;
        cnt++;
    }

    /* 0 RNG draws when total <= 0 */
    if (!(total > 0.0)) return -1;

    /* Exact 1 RNG draw */
    double r = sh_rng_next(rng) * total;
    for (int32_t i = 0; i < cnt; i++) {
        r -= wlist[i];
        if (r < 0.0) return list[i];
    }
    return list[cnt - 1];
}

static int32_t weighted_pick_unstocked(ShRng *rng, const int32_t *list, int32_t cnt,
                                       const double *weights) {
    double total = 0.0;
    for (int32_t i = 0; i < cnt; i++) {
        double w = weights[list[i]];
        if (isfinite(w) && w > 0.0) total += w;
    }
    if (!(total > 0.0)) return -1;
    double r = sh_rng_next(rng) * total;
    int32_t last = -1;
    for (int32_t i = 0; i < cnt; i++) {
        double w = weights[list[i]];
        if (!(isfinite(w) && w > 0.0)) w = 0.0;
        if (w > 0.0) last = list[i];
        r -= w;
        if (r < 0.0) return list[i];
    }
    return last;
}

static int32_t choose_item_in_tier(const ShSharedItemPool *item_pool, ShRng *rng,
                                   int32_t tier, const ShItemRollOpts *opts) {
    if (!item_pool) return -1;
    int32_t list[SH_MAX_ITEM_DEFS];
    int32_t cnt = 0;

    for (int32_t i = 0; i < item_pool->num_items; i++) {
        if (!item_pool->shop_eligible[i]) continue;
        if ((int32_t)item_pool->tier[i] != tier) continue;
        if (!sh_item_pool_can_gain(item_pool, i)) continue;
        list[cnt++] = i;
    }
    if (cnt == 0) return -1;

    const uint64_t bias_mask = opts ? opts->bias_bond_mask : 0u;
    const double *weights = opts ? opts->item_weights : NULL;

    int32_t biased[SH_MAX_ITEM_DEFS];
    int32_t bcnt = 0;
    if (bias_mask != 0u) {
        for (int32_t i = 0; i < cnt; i++) {
            int32_t id = list[i];
            int16_t bid = item_pool->give_bond_id[id];
            if (bid >= 0 && bid < 64 && ((bias_mask & (UINT64_C(1) << (uint32_t)bid)) != 0u)) {
                biased[bcnt++] = id;
            }
        }
    }

    const int32_t *chosen = (bcnt > 0) ? biased : list;
    const int32_t chosen_cnt = (bcnt > 0) ? bcnt : cnt;

    /* Draw #2: delegate to stock pick (exact SharedItemPool.pick) */
    if (weights) {
        return sh_item_pool_pick(item_pool, rng, chosen, chosen_cnt, weights);
    }
    return sh_item_pool_pick(item_pool, rng, chosen, chosen_cnt, NULL);
}

int32_t sh_shared_pool_roll_item(const ShSharedPool *chess_pool,
                                 const ShSharedItemPool *item_pool,
                                 ShRng *rng, int32_t max_tier,
                                 const ShItemRollOpts *opts) {
    if (!chess_pool || !rng) return -1;

    double shares[SH_MAX_TIERS + 1] = {0};
    int32_t tiers[SH_MAX_TIERS];
    int32_t tier_cnt = 0;

    if (opts && opts->tier_shares_override) {
        for (int32_t t = 1; t <= SH_MAX_TIERS; t++) {
            double s = opts->tier_shares_override[t];
            shares[t] = (isfinite(s) && s > 0.0) ? s : 0.0;
            if (shares[t] > 0.0) tiers[tier_cnt++] = t;
        }
    } else {
        sh_shared_pool_tier_shares(chess_pool, max_tier, shares);
        for (int32_t t = 1; t <= SH_MAX_TIERS; t++) {
            if (shares[t] > 0.0) tiers[tier_cnt++] = t;
        }
    }

    /* Draw #1: tier selection */
    int32_t picked_tier = 0;
    if (tier_cnt > 0) {
        double r = sh_rng_next(rng);
        for (int32_t i = 0; i < tier_cnt; i++) {
            int32_t t = tiers[i];
            r -= shares[t];
            if (r < 0.0) {
                picked_tier = t;
                break;
            }
        }
        if (picked_tier == 0) picked_tier = tiers[tier_cnt - 1];
    } else {
        int32_t mt = max_tier > 1 ? max_tier : 1;
        picked_tier = 1 + (int32_t)floor(sh_rng_next(rng) * (double)mt);
    }

    if (!item_pool) return -1;

    /* Fallback scan: picked_tier down to 1, then picked_tier+1 up to 6 */
    for (int32_t t = picked_tier; t >= 1; t--) {
        int32_t id = choose_item_in_tier(item_pool, rng, t, opts);
        if (id >= 0) return id;
    }
    for (int32_t t = picked_tier + 1; t <= SH_MAX_TIERS; t++) {
        int32_t id = choose_item_in_tier(item_pool, rng, t, opts);
        if (id >= 0) return id;
    }

    /* Suppress unused-function warning if unstocked path kept for completeness */
    (void)weighted_pick_unstocked;
    return -1;
}

/* =========================================================================
 * Section 5: Exact Static Pool Split (dealByTier / splitPoolGroup)
 * ========================================================================= */

void sh_deal_by_tier(const ShDealCard *cards, int32_t num_cards,
                     int32_t hands, ShRng *rng, int32_t *out_counts) {
    if (!out_counts || num_cards <= 0 || hands <= 0) return;
    memset(out_counts, 0, (size_t)num_cards * (size_t)hands * sizeof(int32_t));
    if (!cards || !rng) return;

    /* Collect unique tiers and sort ascending */
    int32_t unique_tiers[SH_MAX_CHESS_DEFS];
    int32_t ut_cnt = 0;
    for (int32_t i = 0; i < num_cards; i++) {
        int32_t t = cards[i].tier;
        if (!i32_in_array(unique_tiers, ut_cnt, t)) {
            if (ut_cnt < SH_MAX_CHESS_DEFS) unique_tiers[ut_cnt++] = t;
        }
    }
    sort_i32_asc(unique_tiers, ut_cnt);

    int32_t stack_deck[4096];
    int32_t order[SH_MAX_PLAYER_CAPACITY];
    int32_t *dyn_order = NULL;
    int32_t *ord_buf = order;
    if (hands > SH_MAX_PLAYER_CAPACITY) {
        dyn_order = (int32_t *)malloc((size_t)hands * sizeof(int32_t));
        if (!dyn_order) return;
        ord_buf = dyn_order;
    }

    for (int32_t ti = 0; ti < ut_cnt; ti++) {
        int32_t tier = unique_tiers[ti];
        int32_t deck_len = 0;
        for (int32_t c = 0; c < num_cards; c++) {
            if (cards[c].tier == tier && cards[c].count > 0) {
                deck_len += cards[c].count;
            }
        }
        if (deck_len <= 0) continue;

        int32_t *deck = stack_deck;
        int32_t *dyn_deck = NULL;
        if (deck_len > 4096) {
            dyn_deck = (int32_t *)malloc((size_t)deck_len * sizeof(int32_t));
            if (!dyn_deck) {
                free(dyn_order);
                return;
            }
            deck = dyn_deck;
        }

        int32_t pos = 0;
        for (int32_t c = 0; c < num_cards; c++) {
            if (cards[c].tier == tier && cards[c].count > 0) {
                for (int32_t k = 0; k < cards[c].count; k++) {
                    deck[pos++] = c;
                }
            }
        }

        /* Exact RNG sequence: shuffle deck, then shuffle hand order */
        sh_rng_shuffle_i32(rng, deck, deck_len);
        for (int32_t h = 0; h < hands; h++) ord_buf[h] = h;
        sh_rng_shuffle_i32(rng, ord_buf, hands);

        for (int32_t i = 0; i < deck_len; i++) {
            int32_t card_idx = deck[i];
            int32_t hand = ord_buf[i % hands];
            out_counts[card_idx * hands + hand]++;
        }

        free(dyn_deck);
    }

    free(dyn_order);
}

bool sh_pool_group_init(ShPoolGroup *group, int32_t group_id,
                        const int32_t *seat_player_ids, int32_t num_seats,
                        const ShSharedPool *base_chess_pool,
                        const ShSharedItemPool *base_item_pool) {
    if (!group || !seat_player_ids || num_seats < 1 || num_seats > SH_MAX_PLAYER_CAPACITY) {
        return false;
    }
    memset(group, 0, sizeof(*group));
    group->id = group_id;
    group->num_seats = num_seats;
    group->scale = sh_pool_scale(num_seats);
    for (int32_t i = 0; i < num_seats; i++) {
        group->seat_player_ids[i] = seat_player_ids[i];
    }
    if (base_chess_pool) {
        group->pool = *base_chess_pool;
        group->pool.parent = NULL;
    }
    if (base_item_pool) {
        group->group_item_pool = *base_item_pool;
    }
    return true;
}

void sh_pool_group_destroy(ShPoolGroup *group) {
    if (!group) return;
    if (group->owns_split_mem) {
        free(group->shares);
        free(group->seat_item_pools);
    }
    group->shares = NULL;
    group->seat_item_pools = NULL;
    group->is_split = false;
    group->owns_split_mem = false;
}

static int32_t find_seat_in_active(const int32_t *active_seat_ids, int32_t num_active, int32_t pid) {
    for (int32_t i = 0; i < num_active; i++) {
        if (active_seat_ids[i] == pid) return i;
    }
    return -1;
}

void sh_deal_chess_shares(ShPoolGroup *group, const int32_t *active_seat_ids,
                          int32_t num_active, ShRng *rng) {
    if (!group || !group->is_split || !group->shares || !rng) return;

    ShDealCard cards[SH_MAX_CHESS_DEFS];
    int32_t card_chess_idx[SH_MAX_CHESS_DEFS];
    int32_t num_cards = 0;

    for (int32_t i = 0; i < group->pool.num_chess; i++) {
        const ShPoolEntry *e = &group->pool.entries[i];
        if (!e->active) continue;
        int32_t n = e->left;
        for (int32_t s = 0; s < group->num_seats; s++) {
            int32_t sl = group->shares[s].entries[i].left;
            if (sl < 0) n -= sl;
        }
        cards[num_cards].id = i;
        cards[num_cards].tier = e->tier;
        cards[num_cards].count = n > 0 ? n : 0;
        card_chess_idx[num_cards] = i;
        num_cards++;
    }

    int32_t dealt[SH_MAX_CHESS_DEFS * SH_MAX_PLAYER_CAPACITY];
    if (num_active > 0 && num_cards > 0) {
        sh_deal_by_tier(cards, num_cards, num_active, rng, dealt);
    }

    for (int32_t s = 0; s < group->num_seats; s++) {
        ShPoolShare *sh = &group->shares[s];
        int32_t hand = find_seat_in_active(active_seat_ids, num_active, sh->seat_player_id);
        for (int32_t k = 0; k < num_cards; k++) {
            int32_t idx = card_chess_idx[k];
            ShPoolEntry *se = &sh->entries[idx];
            int32_t keep = se->left < 0 ? se->left : 0;
            int32_t add = (hand >= 0 && num_active > 0) ? dealt[k * num_active + hand] : 0;
            se->cap += keep - se->left + add;
            se->left = keep + add;
        }
    }
}

void sh_deal_item_shares(ShPoolGroup *group, const int32_t *active_seat_ids,
                         int32_t num_active, ShRng *rng) {
    if (!group || !group->is_split || !group->seat_item_pools || !rng) return;

    const ShSharedItemPool *whole = &group->group_item_pool;
    ShDealCard cards[SH_MAX_ITEM_DEFS];
    int32_t card_base_idx[SH_MAX_ITEM_DEFS];
    int32_t num_cards = 0;

    /* Iterate shop items in exact ascending tier order 1..6 */
    for (int32_t t = 1; t <= SH_MAX_TIERS; t++) {
        for (int32_t i = 0; i < whole->num_items; i++) {
            if (!whole->shop_eligible[i] || (int32_t)whole->tier[i] != t) continue;
            int32_t base = item_base_of(whole, i);
            if (!sh_item_pool_has_cap(whole, base)) continue;

            int32_t cap = sh_item_pool_cap(whole, base);
            int32_t n = cap;
            for (int32_t s = 0; s < group->num_seats; s++) {
                int32_t own = group->seat_item_pools[s].base_cap[base];
                if (own < 0) own = 0;
                int32_t h = group->seat_item_pools[s].held[base];
                int32_t free_own = own - h;
                if (free_own < 0) free_own = 0;
                n += free_own - own;
            }
            cards[num_cards].id = base;
            cards[num_cards].tier = t;
            cards[num_cards].count = n > 0 ? n : 0;
            card_base_idx[num_cards] = base;
            num_cards++;
        }
    }

    int32_t dealt[SH_MAX_ITEM_DEFS * SH_MAX_PLAYER_CAPACITY];
    if (num_active > 0 && num_cards > 0) {
        sh_deal_by_tier(cards, num_cards, num_active, rng, dealt);
    }

    for (int32_t s = 0; s < group->num_seats; s++) {
        ShSharedItemPool *stock = &group->seat_item_pools[s];
        int32_t hand = find_seat_in_active(active_seat_ids, num_active, group->seat_player_ids[s]);
        for (int32_t k = 0; k < num_cards; k++) {
            int32_t base = card_base_idx[k];
            int32_t own = stock->base_cap[base];
            if (own < 0) own = 0;
            int32_t h = stock->held[base];
            int32_t free_own = own - h;
            if (free_own < 0) free_own = 0;
            int32_t add = (hand >= 0 && num_active > 0) ? dealt[k * num_active + hand] : 0;
            int32_t new_cap = own - free_own + add;
            stock->base_cap[base] = clamp_i16(new_cap);

            /* Clamp debt to at most max(0, held - new_cap) */
            int32_t over = h - new_cap;
            if (over < 0) over = 0;
            if (stock->debt[base] > over) {
                stock->debt[base] = clamp_i16(over);
            }
        }
    }
}

bool sh_split_pool_group_into(ShPoolGroup *group, ShPoolShare *shares_buf,
                              ShSharedItemPool *item_pools_buf, ShRng *rng) {
    if (!group || group->num_seats < 2 || !shares_buf || !item_pools_buf) return false;

    group->shares = shares_buf;
    group->seat_item_pools = item_pools_buf;
    group->owns_split_mem = false;
    group->is_split = true;

    for (int32_t s = 0; s < group->num_seats; s++) {
        sh_pool_share_init(&group->shares[s], &group->pool, group->seat_player_ids[s]);

        ShSharedItemPool *sip = &group->seat_item_pools[s];
        *sip = group->group_item_pool;
        sip->scale = 1.0;
        sip->has_custom_caps = 1;
        for (int32_t i = 0; i < sip->num_items; i++) {
            sip->held[i] = 0;
            sip->debt[i] = 0;
            if (sip->base_cap[i] >= 0) sip->base_cap[i] = 0;
        }
    }

    if (rng) {
        /* Exact order: chess shares FIRST, then item shares */
        sh_deal_chess_shares(group, group->seat_player_ids, group->num_seats, rng);
        sh_deal_item_shares(group, group->seat_player_ids, group->num_seats, rng);
    }
    return true;
}

bool sh_split_pool_group(ShPoolGroup *group, ShRng *rng) {
    if (!group || group->num_seats < 2) return false;
    ShPoolShare *shares = (ShPoolShare *)calloc((size_t)group->num_seats, sizeof(ShPoolShare));
    ShSharedItemPool *items = (ShSharedItemPool *)calloc((size_t)group->num_seats, sizeof(ShSharedItemPool));
    if (!shares || !items) {
        free(shares);
        free(items);
        return false;
    }
    sh_pool_group_destroy(group);
    bool ok = sh_split_pool_group_into(group, shares, items, rng);
    if (ok) group->owns_split_mem = true;
    else {
        free(shares);
        free(items);
    }
    return ok;
}

ShSharedPool *sh_pool_group_pool_for(ShPoolGroup *group, int32_t seat_idx) {
    if (!group) return NULL;
    if (group->is_split && group->shares && seat_idx >= 0 && seat_idx < group->num_seats) {
        return &group->shares[seat_idx];
    }
    return &group->pool;
}

ShSharedItemPool *sh_pool_group_item_pool_for(ShPoolGroup *group, int32_t seat_idx) {
    if (!group) return NULL;
    if (group->is_split && group->seat_item_pools && seat_idx >= 0 && seat_idx < group->num_seats) {
        return &group->seat_item_pools[seat_idx];
    }
    return &group->group_item_pool;
}

/* =========================================================================
 * Section 6: Compact ShMatchPlayer & ShMatchState Economy / Prep Engine
 * ========================================================================= */

void sh_match_catalog_default(ShMatchCatalog *cat) {
    if (!cat) return;
    memset(cat, 0, sizeof(*cat));

    cat->refresh_price = 1;
    cat->xp_cost = 4;
    cat->xp_per_buy = 4;

    static const int32_t xp_tbl[SH_MAX_TIERS + 1] = { 0, 0, 4, 8, 12, 16, 20 };
    static const int32_t upg_tbl[SH_MAX_TIERS + 1] = { 0, 5, 8, 11, 12, 13, 0 };
    static const uint8_t chess_slots[SH_MAX_TIERS + 1] = { 0, 3, 4, 4, 5, 5, 5 };
    static const uint8_t item_slots[SH_MAX_TIERS + 1]  = { 0, 1, 1, 1, 1, 1, 1 };
    static const int32_t streak_tbl[6] = { 0, 0, 1, 1, 2, 3 };

    for (int32_t i = 0; i <= SH_MAX_TIERS; i++) {
        cat->xp_to_level[i] = xp_tbl[i];
        cat->upgrade_prices[i] = upg_tbl[i];
        cat->shop_chess_by_level[i] = chess_slots[i];
        cat->shop_item_by_level[i] = item_slots[i];
    }
    for (int32_t i = 0; i < 6; i++) cat->streak_bonus[i] = streak_tbl[i];

    cat->base_income = 5;
    cat->interest_step = 10;
    cat->interest_cap = 5;
    cat->default_hp = 28;
    cat->default_deploy_cap = 8;

    for (int32_t i = 0; i < SH_MAX_ITEM_DEFS; i++) {
        cat->item_prices[i] = 3;
    }
}

static void clear_unit(ShMatchUnit *u) {
    u->uid = 0;
    u->chess_idx = -1;
    for (int32_t k = 0; k < SH_MATCH_MAX_EQUIP; k++) u->items[k] = -1;
    u->r = -1;
    u->c = -1;
    u->star = 0;
    u->dir = SH_DIR_RIGHT;
    u->pool_copies = 0;
    u->kind = SH_PIECE_EMPTY;
    u->item_count = 0;
    u->active = 0;
}

static void clear_shop_slot(ShShopSlot *s) {
    s->chess_idx = -1;
    s->price = 0;
    s->kind = SH_SLOT_EMPTY;
    s->bought = 0;
    s->locked = 0;
    s->_pad = 0;
}

ShMatchErr sh_match_init(ShMatchState *m, const ShMatchCatalog *catalog,
                         uint32_t match_id, uint32_t seed,
                         int32_t num_players, const uint32_t *player_ids,
                         const uint8_t *is_bot_flags,
                         const ShSharedItemPool *init_item_pool,
                         const uint8_t *banned_chess_flags) {
    if (!m || !catalog || num_players < 1 || num_players > SH_MAX_PLAYER_CAPACITY) {
        return SH_MATCH_ERR_INVALID_ARG;
    }

    memset(m, 0, sizeof(*m));
    m->match_id = match_id;
    m->round = 1;
    m->phase = 0;
    m->next_uid = 0;
    m->num_players = num_players;
    m->catalog = catalog;
    m->pool_scale = sh_pool_scale(num_players);

    sh_rng_init(&m->rng_shop, sh_rng_derive_seed(seed, "shop", 4));
    sh_rng_init(&m->rng_pool, sh_rng_derive_seed(seed, "pool", 4));
    sh_rng_init(&m->rng_misc, sh_rng_derive_seed(seed, "misc", 4));

    int32_t base_copies[SH_MAX_CHESS_DEFS];
    uint8_t tiers[SH_MAX_CHESS_DEFS];
    for (int32_t i = 0; i < catalog->num_chess && i < SH_MAX_CHESS_DEFS; i++) {
        base_copies[i] = catalog->chess[i].pool_copies;
        tiers[i] = catalog->chess[i].tier;
    }
    if (!sh_shared_pool_init(&m->pool, catalog->num_chess, NULL, base_copies, tiers,
                             banned_chess_flags, m->pool_scale)) {
        return SH_MATCH_ERR_INVALID_ARG;
    }

    if (init_item_pool) {
        m->item_pool = *init_item_pool;
    }

    for (int32_t s = 0; s < num_players; s++) {
        ShMatchPlayer *p = &m->players[s];
        p->seat = s;
        p->player_id = player_ids ? player_ids[s] : (uint32_t)(s + 1);
        p->hp = catalog->default_hp > 0 ? catalog->default_hp : 28;
        p->gold = catalog->base_income > 0 ? catalog->base_income : 5;
        p->level = 1;
        p->xp = 0;
        p->upgrade_price = catalog->upgrade_prices[1];
        p->deploy_cap = catalog->default_deploy_cap > 0 ? catalog->default_deploy_cap : 8;
        p->is_bot = is_bot_flags ? (is_bot_flags[s] ? 1 : 0) : 0;
        p->shop_chess_slots = catalog->shop_chess_by_level[1];
        p->shop_item_slots = catalog->shop_item_by_level[1];

        for (int32_t i = 0; i < SH_MATCH_SHOP_SLOTS; i++) clear_shop_slot(&p->shop[i]);
        for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS; i++) clear_unit(&p->hand[i]);
        for (int32_t i = 0; i < SH_MATCH_BENCH_SLOTS; i++) clear_unit(&p->bench[i]);
        for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) clear_unit(&p->board[i]);
    }
    return SH_MATCH_OK;
}

static ShMatchPlayer *get_active_player(ShMatchState *m, int32_t seat_idx, ShMatchErr *err) {
    if (!m || !m->catalog) {
        if (err) *err = SH_MATCH_ERR_INVALID_ARG;
        return NULL;
    }
    if (seat_idx < 0 || seat_idx >= m->num_players) {
        if (err) *err = SH_MATCH_ERR_INVALID_SEAT;
        return NULL;
    }
    ShMatchPlayer *p = &m->players[seat_idx];
    if (p->eliminated) {
        if (err) *err = SH_MATCH_ERR_ELIMINATED;
        return NULL;
    }
    return p;
}

static int32_t find_free_unit_slot(const ShMatchUnit *arr, int32_t cap) {
    for (int32_t i = 0; i < cap; i++) {
        if (!arr[i].active) return i;
    }
    return -1;
}

static bool stow_unit(ShMatchPlayer *p, const ShMatchUnit *u) {
    int32_t hi = find_free_unit_slot(p->hand, SH_MATCH_HAND_SLOTS);
    if (hi >= 0) {
        p->hand[hi] = *u;
        p->hand[hi].r = -1;
        p->hand[hi].c = -1;
        p->hand[hi].active = 1;
        return true;
    }
    int32_t bi = find_free_unit_slot(p->bench, SH_MATCH_BENCH_SLOTS);
    if (bi >= 0) {
        p->bench[bi] = *u;
        p->bench[bi].r = -1;
        p->bench[bi].c = -1;
        p->bench[bi].active = 1;
        return true;
    }
    return false;
}

static bool stow_item_idx(ShMatchState *m, ShMatchPlayer *p, int16_t item_idx) {
    if (item_idx < 0) return false;
    ShMatchUnit it;
    clear_unit(&it);
    it.uid = ++m->next_uid;
    it.chess_idx = item_idx;
    it.star = 1;
    it.kind = SH_PIECE_ITEM;
    it.active = 1;
    return stow_unit(p, &it);
}

static bool has_hand_or_bench_room(const ShMatchPlayer *p) {
    if (find_free_unit_slot(p->hand, SH_MATCH_HAND_SLOTS) >= 0) return true;
    return find_free_unit_slot(p->bench, SH_MATCH_BENCH_SLOTS) >= 0;
}

/* Attempt automatic 3-of-a-kind star-up merge (supports cascading 1->2 and 2->3). */
static void try_auto_merge(ShMatchState *m, ShMatchPlayer *p, int16_t chess_idx, uint8_t star) {
    if (chess_idx < 0 || chess_idx >= m->catalog->num_chess) return;
    int32_t need = m->catalog->chess[chess_idx].merge_count;
    if (need < 2) need = 3;

    while (star < 3) {
        /* Collect matching units across board, hand, bench */
        ShMatchUnit *matches[8];
        int32_t match_area[8]; /* 0=board, 1=hand, 2=bench */
        int32_t mcnt = 0;

        for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS && mcnt < need; i++) {
            if (p->board[i].active && p->board[i].kind == SH_PIECE_CHESS &&
                p->board[i].chess_idx == chess_idx && p->board[i].star == star) {
                matches[mcnt] = &p->board[i];
                match_area[mcnt] = 0;
                mcnt++;
            }
        }
        for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS && mcnt < need; i++) {
            if (p->hand[i].active && p->hand[i].kind == SH_PIECE_CHESS &&
                p->hand[i].chess_idx == chess_idx && p->hand[i].star == star) {
                matches[mcnt] = &p->hand[i];
                match_area[mcnt] = 1;
                mcnt++;
            }
        }
        for (int32_t i = 0; i < SH_MATCH_BENCH_SLOTS && mcnt < need; i++) {
            if (p->bench[i].active && p->bench[i].kind == SH_PIECE_CHESS &&
                p->bench[i].chess_idx == chess_idx && p->bench[i].star == star) {
                matches[mcnt] = &p->bench[i];
                match_area[mcnt] = 2;
                mcnt++;
            }
        }

        if (mcnt < need) break;

        /* Conserve exact pool_copies across merged copies */
        int32_t total_copies = 0;
        int16_t returned_items[SH_MATCH_MAX_EQUIP * 8];
        int32_t ret_item_cnt = 0;

        bool has_board_tile = false;
        int8_t best_r = -1;
        int8_t best_c = -1;
        uint8_t best_dir = SH_DIR_RIGHT;

        for (int32_t k = 0; k < need; k++) {
            ShMatchUnit *u = matches[k];
            total_copies += u->pool_copies;
            if (match_area[k] == 0 && !has_board_tile) {
                has_board_tile = true;
                best_r = u->r;
                best_c = u->c;
                best_dir = u->dir;
            }
            for (int32_t ei = 0; ei < u->item_count && ei < SH_MATCH_MAX_EQUIP; ei++) {
                if (u->items[ei] >= 0 && ret_item_cnt < SH_MATCH_MAX_EQUIP * 8) {
                    returned_items[ret_item_cnt++] = u->items[ei];
                }
            }
            clear_unit(u);
        }

        ShMatchUnit merged;
        clear_unit(&merged);
        merged.uid = ++m->next_uid;
        merged.chess_idx = chess_idx;
        merged.star = (uint8_t)(star + 1);
        merged.dir = best_dir;
        merged.pool_copies = (uint8_t)(total_copies > 255 ? 255 : total_copies);
        merged.kind = SH_PIECE_CHESS;
        merged.active = 1;

        if (has_board_tile) {
            int32_t bslot = find_free_unit_slot(p->board, SH_MATCH_BOARD_SLOTS);
            if (bslot >= 0) {
                merged.r = best_r;
                merged.c = best_c;
                p->board[bslot] = merged;
            } else {
                stow_unit(p, &merged);
            }
        } else {
            stow_unit(p, &merged);
        }

        for (int32_t ei = 0; ei < ret_item_cnt; ei++) {
            stow_item_idx(m, p, returned_items[ei]);
        }

        star++;
    }
}

ShMatchErr sh_match_shop_refresh(ShMatchState *m, int32_t seat_idx,
                                 bool keep_frozen, bool is_free) {
    ShMatchErr err = SH_MATCH_OK;
    ShMatchPlayer *p = get_active_player(m, seat_idx, &err);
    if (!p) return err;

    if (!is_free) {
        if (p->free_refreshes > 0) {
            p->free_refreshes--;
        } else {
            int32_t cost = m->catalog->refresh_price;
            if (p->gold < cost) return SH_MATCH_ERR_NO_GOLD;
            p->gold -= cost;
        }
    }

    if (!keep_frozen) {
        p->shop_frozen = 0;
    }

    int32_t lvl = p->level;
    if (lvl < 1) lvl = 1;
    if (lvl > SH_MAX_TIERS) lvl = SH_MAX_TIERS;

    int32_t n_chess = m->catalog->shop_chess_by_level[lvl];
    int32_t n_item = m->catalog->shop_item_by_level[lvl];
    if (n_chess + n_item > SH_MATCH_SHOP_SLOTS) {
        n_item = SH_MATCH_SHOP_SLOTS - n_chess;
        if (n_item < 0) {
            n_chess = SH_MATCH_SHOP_SLOTS;
            n_item = 0;
        }
    }

    ShShopSlot old_slots[SH_MATCH_SHOP_SLOTS];
    memcpy(old_slots, p->shop, sizeof(old_slots));
    int32_t old_chess_n = p->shop_chess_slots;

    for (int32_t i = 0; i < SH_MATCH_SHOP_SLOTS; i++) clear_shop_slot(&p->shop[i]);

    ShPoolRollOpts ropts;
    memset(&ropts, 0, sizeof(ropts));
    ropts.max_tier = lvl;
    ropts.exact_tier = -1;
    ShSharedPool *sp = sh_match_pool_for(m, seat_idx);
    ShSharedItemPool *sip = sh_match_item_pool_for(m, seat_idx);

    for (int32_t i = 0; i < n_chess; i++) {
        if (keep_frozen && i < old_chess_n &&
            old_slots[i].kind == SH_SLOT_CHESS && !old_slots[i].bought && old_slots[i].locked) {
            p->shop[i] = old_slots[i];
        } else {
            int32_t cid = sh_shared_pool_roll(sp, &m->rng_shop, &ropts);
            if (cid >= 0 && cid < m->catalog->num_chess) {
                p->shop[i].chess_idx = (int16_t)cid;
                p->shop[i].price = (int16_t)m->catalog->chess[cid].price;
                p->shop[i].kind = SH_SLOT_CHESS;
                p->shop[i].bought = 0;
                p->shop[i].locked = p->shop_frozen;
            }
        }
    }

    for (int32_t i = 0; i < n_item; i++) {
        int32_t dst = n_chess + i;
        int32_t old_idx = old_chess_n + i;
        if (keep_frozen && old_idx < SH_MATCH_SHOP_SLOTS &&
            old_slots[old_idx].kind == SH_SLOT_ITEM && !old_slots[old_idx].bought && old_slots[old_idx].locked) {
            p->shop[dst] = old_slots[old_idx];
        } else if (sip->num_items > 0) {
            int32_t iid = sh_shared_pool_roll_item(sp, sip, &m->rng_shop, lvl, NULL);
            if (iid >= 0 && iid < sip->num_items) {
                p->shop[dst].chess_idx = (int16_t)iid;
                p->shop[dst].price = (int16_t)m->catalog->item_prices[iid];
                p->shop[dst].kind = SH_SLOT_ITEM;
                p->shop[dst].bought = 0;
                p->shop[dst].locked = p->shop_frozen;
            }
        }
    }

    p->shop_chess_slots = (uint8_t)n_chess;
    p->shop_item_slots = (uint8_t)n_item;
    p->refresh_seq++;
    return SH_MATCH_OK;
}

ShMatchErr sh_match_shop_buy(ShMatchState *m, int32_t seat_idx, int32_t slot_idx) {
    ShMatchErr err = SH_MATCH_OK;
    ShMatchPlayer *p = get_active_player(m, seat_idx, &err);
    if (!p) return err;

    if (slot_idx < 0 || slot_idx >= SH_MATCH_SHOP_SLOTS) return SH_MATCH_ERR_BAD_SLOT;
    ShShopSlot *slot = &p->shop[slot_idx];
    if (slot->kind == SH_SLOT_EMPTY || slot->chess_idx < 0) return SH_MATCH_ERR_BAD_SLOT;
    if (slot->bought) return SH_MATCH_ERR_SOLD_OUT;
    if (p->gold < slot->price) return SH_MATCH_ERR_NO_GOLD;
    if (!has_hand_or_bench_room(p)) return SH_MATCH_ERR_HAND_FULL;

    ShSharedPool *sp = sh_match_pool_for(m, seat_idx);
    ShSharedItemPool *sip = sh_match_item_pool_for(m, seat_idx);

    if (slot->kind == SH_SLOT_CHESS) {
        int32_t cid = slot->chess_idx;
        if (cid < 0 || cid >= m->catalog->num_chess) return SH_MATCH_ERR_BAD_TARGET;

        p->gold -= slot->price;
        slot->bought = 1;

        /* Already-displayed shop cards may overdraw stock (exact pool.js invariant) */
        int32_t taken = sh_shared_pool_take(sp, cid, 1, true);

        ShMatchUnit u;
        clear_unit(&u);
        u.uid = ++m->next_uid;
        u.chess_idx = (int16_t)cid;
        u.star = 1;
        u.dir = SH_DIR_RIGHT;
        u.pool_copies = (uint8_t)taken;
        u.kind = SH_PIECE_CHESS;
        u.active = 1;

        stow_unit(p, &u);
        try_auto_merge(m, p, (int16_t)cid, 1);
        sh_match_recalc_bonds(m, seat_idx);
        return SH_MATCH_OK;
    }

    if (slot->kind == SH_SLOT_ITEM) {
        int32_t iid = slot->chess_idx;
        if (iid < 0 || iid >= sip->num_items) return SH_MATCH_ERR_BAD_TARGET;

        p->gold -= slot->price;
        slot->bought = 1;

        if (!sh_item_pool_can_gain(sip, iid)) {
            int32_t need = sh_item_pool_need(sip, iid);
            int32_t avail = sh_item_pool_left(sip, iid);
            int32_t owe = need - (avail < need ? avail : need);
            if (owe > 0) sh_item_pool_owe(sip, iid, owe);
        }
        sh_item_pool_on_add(sip, iid);
        stow_item_idx(m, p, (int16_t)iid);
        return SH_MATCH_OK;
    }

    return SH_MATCH_ERR_BAD_SLOT;
}

SH_API ShSharedPool *sh_match_pool_for(ShMatchState *m, int32_t seat_idx) {
    if (!m) return NULL;
    if (m->static_pool_split && seat_idx >= 0 && seat_idx < m->num_players) {
        ShSharedPool *sp = sh_pool_group_pool_for(&m->pool_group, seat_idx);
        if (sp) return sp;
    }
    return &m->pool;
}

SH_API ShSharedItemPool *sh_match_item_pool_for(ShMatchState *m, int32_t seat_idx) {
    if (!m) return NULL;
    if (m->static_pool_split && seat_idx >= 0 && seat_idx < m->num_players) {
        ShSharedItemPool *sip = sh_pool_group_item_pool_for(&m->pool_group, seat_idx);
        if (sip) return sip;
    }
    return &m->item_pool;
}

SH_API bool sh_match_enable_static_pool_split(ShMatchState *m) {
    if (!m || m->num_players < 2) return false;
    if (m->static_pool_split) return true;
    int32_t spids[SH_MAX_PLAYER_CAPACITY];
    for (int32_t i = 0; i < m->num_players; i++) spids[i] = (int32_t)m->players[i].player_id;
    if (!sh_pool_group_init(&m->pool_group, 0, spids, m->num_players, &m->pool, &m->item_pool)) {
        return false;
    }
    if (!sh_split_pool_group(&m->pool_group, &m->rng_pool)) {
        sh_pool_group_destroy(&m->pool_group);
        return false;
    }
    m->static_pool_split = true;
    /* Re-roll each player's initial shop from their own dealt pool share */
    for (int32_t s = 0; s < m->num_players; s++) {
        (void)sh_match_shop_refresh(m, s, false, true);
    }
    return true;
}

SH_API void sh_match_deinit(ShMatchState *m) {
    if (!m) return;
    if (m->static_pool_split) {
        sh_pool_group_destroy(&m->pool_group);
        m->static_pool_split = false;
    }
}

static ShMatchUnit *find_unit_by_uid(ShMatchPlayer *p, uint32_t uid, int32_t *out_area) {
    for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
        if (p->board[i].active && p->board[i].uid == uid) {
            if (out_area) *out_area = 0;
            return &p->board[i];
        }
    }
    for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS; i++) {
        if (p->hand[i].active && p->hand[i].uid == uid) {
            if (out_area) *out_area = 1;
            return &p->hand[i];
        }
    }
    for (int32_t i = 0; i < SH_MATCH_BENCH_SLOTS; i++) {
        if (p->bench[i].active && p->bench[i].uid == uid) {
            if (out_area) *out_area = 2;
            return &p->bench[i];
        }
    }
    return NULL;
}

ShMatchErr sh_match_sell(ShMatchState *m, int32_t seat_idx, uint32_t uid) {
    ShMatchErr err = SH_MATCH_OK;
    ShMatchPlayer *p = get_active_player(m, seat_idx, &err);
    if (!p) return err;

    ShMatchUnit *u = find_unit_by_uid(p, uid, NULL);
    if (!u || u->kind != SH_PIECE_CHESS) return SH_MATCH_ERR_BAD_TARGET;

    int32_t cid = u->chess_idx;
    int32_t copies = u->pool_copies;
    uint8_t star = u->star;

    int16_t eq_items[SH_MATCH_MAX_EQUIP];
    int32_t eq_cnt = u->item_count;
    if (eq_cnt > SH_MATCH_MAX_EQUIP) eq_cnt = SH_MATCH_MAX_EQUIP;
    for (int32_t i = 0; i < eq_cnt; i++) eq_items[i] = u->items[i];

    clear_unit(u);

    for (int32_t i = 0; i < eq_cnt; i++) {
        if (eq_items[i] >= 0) stow_item_idx(m, p, eq_items[i]);
    }

    ShSharedPool *sp = sh_match_pool_for(m, seat_idx);
    if (copies > 0 && cid >= 0 && cid < sp->num_chess) {
        sh_shared_pool_give(sp, cid, copies);
    }

    int32_t refund = 1;
    if (cid >= 0 && cid < m->catalog->num_chess) {
        const ShChessDef *def = &m->catalog->chess[cid];
        refund = (star >= 2) ? (def->elite_sell > 0 ? def->elite_sell : 2)
                             : (def->sell_price > 0 ? def->sell_price : 1);
    }
    p->gold += refund;

    sh_match_recalc_bonds(m, seat_idx);
    return SH_MATCH_OK;
}

ShMatchErr sh_match_buy_xp(ShMatchState *m, int32_t seat_idx) {
    ShMatchErr err = SH_MATCH_OK;
    ShMatchPlayer *p = get_active_player(m, seat_idx, &err);
    if (!p) return err;

    if (p->level >= SH_MAX_TIERS) return SH_MATCH_ERR_MAX_LEVEL;

    const ShMatchCatalog *cat = m->catalog;
    if (cat->xp_per_buy > 0 && cat->xp_to_level[p->level + 1] > 0) {
        int32_t cost = cat->xp_cost;
        if (p->gold < cost) return SH_MATCH_ERR_NO_GOLD;
        p->gold -= cost;
        p->xp += cat->xp_per_buy;
        while (p->level < SH_MAX_TIERS && cat->xp_to_level[p->level + 1] > 0 &&
               p->xp >= cat->xp_to_level[p->level + 1]) {
            p->xp -= cat->xp_to_level[p->level + 1];
            p->level++;
            p->upgrade_price = cat->upgrade_prices[p->level];
        }
    } else {
        int32_t cost = p->upgrade_price > 0 ? p->upgrade_price : 0;
        if (p->gold < cost) return SH_MATCH_ERR_NO_GOLD;
        p->gold -= cost;
        p->level++;
        p->upgrade_price = cat->upgrade_prices[p->level];
    }

    /* Open newly unlocked shop slots as empty (keep existing slots intact) */
    uint8_t new_chess = cat->shop_chess_by_level[p->level];
    uint8_t new_item = cat->shop_item_by_level[p->level];
    if (new_chess > p->shop_chess_slots || new_item > p->shop_item_slots) {
        if (new_chess + new_item <= SH_MATCH_SHOP_SLOTS) {
            ShShopSlot old_items[SH_MATCH_SHOP_SLOTS];
            int32_t old_icnt = p->shop_item_slots;
            int32_t copied = 0;
            for (int32_t i = 0; i < old_icnt && (p->shop_chess_slots + i) < SH_MATCH_SHOP_SLOTS; i++) {
                old_items[copied++] = p->shop[p->shop_chess_slots + i];
                clear_shop_slot(&p->shop[p->shop_chess_slots + i]);
            }
            for (int32_t i = 0; i < copied && (new_chess + i) < SH_MATCH_SHOP_SLOTS; i++) {
                p->shop[new_chess + i] = old_items[i];
            }
            p->shop_chess_slots = new_chess;
            p->shop_item_slots = new_item;
        }
    }
    return SH_MATCH_OK;
}

static bool tile_in_board(int32_t r, int32_t c) {
    return r >= SH_BOARD_R0 && r <= SH_BOARD_R1 && c >= SH_BOARD_C0 && c <= SH_BOARD_C1;
}

static ShMatchUnit *find_board_at(ShMatchPlayer *p, int32_t r, int32_t c) {
    for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
        if (p->board[i].active && p->board[i].r == r && p->board[i].c == c) {
            return &p->board[i];
        }
    }
    return NULL;
}

static int32_t count_board_units(const ShMatchPlayer *p) {
    int32_t n = 0;
    for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
        if (p->board[i].active) n++;
    }
    return n;
}

ShMatchErr sh_match_place_unit(ShMatchState *m, int32_t seat_idx, uint32_t uid,
                               int32_t r, int32_t c, uint8_t dir) {
    ShMatchErr err = SH_MATCH_OK;
    ShMatchPlayer *p = get_active_player(m, seat_idx, &err);
    if (!p) return err;
    if (!tile_in_board(r, c)) return SH_MATCH_ERR_ILLEGAL_TILE;
    if (dir > SH_DIR_LEFT) dir = SH_DIR_RIGHT;

    int32_t area = -1;
    ShMatchUnit *src = find_unit_by_uid(p, uid, &area);
    if (!src || src->kind != SH_PIECE_CHESS || area == 0) return SH_MATCH_ERR_BAD_TARGET;

    ShMatchUnit *occ = find_board_at(p, r, c);
    if (occ) {
        /* Board <-> hand/bench swap (deploy count unchanged) */
        ShMatchUnit tmp = *occ;
        *occ = *src;
        occ->r = (int8_t)r;
        occ->c = (int8_t)c;
        occ->dir = dir;
        *src = tmp;
        src->r = -1;
        src->c = -1;
    } else {
        if (count_board_units(p) >= p->deploy_cap) return SH_MATCH_ERR_DEPLOY_CAP;
        int32_t bslot = find_free_unit_slot(p->board, SH_MATCH_BOARD_SLOTS);
        if (bslot < 0) return SH_MATCH_ERR_DEPLOY_CAP;
        p->board[bslot] = *src;
        p->board[bslot].r = (int8_t)r;
        p->board[bslot].c = (int8_t)c;
        p->board[bslot].dir = dir;
        clear_unit(src);
    }

    sh_match_recalc_bonds(m, seat_idx);
    return SH_MATCH_OK;
}

ShMatchErr sh_match_move_unit(ShMatchState *m, int32_t seat_idx, uint32_t uid,
                              int32_t dst_r, int32_t dst_c, uint8_t dir) {
    ShMatchErr err = SH_MATCH_OK;
    ShMatchPlayer *p = get_active_player(m, seat_idx, &err);
    if (!p) return err;
    if (dir > SH_DIR_LEFT) dir = SH_DIR_RIGHT;

    int32_t area = -1;
    ShMatchUnit *u = find_unit_by_uid(p, uid, &area);
    if (!u || area != 0) return SH_MATCH_ERR_BAD_TARGET;

    /* Negative destination withdraws unit back to hand/bench */
    if (dst_r < 0 || dst_c < 0) {
        if (!has_hand_or_bench_room(p)) return SH_MATCH_ERR_HAND_FULL;
        ShMatchUnit copy = *u;
        clear_unit(u);
        stow_unit(p, &copy);
        sh_match_recalc_bonds(m, seat_idx);
        return SH_MATCH_OK;
    }

    if (!tile_in_board(dst_r, dst_c)) return SH_MATCH_ERR_ILLEGAL_TILE;

    /* Re-orient in place */
    if (u->r == dst_r && u->c == dst_c) {
        u->dir = dir;
        return SH_MATCH_OK;
    }

    ShMatchUnit *occ = find_board_at(p, dst_r, dst_c);
    if (occ) {
        /* Swap board tiles (occupant keeps its dir) */
        int8_t old_r = u->r;
        int8_t old_c = u->c;
        u->r = (int8_t)dst_r;
        u->c = (int8_t)dst_c;
        u->dir = dir;
        occ->r = old_r;
        occ->c = old_c;
    } else {
        u->r = (int8_t)dst_r;
        u->c = (int8_t)dst_c;
        u->dir = dir;
    }

    sh_match_recalc_bonds(m, seat_idx);
    return SH_MATCH_OK;
}

int32_t sh_match_calc_interest(const ShMatchState *m, int32_t seat_idx) {
    if (!m || !m->catalog || seat_idx < 0 || seat_idx >= m->num_players) return 0;
    const ShMatchPlayer *p = &m->players[seat_idx];
    if (p->gold <= 0 || m->catalog->interest_step <= 0) return 0;
    int32_t interest = p->gold / m->catalog->interest_step;
    if (interest > m->catalog->interest_cap) interest = m->catalog->interest_cap;
    return interest;
}

int32_t sh_match_calc_round_income(const ShMatchState *m, int32_t seat_idx) {
    if (!m || !m->catalog || seat_idx < 0 || seat_idx >= m->num_players) return 0;
    const ShMatchPlayer *p = &m->players[seat_idx];
    int32_t streak = p->win_streak > p->lose_streak ? p->win_streak : p->lose_streak;
    if (streak < 0) streak = 0;
    if (streak > 5) streak = 5;
    return m->catalog->base_income + sh_match_calc_interest(m, seat_idx) + m->catalog->streak_bonus[streak];
}

void sh_match_recalc_bonds(ShMatchState *m, int32_t seat_idx) {
    if (!m || !m->catalog || seat_idx < 0 || seat_idx >= m->num_players) return;
    ShMatchPlayer *p = &m->players[seat_idx];
    const ShMatchCatalog *cat = m->catalog;

    memset(p->bond_counts, 0, sizeof(p->bond_counts));
    p->bond_active_mask = 0u;

    /* Per-bond bitset over chess_idx (256 bits = 4 x uint64_t) */
    uint64_t seen_board[SH_MATCH_MAX_BONDS][4];
    uint64_t seen_deck[SH_MATCH_MAX_BONDS][4];
    memset(seen_board, 0, sizeof(seen_board));
    memset(seen_deck, 0, sizeof(seen_deck));

    int32_t elite_on_board[SH_MATCH_MAX_BONDS] = {0};

    /* Scan board units */
    for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
        const ShMatchUnit *u = &p->board[i];
        if (!u->active || u->kind != SH_PIECE_CHESS) continue;
        int32_t cid = u->chess_idx;
        if (cid < 0 || cid >= cat->num_chess) continue;
        const ShChessDef *def = &cat->chess[cid];

        uint64_t cbit = UINT64_C(1) << (uint32_t)(cid & 63);
        int32_t cword = cid >> 6;

        uint32_t unit_bond_mask = 0u;
        for (int32_t k = 0; k < def->bond_count && k < 4; k++) {
            uint8_t b = def->bonds[k];
            if (b < SH_MATCH_MAX_BONDS) unit_bond_mask |= (UINT32_C(1) << b);
        }
        /* Equipped items granting bonds */
        for (int32_t ei = 0; ei < u->item_count && ei < SH_MATCH_MAX_EQUIP; ei++) {
            int16_t iid = u->items[ei];
            if (iid >= 0 && iid < m->item_pool.num_items) {
                int16_t gb = m->item_pool.give_bond_id[iid];
                if (gb >= 0 && gb < SH_MATCH_MAX_BONDS) unit_bond_mask |= (UINT32_C(1) << (uint32_t)gb);
            }
        }

        uint32_t bm = unit_bond_mask;
        while (bm) {
            int32_t b = __builtin_ctz(bm);
            bm &= bm - 1u;
            seen_board[b][cword] |= cbit;
            seen_deck[b][cword] |= cbit;
            if (u->star >= 2) elite_on_board[b]++;
        }
    }

    /* Scan hand units (for BOARD_AND_DECK bonds) */
    for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS; i++) {
        const ShMatchUnit *u = &p->hand[i];
        if (!u->active || u->kind != SH_PIECE_CHESS) continue;
        int32_t cid = u->chess_idx;
        if (cid < 0 || cid >= cat->num_chess) continue;
        const ShChessDef *def = &cat->chess[cid];

        uint64_t cbit = UINT64_C(1) << (uint32_t)(cid & 63);
        int32_t cword = cid >> 6;
        for (int32_t k = 0; k < def->bond_count && k < 4; k++) {
            uint8_t b = def->bonds[k];
            if (b < SH_MATCH_MAX_BONDS) seen_deck[b][cword] |= cbit;
        }
    }

    int32_t nb = cat->num_bonds;
    if (nb > SH_MATCH_MAX_BONDS) nb = SH_MATCH_MAX_BONDS;
    for (int32_t b = 0; b < nb; b++) {
        if (m->disabled_bond_mask & (UINT32_C(1) << (uint32_t)b)) {
            p->bond_counts[b] = 0;
            continue;
        }
        const ShBondDef *bd = &cat->bonds[b];
        int32_t cnt = 0;
        if (bd->count_mode == SH_BOND_MODE_BOARD_ALL_ELITE) {
            cnt = elite_on_board[b];
        } else if (bd->count_mode == SH_BOND_MODE_BOARD_AND_DECK) {
            for (int32_t w = 0; w < 4; w++) cnt += __builtin_popcountll(seen_deck[b][w]);
        } else {
            for (int32_t w = 0; w < 4; w++) cnt += __builtin_popcountll(seen_board[b][w]);
        }
        p->bond_counts[b] = (uint8_t)(cnt > 255 ? 255 : cnt);
        if (bd->threshold_cnt > 0 && cnt >= bd->thresholds[0]) {
            p->bond_active_mask |= (UINT32_C(1) << (uint32_t)b);
        }
    }
}

int32_t sh_match_total_held_copies(const ShMatchState *m, int32_t chess_idx) {
    if (!m || chess_idx < 0 || chess_idx >= SH_MAX_CHESS_DEFS) return 0;
    int32_t sum = 0;
    for (int32_t s = 0; s < m->num_players; s++) {
        const ShMatchPlayer *p = &m->players[s];
        for (int32_t i = 0; i < SH_MATCH_BOARD_SLOTS; i++) {
            if (p->board[i].active && p->board[i].kind == SH_PIECE_CHESS &&
                p->board[i].chess_idx == chess_idx) {
                sum += p->board[i].pool_copies;
            }
        }
        for (int32_t i = 0; i < SH_MATCH_HAND_SLOTS; i++) {
            if (p->hand[i].active && p->hand[i].kind == SH_PIECE_CHESS &&
                p->hand[i].chess_idx == chess_idx) {
                sum += p->hand[i].pool_copies;
            }
        }
        for (int32_t i = 0; i < SH_MATCH_BENCH_SLOTS; i++) {
            if (p->bench[i].active && p->bench[i].kind == SH_PIECE_CHESS &&
                p->bench[i].chess_idx == chess_idx) {
                sum += p->bench[i].pool_copies;
            }
        }
    }
    return sum;
}

/* =========================================================================
 * Flat Binary Checkpoint Serializer / Deserializer + IEEE-802.3 CRC-32
 * ========================================================================= */

uint32_t sh_match_crc32(const uint8_t *data, size_t len) {
    static const uint32_t lut[16] = {
        0x00000000u, 0x1db71064u, 0x3b6e20c8u, 0x26d930acu,
        0x76dc4190u, 0x6b6b51f4u, 0x4db26158u, 0x5005713cu,
        0xedb88320u, 0xf00f9344u, 0xd6d6a3e8u, 0xcb61b38cu,
        0x9b64c2b0u, 0x86d3d2d4u, 0xa00ae278u, 0xbdbdf21cu
    };
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint32_t)data[i];
        crc = (crc >> 4) ^ lut[crc & 0x0fu];
        crc = (crc >> 4) ^ lut[crc & 0x0fu];
    }
    return ~crc;
}

typedef struct ShCheckpointHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t payload_bytes;
    uint32_t crc32;
    uint32_t num_players;
    uint32_t num_chess;
    uint32_t num_items;
    uint32_t flags;
} ShCheckpointHeader; /* 32 bytes */

typedef struct ShCheckpointMeta {
    uint32_t match_id;
    int32_t  round;
    uint32_t phase;
    uint32_t next_uid;
    uint32_t disabled_bond_mask;
    uint32_t rng_shop_state;
    uint32_t rng_pool_state;
    uint32_t rng_misc_state;
    double   pool_scale;
    double   chess_pool_scale;
    double   item_pool_scale;
    int32_t  seat_player_id;
    uint8_t  item_has_custom_caps;
    uint8_t  _pad[3];
} ShCheckpointMeta;

typedef struct ShItemPacked {
    int16_t base_cap;
    int16_t held;
    int16_t debt;
    int16_t base_item_idx;
    int16_t give_bond_id;
    uint8_t is_golden;
    uint8_t tier;
    uint8_t shop_eligible;
    uint8_t _pad;
} ShItemPacked; /* 14 bytes */

size_t sh_match_checkpoint_size(const ShMatchState *m) {
    if (!m) return 0;
    size_t nc = (m->pool.num_chess >= 0 && m->pool.num_chess <= SH_MAX_CHESS_DEFS)
                    ? (size_t)m->pool.num_chess : 0u;
    size_t ni = (m->item_pool.num_items >= 0 && m->item_pool.num_items <= SH_MAX_ITEM_DEFS)
                    ? (size_t)m->item_pool.num_items : 0u;
    size_t np = (m->num_players >= 0 && m->num_players <= SH_MAX_PLAYER_CAPACITY)
                    ? (size_t)m->num_players : 0u;

    return sizeof(ShCheckpointHeader)
         + sizeof(ShCheckpointMeta)
         + nc * sizeof(ShPoolEntry)
         + ni * sizeof(ShItemPacked)
         + np * sizeof(ShMatchPlayer);
}

ShMatchErr sh_match_checkpoint_save(const ShMatchState *m, uint8_t *buf,
                                    size_t buf_cap, size_t *out_len) {
    if (!m || !buf) return SH_MATCH_ERR_INVALID_ARG;
    size_t total = sh_match_checkpoint_size(m);
    if (out_len) *out_len = total;
    if (buf_cap < total) return SH_MATCH_ERR_BUF_TOO_SMALL;

    size_t nc = (size_t)m->pool.num_chess;
    size_t ni = (size_t)m->item_pool.num_items;
    size_t np = (size_t)m->num_players;

    uint8_t *payload = buf + sizeof(ShCheckpointHeader);
    uint8_t *p = payload;

    ShCheckpointMeta meta;
    memset(&meta, 0, sizeof(meta));
    meta.match_id = m->match_id;
    meta.round = m->round;
    meta.phase = m->phase;
    meta.next_uid = m->next_uid;
    meta.disabled_bond_mask = m->disabled_bond_mask;
    meta.rng_shop_state = m->rng_shop.state;
    meta.rng_pool_state = m->rng_pool.state;
    meta.rng_misc_state = m->rng_misc.state;
    meta.pool_scale = m->pool_scale;
    meta.chess_pool_scale = m->pool.scale;
    meta.item_pool_scale = m->item_pool.scale;
    meta.seat_player_id = m->pool.seat_player_id;
    meta.item_has_custom_caps = m->item_pool.has_custom_caps;

    memcpy(p, &meta, sizeof(meta));
    p += sizeof(meta);

    if (nc > 0) {
        memcpy(p, m->pool.entries, nc * sizeof(ShPoolEntry));
        p += nc * sizeof(ShPoolEntry);
    }

    for (size_t i = 0; i < ni; i++) {
        ShItemPacked ip;
        memset(&ip, 0, sizeof(ip));
        ip.base_cap = m->item_pool.base_cap[i];
        ip.held = m->item_pool.held[i];
        ip.debt = m->item_pool.debt[i];
        ip.base_item_idx = m->item_pool.base_item_idx[i];
        ip.give_bond_id = m->item_pool.give_bond_id[i];
        ip.is_golden = m->item_pool.is_golden[i];
        ip.tier = m->item_pool.tier[i];
        ip.shop_eligible = m->item_pool.shop_eligible[i];
        memcpy(p, &ip, sizeof(ip));
        p += sizeof(ip);
    }

    if (np > 0) {
        memcpy(p, m->players, np * sizeof(ShMatchPlayer));
        p += np * sizeof(ShMatchPlayer);
    }

    size_t payload_bytes = (size_t)(p - payload);
    ShCheckpointHeader hdr;
    hdr.magic = SH_MATCH_CHECKPOINT_MAGIC;
    hdr.version = SH_MATCH_CHECKPOINT_VERSION;
    hdr.payload_bytes = (uint32_t)payload_bytes;
    hdr.crc32 = sh_match_crc32(payload, payload_bytes);
    hdr.num_players = (uint32_t)np;
    hdr.num_chess = (uint32_t)nc;
    hdr.num_items = (uint32_t)ni;
    hdr.flags = 0u;

    memcpy(buf, &hdr, sizeof(hdr));
    return SH_MATCH_OK;
}

ShMatchErr sh_match_checkpoint_load(ShMatchState *m, const ShMatchCatalog *catalog,
                                    const uint8_t *buf, size_t buf_len) {
    if (!m || !buf) return SH_MATCH_ERR_INVALID_ARG;
    if (buf_len < sizeof(ShCheckpointHeader)) return SH_MATCH_ERR_CORRUPT;

    ShCheckpointHeader hdr;
    memcpy(&hdr, buf, sizeof(hdr));

    if (hdr.magic != SH_MATCH_CHECKPOINT_MAGIC || hdr.version != SH_MATCH_CHECKPOINT_VERSION) {
        return SH_MATCH_ERR_CORRUPT;
    }
    if (hdr.num_players > SH_MAX_PLAYER_CAPACITY ||
        hdr.num_chess > SH_MAX_CHESS_DEFS ||
        hdr.num_items > SH_MAX_ITEM_DEFS) {
        return SH_MATCH_ERR_CORRUPT;
    }

    size_t expected_payload = sizeof(ShCheckpointMeta)
                            + (size_t)hdr.num_chess * sizeof(ShPoolEntry)
                            + (size_t)hdr.num_items * sizeof(ShItemPacked)
                            + (size_t)hdr.num_players * sizeof(ShMatchPlayer);
    if ((size_t)hdr.payload_bytes != expected_payload ||
        buf_len < sizeof(ShCheckpointHeader) + expected_payload) {
        return SH_MATCH_ERR_CORRUPT;
    }

    const uint8_t *payload = buf + sizeof(ShCheckpointHeader);
    uint32_t actual_crc = sh_match_crc32(payload, expected_payload);
    if (actual_crc != hdr.crc32) {
        return SH_MATCH_ERR_CORRUPT;
    }

    memset(m, 0, sizeof(*m));
    m->catalog = catalog;
    m->num_players = (int32_t)hdr.num_players;

    const uint8_t *p = payload;
    ShCheckpointMeta meta;
    memcpy(&meta, p, sizeof(meta));
    p += sizeof(meta);

    m->match_id = meta.match_id;
    m->round = meta.round;
    m->phase = meta.phase;
    m->next_uid = meta.next_uid;
    m->disabled_bond_mask = meta.disabled_bond_mask;
    sh_rng_from_state(&m->rng_shop, meta.rng_shop_state);
    sh_rng_from_state(&m->rng_pool, meta.rng_pool_state);
    sh_rng_from_state(&m->rng_misc, meta.rng_misc_state);
    m->pool_scale = meta.pool_scale;

    m->pool.parent = NULL;
    m->pool.scale = meta.chess_pool_scale;
    m->pool.num_chess = (int32_t)hdr.num_chess;
    m->pool.seat_player_id = meta.seat_player_id;
    if (hdr.num_chess > 0) {
        memcpy(m->pool.entries, p, (size_t)hdr.num_chess * sizeof(ShPoolEntry));
        p += (size_t)hdr.num_chess * sizeof(ShPoolEntry);
    }

    m->item_pool.scale = meta.item_pool_scale;
    m->item_pool.num_items = (int32_t)hdr.num_items;
    m->item_pool.has_custom_caps = meta.item_has_custom_caps;
    for (uint32_t i = 0; i < hdr.num_items; i++) {
        ShItemPacked ip;
        memcpy(&ip, p, sizeof(ip));
        p += sizeof(ip);
        m->item_pool.base_cap[i] = ip.base_cap;
        m->item_pool.held[i] = ip.held;
        m->item_pool.debt[i] = ip.debt;
        m->item_pool.base_item_idx[i] = ip.base_item_idx;
        m->item_pool.give_bond_id[i] = ip.give_bond_id;
        m->item_pool.is_golden[i] = ip.is_golden;
        m->item_pool.tier[i] = ip.tier;
        m->item_pool.shop_eligible[i] = ip.shop_eligible;
    }

    if (hdr.num_players > 0) {
        memcpy(m->players, p, (size_t)hdr.num_players * sizeof(ShMatchPlayer));
    }
    return SH_MATCH_OK;
}
