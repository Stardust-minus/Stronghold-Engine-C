/* src/core/content_enemies_full.c — Complete Pure-C23 Enemy, Bounty Leader, Boss,
 * Regulation Enemy/Boss & Salt Cannon Runtime.
 * Zero per-tick heap allocation; deterministic IEEE-754 arithmetic; exact hook priorities. */

#include "stronghold/sh_enemies_full.h"
#include "stronghold/sh_mechanics.h"
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

extern void sh_battle_kill_unit(ShBattle *b, int32_t unit_slot, int32_t killer_slot);

/* =========================================================================
 * Internal Constants & Helpers
 * ========================================================================= */

#define SH_EF_HT_SIZE 1024
#define SH_EF_MAX_PENDING_META 64

typedef struct ShPendingSpawnMeta {
    bool active;
    int32_t spawn_idx;
    char enemy_key[64];
    int32_t link_slot;
    int32_t link_id;
    int32_t i0;
    int32_t i1;
    double f0;
    double f1;
    uint64_t extra_flags;
    double move_mul_buff;
    double hp_ratio_copy;
    uint8_t initial_form;
} ShPendingSpawnMeta;

/* Per-context extension for pending spawn metadata (stored in a tiny static-free table
 * embedded via helper or right inside our internal wrapper; to keep ShEnemyFullCtx ABI
 * clean and zero-malloc, we store pending meta in a small fixed ring inside a companion
 * static-indexed helper or directly by reusing delayed[] with SH_EDELAY_NONE? Better:
 * store spawn_idx -> meta inside ctx->delayed[] with kind = SH_EDELAY_NONE? No, let's
 * keep pending meta clean in a tiny fixed array inside a static helper? Wait — multi-battle
 * concurrency! Never use mutable globals for per-battle state!
 * We can store pending spawn metadata right in ctx->delayed[] with a dedicated internal
 * kind (SH_EDELAY_INTERNAL_META = 250) so it is 100% per-battle, thread-safe, zero-malloc! */
#define SH_EDELAY_INTERNAL_META 250u

static inline bool valid_slot(const ShBattle *b, int32_t slot) {
    return b != NULL && slot >= 0 && slot < b->unit_count;
}

static inline bool unit_alive_at(const ShBattle *b, int32_t slot, int32_t uid) {
    if (!valid_slot(b, slot)) return false;
    const ShUnit *u = &b->units[slot];
    return u->alive && (uid <= 0 || u->id == uid);
}

static inline double dist2_pts(double ax, double ay, double bx, double by) {
    double dx = ax - bx;
    double dy = ay - by;
    return dx * dx + dy * dy;
}

static inline double dist_pts(double ax, double ay, double bx, double by) {
    return sh_hypot(ax - bx, ay - by);
}

static inline double clamp01(double v) {
    return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v);
}

static inline double seg_dist(double px, double py, double ax, double ay, double bx, double by) {
    double dx = bx - ax;
    double dy = by - ay;
    double len2 = dx * dx + dy * dy;
    double t = (len2 > 0.0) ? clamp01(((px - ax) * dx + (py - ay) * dy) / len2) : 0.0;
    return sh_hypot(px - (ax + t * dx), py - (ay + t * dy));
}

static inline int32_t iround_coord(double v) {
    return (int32_t)floor(v + 0.5);
}

static inline double unit_hp_ratio(const ShBattle *b, ShUnit *u) {
    if (!b || !u) return 0.0;
    double m = (u->is_boss && b->cfg.has_shared_boss && b->shared_boss_max_hp > 0.0)
                   ? b->shared_boss_max_hp
                   : sh_unit_stats_fast(b, u)->max_hp;
    if (!(m > 0.0)) return 0.0;
    double hp = (u->is_boss && b->cfg.has_shared_boss) ? b->shared_boss_hp : u->hp;
    return hp / m;
}

static inline double unit_max_hp_eff(const ShBattle *b, ShUnit *u) {
    if (!b || !u) return 1.0;
    if (u->is_boss && b->cfg.has_shared_boss && b->shared_boss_max_hp > 0.0) {
        return b->shared_boss_max_hp;
    }
    return sh_unit_stats_fast(b, u)->max_hp;
}

static void remove_buff_by_key(ShBattle *b, ShUnit *u, uint32_t key_hash) {
    if (!b || !u) return;
    int32_t idx = sh_unit_find_buff(b, u, key_hash);
    while (idx >= 0) {
        sh_unit_remove_buff_idx(b, u, idx);
        idx = sh_unit_find_buff(b, u, key_hash);
    }
}

static void add_simple_buff(ShBattle *b, ShUnit *u, uint32_t key_hash, double duration,
                            bool persist, bool visible, uint64_t flags,
                            uint32_t add_mask, const double *add_vals,
                            uint32_t mul_mask, const double *mul_vals,
                            ShRefreshMode refresh, int32_t max_stacks) {
    if (!b || !u || !u->alive) return;
    ShBuff bf;
    memset(&bf, 0, sizeof(bf));
    bf.key_hash = key_hash;
    bf.source_uid = u->slot;
    bf.duration = duration;
    bf.stacks = 1;
    bf.max_stacks = max_stacks > 0 ? max_stacks : 1;
    bf.refresh = (uint8_t)refresh;
    bf.persist = persist;
    bf.visible = visible;
    bf.flags = flags;
    bf.stealth_restore = -1.0;
    bf.add_mask = add_mask;
    bf.mul_mask = mul_mask;
    if (add_mask && add_vals) {
        for (int32_t k = 0; k < SH_ADD_COUNT; k++) {
            if (add_mask & (1u << (unsigned int)k)) bf.add_vals[k] = add_vals[k];
        }
    }
    if (mul_mask && mul_vals) {
        for (int32_t k = 0; k < SH_MUL_COUNT; k++) {
            if (mul_mask & (1u << (unsigned int)k)) bf.mul_vals[k] = mul_vals[k];
        }
    }
    sh_unit_add_buff(b, u, &bf);
}

static void add_aura_buff(ShBattle *b, ShUnit *u, uint32_t key_hash, double iv,
                          uint32_t add_mask, const double *add_vals,
                          uint32_t mul_mask, const double *mul_vals,
                          uint64_t flags, bool visible) {
    add_simple_buff(b, u, key_hash, iv + 0.1, false, visible, flags,
                    add_mask, add_vals, mul_mask, mul_vals, SH_REFRESH_REPLACE, 1);
}

static void grant_hit_shield(ShBattle *b, ShUnit *e, int32_t count) {
    if (!b || !e || !e->alive || count <= 0) return;
    uint32_t k = sh_key_hash("ab:hitShield");
    int32_t idx = sh_unit_find_buff(b, e, k);
    if (idx >= 0 && b->buff_pool) {
        ShBuff *held = &b->buff_pool[e->buff_ids[idx]];
        if (count > held->shield_hits) held->shield_hits = count;
        sh_unit_mark_dirty(e);
        return;
    }
    ShBuff bf;
    memset(&bf, 0, sizeof(bf));
    bf.key_hash = k;
    bf.source_uid = e->slot;
    bf.duration = INFINITY;
    bf.stacks = 1;
    bf.max_stacks = 1;
    bf.refresh = SH_REFRESH_REPLACE;
    bf.persist = true;
    bf.visible = true;
    bf.shield_hits = count;
    bf.shield_type_mask = (uint8_t)((1u << SH_DMG_PHYS) | (1u << SH_DMG_ARTS));
    sh_unit_add_buff(b, e, &bf);
}

static void set_float_flag(ShBattle *b, ShUnit *e, bool on) {
    uint32_t k = sh_key_hash("ab:float");
    if (on) {
        add_simple_buff(b, e, k, INFINITY, true, false,
                        SH_FLAG_UNBLOCKABLE | SH_FLAG_FLOAT | SH_FLAG_NO_DISPLACE,
                        0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
    } else {
        remove_buff_by_key(b, e, k);
    }
}

static void set_hit_count_flag(ShBattle *b, ShUnit *e, bool on, bool arts_only) {
    uint32_t k = sh_key_hash("ab:hitCount");
    if (!on) {
        remove_buff_by_key(b, e, k);
        return;
    }
    add_simple_buff(b, e, k, INFINITY, true, false,
                    arts_only ? SH_FLAG_HIT_COUNT_ARTS : SH_FLAG_HIT_COUNT,
                    0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
}

static void set_hits_hp(ShBattle *b, ShUnit *e, double n) {
    if (!b || !e) return;
    double h = floor(n + 0.5);
    if (h < 1.0) h = 1.0;
    if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count && !b->shared_wave) {
        b->spawns[e->spawn_idx].base.max_hp = h;
        remove_buff_by_key(b, e, sh_key_hash("ab:hitsMaxHp"));
    } else {
        const ShUnitBase *base = sh_unit_base_ro(b, e);
        double orig = base ? base->max_hp : e->s.max_hp;
        double diff = h - orig;
        double add_v[SH_ADD_COUNT] = {0};
        add_v[SH_ADD_HP_FLAT] = diff;
        add_simple_buff(b, e, sh_key_hash("ab:hitsMaxHp"), INFINITY, true, false, 0,
                        (1u << SH_ADD_HP_FLAT), add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
    }
    sh_unit_mark_dirty(e);
    (void)sh_unit_stats(b, e);
    e->hp = h;
}

static void release_enemy_blocker(ShBattle *b, ShUnit *e) {
    if (!b || !e || e->blocked_by < 0 || e->blocked_by >= b->unit_count) return;
    ShUnit *bl = &b->units[e->blocked_by];
    if (bl->ally_idx >= 0 && b->ally_ranges) {
        int16_t *arr = b->ally_ranges[bl->ally_idx].blocking;
        for (int32_t i = 0; i < bl->blocking_count; i++) {
            if (arr[i] == e->slot) {
                for (int32_t j = i; j < bl->blocking_count - 1; j++) arr[j] = arr[j + 1];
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

static void set_enemy_hidden(ShBattle *b, ShUnit *e, bool hidden) {
    if (!b || !e || e->hidden == hidden) return;
    e->hidden = hidden;
    if (hidden) {
        release_enemy_blocker(b, e);
        e->moving = false;
        e->swing_active = false;
    }
    b->enemy_index_dirty = true;
    b->ws_gen++;
}

static void clamp_enemy_pos(ShBattle *b, ShUnit *e) {
    if (!b || !e) return;
    double x0 = (double)b->cfg.rect.c0 - 0.5 + SH_FIELD_EDGE_INSET;
    double x1 = (double)b->cfg.rect.c1 + 0.5 - SH_FIELD_EDGE_INSET;
    double y0 = (double)b->cfg.rect.r0 - 0.5 + SH_FIELD_EDGE_INSET;
    double y1 = (double)b->cfg.rect.r1 + 0.5 - SH_FIELD_EDGE_INSET;
    if (e->x < x0) e->x = x0;
    if (e->x > x1) e->x = x1;
    if (e->y < y0) e->y = y0;
    if (e->y > y1) e->y = y1;
    e->tile_r = (int16_t)iround_coord(e->y);
    e->tile_c = (int16_t)iround_coord(e->x);
}

static bool step_toward_pos(ShUnit *u, double tx, double ty, double dist) {
    double dx = tx - u->x;
    double dy = ty - u->y;
    double d = sh_hypot(dx, dy);
    if (d <= dist + 1e-9) {
        u->x = tx;
        u->y = ty;
        u->tile_r = (int16_t)iround_coord(u->y);
        u->tile_c = (int16_t)iround_coord(u->x);
        return true;
    }
    u->x += (dx / d) * dist;
    u->y += (dy / d) * dist;
    u->tile_r = (int16_t)iround_coord(u->y);
    u->tile_c = (int16_t)iround_coord(u->x);
    return false;
}

static inline bool is_silenced(const ShBattle *b, ShUnit *e) {
    return (sh_unit_stats_fast(b, e)->flags & SH_FLAG_SILENCE) != 0u;
}

static inline bool unbalanced_now(const ShBattle *b, const ShUnit *e) {
    return b != NULL && e != NULL && b->time < e->unbalance_until - 1e-9;
}

static inline bool can_cast_enemy(const ShBattle *b, ShUnit *e, bool sil) {
    if (!b || !e || !e->alive || e->hidden) return false;
    const ShUnitStats *s = sh_unit_stats_fast(b, e);
    if (s->flags & (SH_FLAG_STUN | SH_FLAG_FREEZE | SH_FLAG_SLEEP | SH_FLAG_LEVITATE)) return false;
    if (sil && (s->flags & SH_FLAG_SILENCE)) return false;
    if (unbalanced_now(b, e)) return false;
    return true;
}

static inline bool enemy_is_stealthed(const ShBattle *b, ShUnit *e) {
    if (!b || !e) return false;
    const ShUnitStats *s = sh_unit_stats_fast(b, e);
    if (!(s->flags & SH_FLAG_STEALTH)) return false;
    if (s->flags & (SH_FLAG_REVEAL | SH_FLAG_STEALTH_OFF)) return false;
    if (e->blocked_by >= 0) return false;
    return true;
}

static inline bool is_unit_leader(const ShBattle *b, const ShUnit *u) {
    if (!u) return false;
    if (u->is_boss) return true;
    const ShUnitBase *base = sh_unit_base_ro(b, u);
    return base != NULL && base->rank == SH_RANK_BOSS;
}

static inline bool is_unit_machine(const ShDataStore *ds, const ShUnit *u) {
    if (!ds || !u || u->def_id < 0 || u->def_id >= ds->enemy_count) return false;
    return (ds->enemies[u->def_id].ability_tags & SH_ETAG_MACHINE) != 0u;
}

static inline bool is_on_terrain(const ShBattle *b, const ShUnit *u, ShTerrain t) {
    if (!b || !u) return false;
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g) return false;
    int32_t r = iround_coord(u->y);
    int32_t c = iround_coord(u->x);
    if (!sh_grid_in_bounds(r, c)) return false;
    return g->tiles[r * SH_COLS + c].terrain == (uint8_t)t;
}

static void rebirth_cleanse(ShBattle *b, ShUnit *e) {
    if (!b || !e || !b->buff_pool) return;
    uint32_t k_inf = sh_key_hash("terrain:infection");
    uint32_t k_spd = sh_key_hash("terrain:speedup");
    for (int32_t i = e->buff_count - 1; i >= 0; i--) {
        const ShBuff *bf = &b->buff_pool[e->buff_ids[i]];
        if (bf->persist) continue;
        if (bf->source_uid >= 0 && bf->source_uid < b->unit_count &&
            b->units[bf->source_uid].side == SH_SIDE_ENEMY) {
            continue;
        }
        if (bf->source_uid >= 0 || bf->status != SH_STATUS_NONE ||
            bf->key_hash == k_inf || bf->key_hash == k_spd) {
            sh_unit_remove_buff_idx(b, e, i);
        }
    }
}

static void rebirth_cooldowns(ShEnemyExtState *ext) {
    if (!ext) return;
    for (int32_t i = 0; i < ext->skill_count; i++) {
        if (ext->skills[i].enabled && ext->skills[i].cd > 0.0) {
            ext->skills[i].left = ext->skills[i].icd;
        }
    }
}

/* =========================================================================
 * Exact Targeting & Area Selectors (targeting.js + enemies/helpers.js)
 * ========================================================================= */

static bool can_target_ally(const ShBattle *b, ShUnit *enemy, ShUnit *ally, bool ranged) {
    if (!ally || !ally->alive || !ally->deployed || ally->hidden) return false;
    if (ally->kind == SH_KIND_DEVICE) return false;
    const ShUnitStats *as = sh_unit_stats_fast(b, ally);
    if (as->flags & (SH_FLAG_UNTARGETABLE | SH_FLAG_SLEEP)) return false;
    if (ranged && (as->flags & (SH_FLAG_STEALTH | SH_FLAG_CAMOU))) {
        if (!(as->flags & SH_FLAG_REVEAL)) return false;
    }
    if (enemy && (as->flags & SH_FLAG_LIFTOFF) && !sh_unit_is_flying_fast(b, enemy)) return false;
    return true;
}

static bool area_selectable(const ShBattle *b, ShUnit *src, ShUnit *ally) {
    if (!ally || !ally->alive || !ally->deployed || ally->hidden) return false;
    if (ally->kind == SH_KIND_DEVICE) return false;
    const ShUnitStats *as = sh_unit_stats_fast(b, ally);
    if (as->flags & (SH_FLAG_STEALTH | SH_FLAG_UNTARGETABLE | SH_FLAG_SLEEP)) return false;
    if (src && (as->flags & SH_FLAG_LIFTOFF) && !sh_unit_is_flying_fast(b, src)) return false;
    return true;
}

static bool aura_selectable(const ShBattle *b, ShUnit *ally) {
    if (!ally || !ally->alive || !ally->deployed || ally->hidden) return false;
    if (ally->kind == SH_KIND_DEVICE) return false;
    const ShUnitStats *as = sh_unit_stats_fast(b, ally);
    if (as->flags & (SH_FLAG_STEALTH | SH_FLAG_UNTARGETABLE | SH_FLAG_SLEEP)) return false;
    return true;
}

static int32_t aggro_cmp_slots(const ShBattle *b, int32_t sa, int32_t sb) {
    ShUnit *ua = &b->units[sa];
    ShUnit *ub = &b->units[sb];
    double ta = sh_unit_stats_fast(b, ua)->taunt;
    double tb = sh_unit_stats_fast(b, ub)->taunt;
    if (tb != ta) return (tb > ta) ? 1 : -1;
    int32_t aa = ua->aggro_seq ? ua->aggro_seq : ua->deploy_seq;
    int32_t ab = ub->aggro_seq ? ub->aggro_seq : ub->deploy_seq;
    if (ab != aa) return (ab > aa) ? 1 : -1;
    return (ua->id < ub->id) ? -1 : (ua->id > ub->id ? 1 : 0);
}

static void sort_by_priority(const ShBattle *b, const ShUnit *e, int32_t *slots, int32_t n) {
    for (int32_t i = 1; i < n; i++) {
        int32_t key = slots[i];
        int32_t j = i - 1;
        while (j >= 0) {
            int32_t a = slots[j];
            bool a_blk = (e && e->blocked_by == a);
            bool k_blk = (e && e->blocked_by == key);
            int32_t cmp = 0;
            if (a_blk != k_blk) cmp = k_blk ? 1 : -1;
            else cmp = aggro_cmp_slots(b, a, key);
            if (cmp > 0) {
                slots[j + 1] = slots[j];
                j--;
            } else break;
        }
        slots[j + 1] = key;
    }
}

static void sort_fair_order(ShEnemyFullCtx *ctx, const ShBattle *b, const ShUnit *e, int32_t *slots, int32_t n) {
    sort_by_priority(b, e, slots, n);
    if (!ctx || !b || b->player_count < 2 || n < 2) return;
    int32_t pcnt = b->player_count;
    ctx->fair_turn = (ctx->fair_turn + 1) % pcnt;
    int32_t top_blk = (e && e->blocked_by == slots[0]) ? 0 : 1;
    double top_taunt = sh_unit_stats_fast(b, &b->units[slots[0]])->taunt;
    int32_t tier_n = 0;
    while (tier_n < n) {
        int32_t s = slots[tier_n];
        int32_t blk = (e && e->blocked_by == s) ? 0 : 1;
        double tn = sh_unit_stats_fast(b, &b->units[s])->taunt;
        if (blk != top_blk || fabs(tn - top_taunt) > 1e-9) break;
        tier_n++;
    }
    if (tier_n < 2) return;
    int32_t out[SH_MAX_ALLIES];
    bool used[SH_MAX_ALLIES] = {0};
    int32_t on = 0;
    for (int32_t pass = 0; pass < tier_n && on < tier_n; pass++) {
        for (int32_t p = 0; p < pcnt && on < tier_n; p++) {
            int32_t pidx = (ctx->fair_turn + p) % pcnt;
            for (int32_t i = 0; i < tier_n; i++) {
                if (!used[i] && b->units[slots[i]].player_idx == pidx) {
                    used[i] = true;
                    out[on++] = slots[i];
                    break;
                }
            }
        }
    }
    for (int32_t i = 0; i < tier_n; i++) {
        if (!used[i]) out[on++] = slots[i];
    }
    for (int32_t i = 0; i < tier_n; i++) slots[i] = out[i];
}

static int32_t collect_targets_near(const ShBattle *b, ShUnit *e, double x, double y, double r,
                                    bool ranged, int32_t *out, int32_t cap) {
    int32_t n = 0;
    double r2 = (r + 1e-9) * (r + 1e-9);
    for (int32_t i = 0; i < b->ally_count && n < cap; i++) {
        int32_t s = b->ally_slots[i];
        ShUnit *u = &b->units[s];
        if (!can_target_ally(b, e, u, ranged)) continue;
        if (dist2_pts(u->x, u->y, x, y) <= r2) out[n++] = s;
    }
    return n;
}

static int32_t collect_all_targets(const ShBattle *b, ShUnit *e, int32_t *out, int32_t cap) {
    int32_t n = 0;
    for (int32_t i = 0; i < b->ally_count && n < cap; i++) {
        int32_t s = b->ally_slots[i];
        if (can_target_ally(b, e, &b->units[s], true)) out[n++] = s;
    }
    return n;
}

static int32_t collect_area_allies(const ShBattle *b, ShUnit *src, double x, double y, double r,
                                   bool no_air, int32_t *out, int32_t cap) {
    int32_t n = 0;
    double r2 = (r + 1e-9) * (r + 1e-9);
    for (int32_t i = 0; i < b->ally_count && n < cap; i++) {
        int32_t s = b->ally_slots[i];
        ShUnit *u = &b->units[s];
        if (!area_selectable(b, src, u)) continue;
        if (no_air && u->motion == SH_MOTION_FLY) continue;
        if (dist2_pts(u->x, u->y, x, y) <= r2) out[n++] = s;
    }
    return n;
}

static int32_t collect_area_allies_tiles(const ShBattle *b, ShUnit *src, int32_t r0, int32_t c0,
                                         bool box, int32_t reach, bool no_air, int32_t *out, int32_t cap) {
    int32_t n = 0;
    for (int32_t i = 0; i < b->ally_count && n < cap; i++) {
        int32_t s = b->ally_slots[i];
        ShUnit *u = &b->units[s];
        if (!area_selectable(b, src, u)) continue;
        if (no_air && u->motion == SH_MOTION_FLY) continue;
        int32_t dr = abs((int)u->tile_r - (int)r0);
        int32_t dc = abs((int)u->tile_c - (int)c0);
        bool ok = box ? (dr <= reach && dc <= reach) : ((dr + dc) <= reach);
        if (ok) out[n++] = s;
    }
    return n;
}

static int32_t collect_field_allies(const ShBattle *b, ShUnit *src, bool no_air, int32_t *out, int32_t cap) {
    int32_t n = 0;
    for (int32_t i = 0; i < b->ally_count && n < cap; i++) {
        int32_t s = b->ally_slots[i];
        ShUnit *u = &b->units[s];
        if (!area_selectable(b, src, u)) continue;
        if (no_air && u->motion == SH_MOTION_FLY) continue;
        out[n++] = s;
    }
    return n;
}

/* Tracks re-entrant non-attack enemy ability damage so hook_hit_out and
 * handle_enemy_dealt only trigger on actual normal attacks (matching isAttack). */
static _Thread_local int32_t tls_ability_dmg_depth = 0;

static double hurt_ally_ex(ShBattle *b, int32_t src_slot, int32_t dst_slot, double amount,
                           ShDmgType type, double def_ign_pct, bool ignore_select, bool is_ability) {
    if (!b || !valid_slot(b, dst_slot) || !(amount > 0.0)) return 0.0;
    ShUnit *dst = &b->units[dst_slot];
    if (!dst->alive || !dst->deployed || dst->hidden) return 0.0;
    if (is_ability) tls_ability_dmg_depth++;

    double dealt = 0.0;
    ShHookCtx hc;
    sh_hook_ctx_init(&hc);
    hc.source_slot = src_slot;
    hc.target_slot = dst_slot;
    hc.credit_slot = src_slot;
    hc.unit_slot = dst_slot;
    hc.amount = amount;
    hc.mul = 1.0;
    hc.dmg_type = type;
    hc.def_ign_pct = def_ign_pct;

    bool blocked = false;
    if (b->hooks) {
        if (sh_hooks_has(b->hooks, SH_HOOK_DAMAGE_CALCULATE)) {
            sh_hooks_emit(b->hooks, b, SH_HOOK_DAMAGE_CALCULATE, &hc);
            if (!dst->alive || hc.cancel || hc.prevented) blocked = true;
        }
        if (!blocked && sh_hooks_has(b->hooks, SH_HOOK_HIT)) {
            sh_hooks_emit(b->hooks, b, SH_HOOK_HIT, &hc);
            if (!dst->alive || hc.cancel || hc.prevented) blocked = true;
        }
        if (!blocked && sh_hooks_has(b->hooks, SH_HOOK_HP_DAMAGE)) {
            sh_hooks_emit(b->hooks, b, SH_HOOK_HP_DAMAGE, &hc);
            if (!dst->alive || hc.cancel || hc.prevented) blocked = true;
        }
    }
    if (!blocked) {
        dealt = sh_deal_damage(b, src_slot, dst_slot, hc.amount, hc.dmg_type, hc.mul,
                               hc.def_ign_flat, hc.def_ign_pct, hc.res_ign_flat, hc.res_ign_pct,
                               ignore_select);
        if (dealt > 0.0 && b->hooks && sh_hooks_has(b->hooks, SH_HOOK_DAMAGED)) {
            ShHookCtx dc;
            sh_hook_ctx_init(&dc);
            dc.source_slot = src_slot;
            dc.target_slot = dst_slot;
            dc.credit_slot = src_slot;
            dc.unit_slot = dst_slot;
            dc.amount = dealt;
            dc.dmg_type = hc.dmg_type;
            sh_hooks_emit(b->hooks, b, SH_HOOK_DAMAGED, &dc);
        }
    }
    if (is_ability) tls_ability_dmg_depth--;
    return dealt;
}

static double hurt_ally(ShBattle *b, int32_t src_slot, int32_t dst_slot, double amount,
                        ShDmgType type, bool ignore_select) {
    return hurt_ally_ex(b, src_slot, dst_slot, amount, type, 0.0, ignore_select, true);
}

static void elem_ally(ShEnemyFullCtx *ctx, ShBattle *b, int32_t src_slot, int32_t dst_slot,
                      ShElemId elem, double amount) {
    if (!b || !valid_slot(b, dst_slot) || !(amount > 0.0)) return;
    if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_ELEMENT_HIT)) {
        ShHookCtx ectx;
        sh_hook_ctx_init(&ectx);
        ectx.source_slot = src_slot;
        ectx.target_slot = dst_slot;
        ectx.elem_id = elem;
        ectx.amount = amount;
        ectx.mul = 1.0;
        sh_hooks_emit(b->hooks, b, SH_HOOK_ELEMENT_HIT, &ectx);
        if (ectx.cancel) return;
        amount = ectx.amount * ectx.mul;
    } else if (ctx) {
        for (int32_t i = 0; i < SH_ENEMY_FULL_MAX_DOTS; i++) {
            const ShEnemyAllyDot *d = &ctx->dots[i];
            if (d->active && d->kind == SH_EDOT_PARASITE && d->target_slot == dst_slot &&
                d->target_deploy_seq == b->units[dst_slot].deploy_seq && d->ep_mul > 0.0) {
                amount *= d->ep_mul;
            }
        }
    }
    if (amount > 0.0) {
        sh_apply_element(b, src_slot, dst_slot, elem, amount);
        if (ctx) ctx->elem_procs++;
    }
}

/* =========================================================================
 * Public Form, Blink, Expose & LP Loss Helpers
 * ========================================================================= */

const char *sh_enemies_full_form_name(ShEnemyForm form) {
    switch (form) {
        case SH_EFORM_CRAWL:              return "crawl";
        case SH_EFORM_BOMBED:             return "bombed";
        case SH_EFORM_HOVER:              return "hover";
        case SH_EFORM_FLYING:             return "fly";
        case SH_EFORM_REBORN:             return "reborn";
        case SH_EFORM_FORM2:              return "form2";
        case SH_EFORM_HUSK:               return "husk";
        case SH_EFORM_REVIVED:            return "revived";
        case SH_EFORM_STONE:              return "stone";
        case SH_EFORM_LIBERTY:            return "liberty";
        case SH_EFORM_WARNING:            return "warning";
        case SH_EFORM_STOPPED:            return "stopped";
        case SH_EFORM_TRANSLATOR_FUCHOU:  return "translator_fuchou";
        case SH_EFORM_TRANSLATOR_SHUSHI:  return "translator_shushi";
        case SH_EFORM_TRANSLATOR_YOULING: return "translator_youling";
        case SH_EFORM_OVERLOAD:           return "overload";
        case SH_EFORM_ECHO_GOLD:          return "echo_gold";
        case SH_EFORM_ECHO_DARK:          return "echo_dark";
        case SH_EFORM_GROUNDED:           return "grounded";
        case SH_EFORM_SHOT_DOWN:          return "shotDown";
        default:                          return "default";
    }
}

bool sh_enemies_full_set_form(ShEnemyFullCtx *ctx, ShBattle *b, int32_t unit_slot, ShEnemyForm form) {
    ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, unit_slot);
    if (!ext) return false;
    ext->form = (uint8_t)form;
    const char *nm = sh_enemies_full_form_name(form);
    size_t len = strlen(nm);
    if (len >= sizeof(ext->form_str)) len = sizeof(ext->form_str) - 1;
    memcpy(ext->form_str, nm, len);
    ext->form_str[len] = '\0';
    return true;
}

void sh_enemies_full_expose(ShBattle *b, int32_t unit_slot, double duration, double dmg_scale) {
    if (!b || !valid_slot(b, unit_slot) || !(duration > 0.0)) return;
    ShUnit *u = &b->units[unit_slot];
    if (!u->alive) return;
    double mul_v[SH_MUL_COUNT] = {0};
    mul_v[SH_MUL_DMG_TAKEN] = dmg_scale;
    add_simple_buff(b, u, sh_key_hash("ab:exposed"), duration, false, true, 0,
                    0, NULL, (1u << SH_MUL_DMG_TAKEN), mul_v, SH_REFRESH_EXTEND, 1);
}

void sh_enemies_full_lp_loss(ShEnemyFullCtx *ctx, ShBattle *b, double amount, int32_t src_slot) {
    if (!ctx || !b || !(amount > 0.0)) return;
    ctx->lp_loss_total += amount;
    if (b->hooks && sh_hooks_has(b->hooks, SH_HOOK_LP_LOSS)) {
        ShHookCtx lctx;
        sh_hook_ctx_init(&lctx);
        lctx.source_slot = src_slot;
        lctx.amount = amount;
        sh_hooks_emit(b->hooks, b, SH_HOOK_LP_LOSS, &lctx);
    }
}

static inline void invalidate_enemy_route(ShBattle *b, ShUnit *e) {
    if (!b || !e) return;
    if (e->route_idx >= 0 && b->routes) b->routes[e->route_idx].plan_valid = false;
    e->fast_walk_ready = false;
    e->rem_dist_valid = false;
    b->enemy_index_dirty = true;
}

bool sh_enemies_full_blink_forward(ShBattle *b, int32_t unit_slot, double dist,
                                   double *out_from_x, double *out_from_y) {
    if (!b || !valid_slot(b, unit_slot)) return false;
    ShUnit *e = &b->units[unit_slot];
    if (!e->alive || unbalanced_now(b, e)) return false;
    double fx = e->x, fy = e->y;
    double left = dist;
    if (e->route_idx >= 0 && b->routes) {
        ShRoute *r = &b->routes[e->route_idx];
        if (r->plan_valid && r->pt_idx < r->pt_count) {
            int32_t i = r->pt_idx;
            while (left > 1e-9 && i < r->pt_count) {
                double px = (i == r->pt_count - 1) ? r->end_x : (double)r->pts_c[i];
                double py = (i == r->pt_count - 1) ? r->end_y : (double)r->pts_r[i];
                double d = dist_pts(e->x, e->y, px, py);
                if (d <= left) {
                    e->x = px; e->y = py;
                    left -= d;
                    i++;
                } else {
                    step_toward_pos(e, px, py, left);
                    left = 0.0;
                }
            }
        } else {
            const ShRouteSpec *rs = NULL;
            if (e->spawn_idx >= 0) {
                if (b->shared_wave && e->spawn_idx < b->shared_wave->count)
                    rs = &b->shared_wave->entries[e->spawn_idx].route;
                else if (b->spawns && e->spawn_idx < b->spawn_count)
                    rs = &b->spawns[e->spawn_idx].route;
            }
            if (rs && r->leg_idx >= 0 && r->leg_idx < rs->leg_count &&
                rs->legs[r->leg_idx].type == SH_LEG_MOVE) {
                step_toward_pos(e, (double)rs->legs[r->leg_idx].c, (double)rs->legs[r->leg_idx].r, dist);
            } else {
                step_toward_pos(e, r->end_x, r->end_y, dist);
            }
        }
    }
    const ShGrid *g = sh_battle_grid_ro(b);
    int32_t nr = iround_coord(e->y), nc = iround_coord(e->x);
    if (g && e->motion != SH_MOTION_FLY && !sh_grid_ground_passable(g, nr, nc, false)) {
        e->x = fx; e->y = fy;
        e->tile_r = (int16_t)iround_coord(fy);
        e->tile_c = (int16_t)iround_coord(fx);
        return false;
    }
    e->tile_r = (int16_t)nr;
    e->tile_c = (int16_t)nc;
    release_enemy_blocker(b, e);
    add_simple_buff(b, e, sh_key_hash("ab:blink"), 1.0, false, false,
                    SH_FLAG_INVULNERABLE | SH_FLAG_UNBLOCKABLE, 0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
    invalidate_enemy_route(b, e);
    b->ws_gen++;
    if (out_from_x) *out_from_x = fx;
    if (out_from_y) *out_from_y = fy;
    return true;
}

/* =========================================================================
 * Child Spawning Helper (Exact Remaining Route Copy + Zero-Malloc Meta)
 * ========================================================================= */

static void copy_remaining_route(const ShBattle *b, const ShUnit *parent, ShRouteSpec *out, bool stay) {
    memset(out, 0, sizeof(*out));
    out->allow_diagonal = true;
    int16_t pr = (int16_t)iround_coord(parent->y);
    int16_t pc = (int16_t)iround_coord(parent->x);
    if (stay) {
        out->leg_count = 1;
        out->legs[0] = (ShRouteLeg){ .type = SH_LEG_WAIT, .r = pr, .c = pc, .wait_time = 99999.0 };
        return;
    }
    const ShRouteSpec *src_spec = NULL;
    int32_t start_leg = 0;
    if (parent->spawn_idx >= 0) {
        if (b->shared_wave && parent->spawn_idx < b->shared_wave->count)
            src_spec = &b->shared_wave->entries[parent->spawn_idx].route;
        else if (b->spawns && parent->spawn_idx < b->spawn_count)
            src_spec = &b->spawns[parent->spawn_idx].route;
    }
    if (parent->route_idx >= 0 && b->routes) {
        start_leg = b->routes[parent->route_idx].leg_idx;
        if (start_leg < 0) start_leg = 0;
    }
    if (src_spec && src_spec->leg_count > 0 && start_leg < src_spec->leg_count) {
        out->allow_diagonal = src_spec->allow_diagonal;
        int32_t k = 0;
        for (int32_t i = start_leg; i < src_spec->leg_count && k < SH_MAX_ROUTE_LEGS; i++) {
            out->legs[k++] = src_spec->legs[i];
        }
        out->leg_count = k;
        return;
    }
    /* Fallback: move to nearest goal tile */
    const ShGrid *g = sh_battle_grid_ro(b);
    int16_t er = pr, ec = pc;
    double best_d = INFINITY;
    if (g) {
        for (int32_t r = 0; r < SH_ROWS; r++) {
            for (int32_t c = 0; c < SH_COLS; c++) {
                if (g->tiles[r * SH_COLS + c].special == SH_SPECIAL_END) {
                    double d = dist_pts((double)c, (double)r, parent->x, parent->y);
                    if (d < best_d) { best_d = d; er = (int16_t)r; ec = (int16_t)c; }
                }
            }
        }
    }
    out->leg_count = 1;
    out->legs[0] = (ShRouteLeg){ .type = SH_LEG_MOVE, .r = er, .c = ec };
}

static ShEnemyDelayed *alloc_delayed(ShEnemyFullCtx *ctx) {
    if (!ctx) return NULL;
    for (int32_t i = 0; i < SH_ENEMY_FULL_MAX_DELAYED; i++) {
        if (!ctx->delayed[i].active) {
            memset(&ctx->delayed[i], 0, sizeof(ctx->delayed[i]));
            ctx->delayed[i].active = true;
            ctx->delayed[i].src_slot = -1;
            ctx->delayed[i].target_slot = -1;
            ctx->delayed[i].elem_id = -1;
            return &ctx->delayed[i];
        }
    }
    return NULL;
}

static ShEnemyZone *alloc_zone(ShEnemyFullCtx *ctx) {
    if (!ctx) return NULL;
    for (int32_t i = 0; i < SH_ENEMY_FULL_MAX_ZONES; i++) {
        if (!ctx->zones[i].active) {
            memset(&ctx->zones[i], 0, sizeof(ctx->zones[i]));
            ctx->zones[i].active = true;
            ctx->zones[i].src_slot = -1;
            ctx->zones[i].elem_id = -1;
            ctx->zones[i].target_player_idx = -1;
            return &ctx->zones[i];
        }
    }
    return NULL;
}

static ShEnemyAllyDot *find_or_alloc_dot(ShEnemyFullCtx *ctx, int32_t target_slot,
                                         int32_t deploy_seq, ShEnemyDotKind kind, uint32_t key_hash) {
    if (!ctx) return NULL;
    ShEnemyAllyDot *free_slot = NULL;
    for (int32_t i = 0; i < SH_ENEMY_FULL_MAX_DOTS; i++) {
        ShEnemyAllyDot *d = &ctx->dots[i];
        if (d->active) {
            if (d->target_slot == target_slot && d->target_deploy_seq == deploy_seq &&
                d->kind == (uint8_t)kind && d->buff_key_hash == key_hash) {
                return d;
            }
        } else if (!free_slot) {
            free_slot = d;
        }
    }
    if (free_slot) {
        memset(free_slot, 0, sizeof(*free_slot));
        free_slot->active = true;
        free_slot->target_slot = target_slot;
        free_slot->target_deploy_seq = deploy_seq;
        free_slot->kind = (uint8_t)kind;
        free_slot->buff_key_hash = key_hash;
        free_slot->src_slot = -1;
        free_slot->ep_mul = 1.0;
    }
    return free_slot;
}

static void infer_round_scale(const ShEnemyFullCtx *ctx, const ShBattle *b,
                              double *hp_m, double *atk_m, double *def_m,
                              double *res_m, double *spd_m, double *aspd_a) {
    *hp_m = 1.0; *atk_m = 1.0; *def_m = 1.0; *res_m = 1.0; *spd_m = 1.0; *aspd_a = 0.0;
    if (!ctx || !ctx->ds || !b) return;
    const ShSpawnEntry *arr = b->shared_wave ? b->shared_wave->entries : b->spawns;
    int32_t cnt = b->shared_wave ? b->shared_wave->count : b->spawn_count;
    if (!arr || cnt <= 0) return;

    const ShSpawnEntry *best = NULL;
    const ShSpawnEntry *fallback = NULL;
    for (int32_t i = 0; i < cnt; i++) {
        const ShSpawnEntry *sp = &arr[i];
        if (sp->is_boss || sp->def_id < 0 || sp->def_id >= ctx->ds->enemy_count) continue;
        const ShEnemyDef *ed = &ctx->ds->enemies[sp->def_id];
        if (ed->base.max_hp <= 10.0) continue;
        if (!fallback) fallback = sp;
        /* Prefer a precounted regular wave enemy (skip lrrook which boss_2 overrides) */
        if (sp->precounted && ed->base.max_hp >= 500.0 && ed->base.atk > 0.0 &&
            strcmp(ed->key, "enemy_1430_lrrook") != 0) {
            best = sp;
            break;
        }
    }
    const ShSpawnEntry *pick = best ? best : fallback;
    if (!pick) return;
    const ShEnemyDef *ed = &ctx->ds->enemies[pick->def_id];
    if (ed->base.max_hp > 0.0 && pick->base.max_hp > 0.0) *hp_m = pick->base.max_hp / ed->base.max_hp;
    if (ed->base.atk > 0.0 && pick->base.atk > 0.0) *atk_m = pick->base.atk / ed->base.atk;
    if (ed->base.def > 0.0 && pick->base.def > 0.0) *def_m = pick->base.def / ed->base.def;
    if (ed->base.res > 0.0 && pick->base.res > 0.0) *res_m = pick->base.res / ed->base.res;
    if (ed->base.move_speed > 0.0 && pick->base.move_speed > 0.0) *spd_m = pick->base.move_speed / ed->base.move_speed;
    *aspd_a = pick->base.aspd - ed->base.aspd;
}

static bool is_equip_key(const char *k) {
    return k && (strcmp(k, "enemy_10028_vtswd") == 0 ||
                 strcmp(k, "enemy_10029_vtshld") == 0 ||
                 strcmp(k, "enemy_10030_vtwand") == 0);
}

static int32_t spawn_child_enemy_route(ShEnemyFullCtx *ctx, ShBattle *b, const ShUnit *parent,
                                       const char *child_key, double x, double y, bool stay,
                                       bool fly_override, double hp_mul, double move_mul_buff,
                                       uint64_t extra_flags, int32_t link_slot, int32_t i0,
                                       double f0, double f1, const ShRouteSpec *custom_route) {
    if (!ctx || !b || !child_key || !child_key[0]) return -1;
    if (b->enemy_count >= SH_MAX_ALIVE_ENEMIES) return -1;

    ShSpawnEntry sp;
    memset(&sp, 0, sizeof(sp));
    sp.time = b->time;
    sp.player_idx = parent ? parent->player_idx : 0;
    sp.x = x;
    sp.y = y;
    sp.precounted = false;
    sp.block_weight = 1;
    sp.lpr = 1;

    int32_t eidx = (ctx->ds != NULL) ? sh_data_find_enemy(ctx->ds, child_key) : -1;
    if (eidx >= 0) {
        const ShEnemyDef *ed = &ctx->ds->enemies[eidx];
        sp.def_id = eidx;
        sp.motion = fly_override ? (uint8_t)SH_MOTION_FLY : ed->motion;
        sp.is_boss = (ed->rank == SH_RANK_BOSS);
        sp.block_weight = ed->block_weight > 0 ? ed->block_weight : 1;
        sp.lpr = ed->lpr;
        sp.base = ed->base;
        sp.profile = ed->profile;
        sp.hit_area = ed->hit_area;
    } else {
        sp.def_id = -1;
        sp.motion = fly_override ? (uint8_t)SH_MOTION_FLY : (parent ? parent->motion : (uint8_t)SH_MOTION_GROUND);
        sp.base = (ShUnitBase){
            .max_hp = 1000.0, .atk = 300.0, .def = 100.0, .res = 10.0,
            .aspd = 100.0, .bat = 2.0, .move_speed = 0.8, .mass_level = 1.0, .rank = SH_RANK_NORMAL
        };
        sp.profile = (ShAttackProfile){
            .dmg_type = SH_DMG_PHYS, .max_targets = 1, .multi_hit = 1,
            .dmg_mul = 1.0, .splash_mul = 1.0, .elem_id = -1
        };
    }

    /* Inherit parent stat multipliers (mods) or round enemyScale for boss summons */
    if (!is_equip_key(child_key) && ctx->ds != NULL) {
        double p_hp = 1.0, p_atk = 1.0, p_def = 1.0, p_res = 1.0, p_spd = 1.0, p_aspd = 0.0;
        if (parent && !parent->is_boss && parent->def_id >= 0 && parent->def_id < ctx->ds->enemy_count &&
            parent->spawn_idx >= 0) {
            const ShSpawnEntry *psp = NULL;
            if (b->shared_wave && parent->spawn_idx < b->shared_wave->count)
                psp = &b->shared_wave->entries[parent->spawn_idx];
            else if (b->spawns && parent->spawn_idx < b->spawn_count)
                psp = &b->spawns[parent->spawn_idx];
            if (psp) {
                const ShEnemyDef *ped = &ctx->ds->enemies[parent->def_id];
                const ShEnemyExtState *pext = (parent->slot >= 0 && parent->slot < SH_MAX_UNITS &&
                                               ctx->ext[parent->slot].active &&
                                               ctx->ext[parent->slot].unit_id == parent->id)
                                                  ? &ctx->ext[parent->slot] : NULL;
                double porig_hp = (pext && pext->orig_max_hp > 0.0) ? pext->orig_max_hp : psp->base.max_hp;
                if (ped->base.max_hp > 0.0 && porig_hp > 0.0) p_hp = porig_hp / ped->base.max_hp;
                if (ped->base.atk > 0.0 && psp->base.atk > 0.0) p_atk = psp->base.atk / ped->base.atk;
                if (ped->base.def > 0.0 && psp->base.def > 0.0) p_def = psp->base.def / ped->base.def;
                if (ped->base.res > 0.0 && psp->base.res > 0.0) p_res = psp->base.res / ped->base.res;
                if (ped->base.move_speed > 0.0 && psp->base.move_speed > 0.0) p_spd = psp->base.move_speed / ped->base.move_speed;
                p_aspd = psp->base.aspd - ped->base.aspd;
            }
        } else if (parent && parent->is_boss) {
            infer_round_scale(ctx, b, &p_hp, &p_atk, &p_def, &p_res, &p_spd, &p_aspd);
            /* Boss_5 official enemy override: when Lucien's ATK is overridden down (600/700 vs 1500),
             * its spawned 不祥幻影 also carries the stage's ATK override (200 vs 750). */
            if (strcmp(child_key, "enemy_2017_csphts") == 0 &&
                parent->def_id >= 0 && parent->def_id < ctx->ds->enemy_count && parent->spawn_idx >= 0) {
                const ShSpawnEntry *psp = b->shared_wave
                    ? (parent->spawn_idx < b->shared_wave->count ? &b->shared_wave->entries[parent->spawn_idx] : NULL)
                    : (b->spawns && parent->spawn_idx < b->spawn_count ? &b->spawns[parent->spawn_idx] : NULL);
                const ShEnemyDef *ped = &ctx->ds->enemies[parent->def_id];
                if (psp && ped->base.atk > 0.0 && p_atk > 0.0 &&
                    psp->base.atk < ped->base.atk * p_atk * 0.6) {
                    sp.base.atk = 200.0;
                }
            }
        }
        sp.base.max_hp *= p_hp;
        sp.base.atk *= p_atk;
        sp.base.def *= p_def;
        sp.base.res *= p_res;
        sp.base.move_speed *= p_spd;
        sp.base.aspd += p_aspd;
        if (sp.base.max_hp < 1.0) sp.base.max_hp = 1.0;
    }

    if (hp_mul > 0.0 && hp_mul != 1.0) {
        sp.base.max_hp *= hp_mul;
        if (sp.base.max_hp < 1.0) sp.base.max_hp = 1.0;
    }
    if (custom_route) {
        sp.route = *custom_route;
    } else if (parent) {
        copy_remaining_route(b, parent, &sp.route, stay);
    } else {
        sp.route.allow_diagonal = true;
        sp.route.leg_count = 1;
        sp.route.legs[0] = (ShRouteLeg){
            .type = stay ? SH_LEG_WAIT : SH_LEG_MOVE,
            .r = (int16_t)iround_coord(y), .c = (int16_t)iround_coord(x),
            .wait_time = stay ? 99999.0 : 0.0
        };
    }
    int32_t sidx = sh_battle_add_spawn(b, &sp);
    if (sidx >= 0) {
        ShEnemyDelayed *m = alloc_delayed(ctx);
        if (m) {
            m->kind = (uint8_t)SH_EDELAY_INTERNAL_META;
            m->count = sidx;
            m->src_slot = link_slot;
            m->src_id = (link_slot >= 0 && valid_slot(b, link_slot)) ? b->units[link_slot].id : 0;
            m->target_slot = i0;
            m->x = f0;
            m->y = f1;
            m->amount = move_mul_buff;
            m->extra = (double)extra_flags;
            m->due = INFINITY;
            size_t len = strlen(child_key);
            if (len >= sizeof(m->spawn_key)) len = sizeof(m->spawn_key) - 1;
            memcpy(m->spawn_key, child_key, len);
            m->spawn_key[len] = '\0';
        }
        ctx->split_spawns++;
    }
    return sidx;
}

static int32_t spawn_child_enemy(ShEnemyFullCtx *ctx, ShBattle *b, const ShUnit *parent,
                                 const char *child_key, double x, double y, bool stay,
                                 bool fly_override, double hp_mul, double move_mul_buff,
                                 uint64_t extra_flags, int32_t link_slot, int32_t i0,
                                 double f0, double f1) {
    return spawn_child_enemy_route(ctx, b, parent, child_key, x, y, stay, fly_override,
                                   hp_mul, move_mul_buff, extra_flags, link_slot, i0, f0, f1, NULL);
}

static void boss_try_mirror(ShEnemyFullCtx *ctx, ShBattle *b, const ShUnit *e, const char *key, double delay_s) {
    if (!ctx || !b || !e || !key || b->player_count < 2 || !e->is_boss || e->def_id < 0) return;
    /* Count existing boss spawns of this def_id; never mirror twice */
    const ShSpawnEntry *arr = b->shared_wave ? b->shared_wave->entries : b->spawns;
    int32_t cnt = b->shared_wave ? b->shared_wave->count : b->spawn_count;
    int32_t existing = 0;
    const ShSpawnEntry *src_sp = NULL;
    for (int32_t i = 0; i < cnt; i++) {
        if (arr[i].is_boss && arr[i].def_id == e->def_id) {
            existing++;
            if (i == e->spawn_idx) src_sp = &arr[i];
        }
    }
    if (existing >= 2) return;
    ShSpawnEntry sp;
    if (src_sp) {
        sp = *src_sp;
    } else {
        memset(&sp, 0, sizeof(sp));
        sp.def_id = e->def_id;
        sp.motion = e->motion;
        sp.is_boss = true;
        sp.block_weight = e->block_weight;
        sp.lpr = e->lpr;
        if (ctx->ds && e->def_id < ctx->ds->enemy_count) {
            sp.base = ctx->ds->enemies[e->def_id].base;
            sp.profile = ctx->ds->enemies[e->def_id].profile;
            sp.hit_area = ctx->ds->enemies[e->def_id].hit_area;
        }
    }
    sp.time = b->time + (delay_s > 0.0 ? delay_s : 0.0);
    sp.x = 10.0;
    sp.y = 4.0;
    sp.precounted = false;
    sp.is_boss = true;
    sp.spawned = false;
    memset(&sp.route, 0, sizeof(sp.route));
    sp.route.allow_diagonal = false;
    sp.route.leg_count = 4;
    sp.route.legs[0] = (ShRouteLeg){ .type = SH_LEG_MOVE, .r = 3, .c = 11, .wait_time = 0.0 };
    sp.route.legs[1] = (ShRouteLeg){ .type = SH_LEG_MOVE, .r = 2, .c = 17, .wait_time = 0.0 };
    sp.route.legs[2] = (ShRouteLeg){ .type = SH_LEG_MOVE, .r = 5, .c = 11, .wait_time = 0.0 };
    sp.route.legs[3] = (ShRouteLeg){ .type = SH_LEG_MOVE, .r = 2, .c = 2,  .wait_time = 0.0 };
    int32_t sidx = sh_battle_add_spawn(b, &sp);
    if (sidx >= 0) {
        ShEnemyDelayed *m = alloc_delayed(ctx);
        if (m) {
            m->kind = (uint8_t)SH_EDELAY_INTERNAL_META;
            m->count = sidx;
            m->src_slot = -1;
            m->due = INFINITY;
            size_t len = strlen(key);
            if (len >= sizeof(m->spawn_key)) len = sizeof(m->spawn_key) - 1;
            memcpy(m->spawn_key, key, len);
            m->spawn_key[len] = '\0';
        }
    }
}

static void spawn_children(ShEnemyFullCtx *ctx, ShBattle *b, const ShUnit *parent,
                           const char *child_key, int32_t count, bool stay, double move_mul) {
    if (!ctx || !b || !parent || !child_key || !child_key[0] || count <= 0) return;
    if (count > 20) count = 20;
    for (int32_t i = 0; i < count; i++) {
        double off = (count > 1) ? ((double)i - (double)(count - 1) * 0.5) * 0.2 : 0.0;
        spawn_child_enemy(ctx, b, parent, child_key, parent->x + off, parent->y, stay,
                          false, 1.0, move_mul, 0, -1, 0, 0.0, 0.0);
    }
}

/* =========================================================================
 * Master Enemy, Leader, Boss, Regulation & Device Registry (322 Entries)
 * Every default enemies.json key (249) + regulation enemies (61) +
 * regulation bosses/parts (11) + salt cannon (1) = 322 total entries.
 * ========================================================================= */

typedef struct ShEnemyRegEntry {
    const char *id;
    ShEnemyFamily family;
    ShEnemyHandlerKind kind;
    double stealth_restore;  /* <0 = default 3.0s, else exact seconds (0.0 or 1.0) */
    const char *child_key;   /* primary summon/death-spawn key */
    double p[6];             /* baked official defaults (overridden live by ShEnemyDef.bb) */
} ShEnemyRegEntry;

static const ShEnemyRegEntry k_registry[] = {
    /* -------------------- 1. INVISIBLE (18) -------------------- */
    { "enemy_1009_lurker",     SH_EFAM_INVISIBLE, SH_EK_STEALTH,        -1.0, NULL, {0} },
    { "enemy_1019_jshoot",     SH_EFAM_INVISIBLE, SH_EK_STEALTH,        -1.0, NULL, {0} },
    { "enemy_1019_jshoot_2",   SH_EFAM_INVISIBLE, SH_EK_STEALTH,        -1.0, NULL, {0} },
    { "enemy_1023_jmage",      SH_EFAM_INVISIBLE, SH_EK_STEALTH,        -1.0, NULL, {0} },
    { "enemy_1283_sgkill",     SH_EFAM_INVISIBLE, SH_EK_STEALTH,         1.0, NULL, {0} },
    { "enemy_1283_sgkill_2",   SH_EFAM_INVISIBLE, SH_EK_STEALTH,         1.0, NULL, {0} },
    { "enemy_1299_ymkilr",     SH_EFAM_INVISIBLE, SH_EK_SHADOW_KILLER,  -1.0, NULL, { 2.0 } },
    { "enemy_1299_ymkilr_2",   SH_EFAM_INVISIBLE, SH_EK_SHADOW_KILLER,  -1.0, NULL, { 2.0 } },
    { "enemy_1389_winbab_2",   SH_EFAM_INVISIBLE, SH_EK_STEALTH,         0.0, NULL, {0} },
    { "enemy_1404_msnip",      SH_EFAM_INVISIBLE, SH_EK_CROSSBOW,       -1.0, NULL, { 8.0, 2.0, 1.0, 5.0 } },
    { "enemy_10031_cnvsld",    SH_EFAM_INVISIBLE, SH_EK_STEALTH,         0.0, NULL, {0} },
    { "enemy_10034_cnvsax",    SH_EFAM_INVISIBLE, SH_EK_JAZZ,            0.0, NULL, { 10.0, 3.0, 10.6, 0.5, 0.2, 0.1 } },
    { "enemy_10042_prtrop",    SH_EFAM_INVISIBLE, SH_EK_STEALTH,        -1.0, NULL, {0} },
    { "enemy_10042_prtrop_2",  SH_EFAM_INVISIBLE, SH_EK_STEALTH,        -1.0, NULL, {0} },
    { "enemy_9008_acbunn",     SH_EFAM_INVISIBLE, SH_EK_BONE_SPIKE,      0.0, NULL, { 3.0 } },
    { "enemy_1175_dushdo_2",   SH_EFAM_INVISIBLE, SH_EK_SHADOW_BLADE,   -1.0, NULL, { -1.3 } },
    { "enemy_2034_sythef",     SH_EFAM_INVISIBLE, SH_EK_STEALTH_STUN,    0.0, NULL, { 4.0 } },
    { "enemy_2034_sythef_2",   SH_EFAM_INVISIBLE, SH_EK_STEALTH_STUN,    0.0, NULL, { 3.5 } },

    /* -------------------- 2. TIMES (29) -------------------- */
    { "enemy_1196_msfyin",     SH_EFAM_TIMES, SH_EK_TIMES,       -1.0, NULL, { 2.0 } },
    { "enemy_1196_msfyin_2",   SH_EFAM_TIMES, SH_EK_TIMES,       -1.0, NULL, { 3.0 } },
    { "enemy_1198_msfshu",     SH_EFAM_TIMES, SH_EK_TIMES,       -1.0, NULL, { 3.0 } },
    { "enemy_1198_msfshu_2",   SH_EFAM_TIMES, SH_EK_TIMES,       -1.0, NULL, { 4.0 } },
    { "enemy_1200_msfjin",     SH_EFAM_TIMES, SH_EK_TIMES,       -1.0, NULL, { 30.0 } },
    { "enemy_1200_msfjin_2",   SH_EFAM_TIMES, SH_EK_TIMES,       -1.0, NULL, { 35.0 } },
    { "enemy_1202_msfzhi",     SH_EFAM_TIMES, SH_EK_TIMES,       -1.0, NULL, { 3.0 } },
    { "enemy_1202_msfzhi_2",   SH_EFAM_TIMES, SH_EK_TIMES,       -1.0, NULL, { 4.0 } },
    { "enemy_1204_msfhu",      SH_EFAM_TIMES, SH_EK_TIMES_ARTS,  -1.0, NULL, { 4.0 } },
    { "enemy_1204_msfhu_2",    SH_EFAM_TIMES, SH_EK_TIMES_ARTS,  -1.0, NULL, { 6.0 } },
    { "enemy_1208_msfji",      SH_EFAM_TIMES, SH_EK_TIMES,       -1.0, NULL, { 25.0 } },
    { "enemy_1208_msfji_2",    SH_EFAM_TIMES, SH_EK_TIMES,       -1.0, NULL, { 30.0 } },
    { "enemy_1210_msfden",     SH_EFAM_TIMES, SH_EK_TIMES,       -1.0, NULL, { 35.0 } },
    { "enemy_1210_msfden_2",   SH_EFAM_TIMES, SH_EK_TIMES,       -1.0, NULL, { 45.0 } },
    { "enemy_1195_sfyin",      SH_EFAM_TIMES, SH_EK_DEATH_SPAWN, -1.0, "enemy_1196_msfyin",   { 2.0 } },
    { "enemy_1195_sfyin_2",    SH_EFAM_TIMES, SH_EK_DEATH_SPAWN, -1.0, "enemy_1196_msfyin_2", { 2.0 } },
    { "enemy_1197_sfshu",      SH_EFAM_TIMES, SH_EK_DEATH_SPAWN, -1.0, "enemy_1198_msfshu",   { 3.0 } },
    { "enemy_1197_sfshu_2",    SH_EFAM_TIMES, SH_EK_DEATH_SPAWN, -1.0, "enemy_1198_msfshu_2", { 3.0 } },
    { "enemy_1199_sfjin",      SH_EFAM_TIMES, SH_EK_DEATH_SPAWN, -1.0, "enemy_1200_msfjin",   { 1.0 } },
    { "enemy_1207_sfji",       SH_EFAM_TIMES, SH_EK_BLADES,      -1.0, "enemy_1208_msfji",    { 4.0, -1.0, 0.7 } },
    { "enemy_1207_sfji_2",     SH_EFAM_TIMES, SH_EK_BLADES,      -1.0, "enemy_1208_msfji_2",  { 4.0, -1.0, 0.8 } },
    { "enemy_1209_sfden",      SH_EFAM_TIMES, SH_EK_INVIS_SHIELD,-1.0, "enemy_1210_msfden",   { 1.0, 15.0, 5.0, 3.0, 2.0 } },
    { "enemy_1209_sfden_2",    SH_EFAM_TIMES, SH_EK_INVIS_SHIELD,-1.0, "enemy_1210_msfden_2", { 1.0, 15.0, 5.0, 3.0, 2.0 } },
    { "enemy_1203_sfhu",       SH_EFAM_TIMES, SH_EK_TEAPOT,      -1.0, "enemy_1204_msfhu",    { 4.0, -40.0, 15.0 } },
    { "enemy_1203_sfhu_2",     SH_EFAM_TIMES, SH_EK_TEAPOT,      -1.0, "enemy_1204_msfhu_2",  { 4.0, -50.0, 15.0 } },
    { "enemy_1288_duskls",     SH_EFAM_TIMES, SH_EK_EMBER,       -1.0, NULL, { 5.0, 10.0 } },
    { "enemy_1288_duskls_2",   SH_EFAM_TIMES, SH_EK_EMBER,       -1.0, NULL, { 5.0, 10.0 } },
    { "enemy_1292_duskld",     SH_EFAM_TIMES, SH_EK_EMBER,       -1.0, NULL, { 10.0, 10.0 } },
    { "enemy_9010_acpupp",     SH_EFAM_TIMES, SH_EK_REGEN,       -1.0, NULL, { 15.0, 15.0, 5.0, 1.8 } },

    /* -------------------- 3. ELEMENT (20) -------------------- */
    { "enemy_1148_dssbr",      SH_EFAM_ELEMENT, SH_EK_EP_NEURAL,           -1.0, NULL, { 0.25 } },
    { "enemy_1148_dssbr_2",    SH_EFAM_ELEMENT, SH_EK_EP_NEURAL,           -1.0, NULL, { 0.35 } },
    { "enemy_1158_divman",     SH_EFAM_ELEMENT, SH_EK_DEEPSEA_SWIM,        -1.0, NULL, { 0.5 } },
    { "enemy_1160_hvyslr",     SH_EFAM_ELEMENT, SH_EK_DEEPSEA_DROWN_STUN3, -1.0, NULL, { 1000.0, 4.0, 7.0 } },
    { "enemy_1160_hvyslr_2",   SH_EFAM_ELEMENT, SH_EK_DEEPSEA_DROWN_STUN3, -1.0, NULL, { 1400.0, 4.0, 7.0 } },
    { "enemy_1161_tidmag",     SH_EFAM_ELEMENT, SH_EK_TIDMAG,              -1.0, NULL, { 0.6 } },
    { "enemy_1161_tidmag_2",   SH_EFAM_ELEMENT, SH_EK_TIDMAG,              -1.0, NULL, { 0.8 } },
    { "enemy_1162_magmot",     SH_EFAM_ELEMENT, SH_EK_MAGMOT,              -1.0, "enemy_1161_tidmag", { 0.8 } },
    { "enemy_1305_mhslim",     SH_EFAM_ELEMENT, SH_EK_EP_BURN,             -1.0, NULL, { 0.3 } },
    { "enemy_1305_mhslim_2",   SH_EFAM_ELEMENT, SH_EK_EP_BURN,             -1.0, NULL, { 0.4 } },
    { "enemy_2021_syfish",     SH_EFAM_ELEMENT, SH_EK_EP_EROSION,          -1.0, NULL, { 0.35 } },
    { "enemy_2025_syufo",      SH_EFAM_ELEMENT, SH_EK_SYUFO,               -1.0, NULL, { 0.35 } },
    { "enemy_1229_darmy",      SH_EFAM_ELEMENT, SH_EK_EP_APOPTOSIS,        -1.0, NULL, { 0.15 } },
    { "enemy_1229_darmy_2",    SH_EFAM_ELEMENT, SH_EK_EP_APOPTOSIS,        -1.0, NULL, { 0.25 } },
    { "enemy_1275_dwlock_2",   SH_EFAM_ELEMENT, SH_EK_DEATH_EYE,           -1.0, NULL, { 0.25, 24.0, 10.0, 8.0, 0.4, 2.0 } },
    { "enemy_1439_dslntf",     SH_EFAM_ELEMENT, SH_EK_NUCLEUS,             -1.0, NULL, { 4.0, 1.0, 2.5, 0.05 } },
    { "enemy_1439_dslntf_2",   SH_EFAM_ELEMENT, SH_EK_NUCLEUS,             -1.0, NULL, { 4.0, 1.0, 2.5, 0.10 } },
    { "enemy_9007_acelem",     SH_EFAM_ELEMENT, SH_EK_PARASITE,            -1.0, NULL, { 0.3, 1.3 } },
    { "enemy_10065_ftzlc",     SH_EFAM_ELEMENT, SH_EK_IGNITABLE,           -1.0, NULL, { 2.0 } },
    { "enemy_10067_ftsjc",     SH_EFAM_ELEMENT, SH_EK_FLAME_VINE,          -1.0, NULL, { 2.0, 50.0, 0.25, 0.20 } },

    /* -------------------- 4. DOT (11) -------------------- */
    { "enemy_1234_dsubrl",     SH_EFAM_DOT, SH_EK_DSUBRL,   -1.0, NULL, { 0.05, 1.6 } },
    { "enemy_1234_dsubrl_2",   SH_EFAM_DOT, SH_EK_DSUBRL,   -1.0, NULL, { 0.05, 1.6 } },
    { "enemy_1267_nhpbr",      SH_EFAM_DOT, SH_EK_POLLUTED, -1.0, NULL, { 2.0, 8.0, 50.0, 25.0 } },
    { "enemy_1267_nhpbr_2",    SH_EFAM_DOT, SH_EK_POLLUTED, -1.0, NULL, { 2.0, 8.0, 50.0, 25.0 } },
    { "enemy_1270_nhstlk",     SH_EFAM_DOT, SH_EK_BLEED,    -1.0, NULL, { 100.0, 10.0 } },
    { "enemy_1270_nhstlk_2",   SH_EFAM_DOT, SH_EK_BLEED,    -1.0, NULL, { 150.0, 10.0 } },
    { "enemy_1272_nhtank",     SH_EFAM_DOT, SH_EK_TANK,     -1.0, NULL, { 2.0, 2.0, 10.0, 50.0, 25.0, 1.7 } },
    { "enemy_1272_nhtank_2",   SH_EFAM_DOT, SH_EK_TANK,     -1.0, NULL, { 2.0, 2.0, 10.0, 50.0, 25.0, 1.7 } },
    { "enemy_9006_actoxi",     SH_EFAM_DOT, SH_EK_ACTOXI,   -1.0, NULL, { 0.8, 8.0, 1.0, 0.15 } },
    { "enemy_10122_uacann_2",  SH_EFAM_DOT, SH_EK_UACANN,   -1.0, NULL, { 1.5, 3.0, 150.0 } },
    { "enemy_10054_cjhot",     SH_EFAM_DOT, SH_EK_CJHOT,    -1.0, NULL, { 1.0, 0.4, 1.6 } },

    /* -------------------- 5. REFLECTION (15) -------------------- */
    { "enemy_1165_duhond",     SH_EFAM_REFLECTION, SH_EK_REFRACTION, -1.0, NULL, { 70.0 } },
    { "enemy_1165_duhond_2",   SH_EFAM_REFLECTION, SH_EK_REFRACTION, -1.0, NULL, { 70.0 } },
    { "enemy_1166_dusbr",      SH_EFAM_REFLECTION, SH_EK_REFRACTION, -1.0, NULL, { 70.0 } },
    { "enemy_1166_dusbr_2",    SH_EFAM_REFLECTION, SH_EK_REFRACTION, -1.0, NULL, { 70.0 } },
    { "enemy_1168_dumage",     SH_EFAM_REFLECTION, SH_EK_REFRACTION, -1.0, NULL, { 70.0 } },
    { "enemy_1168_dumage_2",   SH_EFAM_REFLECTION, SH_EK_REFRACTION, -1.0, NULL, { 70.0 } },
    { "enemy_1170_dushld",     SH_EFAM_REFLECTION, SH_EK_REFRACTION, -1.0, NULL, { 70.0 } },
    { "enemy_1170_dushld_2",   SH_EFAM_REFLECTION, SH_EK_REFRACTION, -1.0, NULL, { 70.0 } },
    { "enemy_1169_duphlx",     SH_EFAM_REFLECTION, SH_EK_PHALANX,    -1.0, NULL, { 70.0, 200.0, 1.5 } },
    { "enemy_1169_duphlx_2",   SH_EFAM_REFLECTION, SH_EK_PHALANX,    -1.0, NULL, { 70.0, 200.0, 1.5 } },
    { "enemy_1172_dugago",     SH_EFAM_REFLECTION, SH_EK_STATUE,     -1.0, NULL, { 70.0, 10.0, 800.0, 30.0 } },
    { "enemy_1172_dugago_2",   SH_EFAM_REFLECTION, SH_EK_STATUE,     -1.0, NULL, { 70.0, 10.0, 800.0, 30.0 } },
    { "enemy_1174_duholy",     SH_EFAM_REFLECTION, SH_EK_HOLY_GUARD, -1.0, NULL, { 70.0, 1.1, -30.0 } },
    { "enemy_1174_duholy_2",   SH_EFAM_REFLECTION, SH_EK_HOLY_GUARD, -1.0, NULL, { 70.0, 1.1, -30.0 } },
    { "enemy_9011_acrefr",     SH_EFAM_REFLECTION, SH_EK_ACREFR,     -1.0, NULL, { 70.0, 1.0 } },

    /* -------------------- 6. FLY (14) -------------------- */
    { "enemy_1017_defdrn",     SH_EFAM_FLY, SH_EK_ENEMY_DEF_AURA,  -1.0, NULL, { 2.5, 300.0 } },
    { "enemy_1355_mrfly",      SH_EFAM_FLY, SH_EK_ENEMY_RES_AURA,  -1.0, NULL, { 2.5, 30.0 } },
    { "enemy_1355_mrfly_2",    SH_EFAM_FLY, SH_EK_ENEMY_RES_AURA,  -1.0, NULL, { 2.5, 30.0 } },
    { "enemy_1042_frostd",     SH_EFAM_FLY, SH_EK_FROST_AURA,      -1.0, NULL, { 2.5, -50.0 } },
    { "enemy_1040_bombd",      SH_EFAM_FLY, SH_EK_BOMBD,           -1.0, NULL, { 1.0, 1.0, 2.0, 2.0 } },
    { "enemy_10083_hlbird",    SH_EFAM_FLY, SH_EK_SELF_FEAR,       -1.0, NULL, { 5.0, 1.5, 5.0 } },
    { "enemy_10084_hlegle",    SH_EFAM_FLY, SH_EK_STEAL_AMMO,      -1.0, NULL, { 5.0, 1.5, 5.0, 1.0 } },
    { "enemy_10085_hllevi_2",  SH_EFAM_FLY, SH_EK_ROAR,            -1.0, NULL, { 5.0, 1.5, 5.0, 40.0, 20.0, -30.0 } },
    { "enemy_1407_hummbd",     SH_EFAM_FLY, SH_EK_EXPOSE_ON_DEATH, -1.0, NULL, { 8.0, 1.2, 1.7 } },
    { "enemy_9009_acfort",     SH_EFAM_FLY, SH_EK_BLACK_CLOUD,     -1.0, NULL, { 10.0, 5.0, 3.75, 4.0, 1.3, 3.0 } },
    { "enemy_1112_emppnt",     SH_EFAM_FLY, SH_EK_SHELL_MORTAR,    -1.0, NULL, { 3.0, 1.45 } },
    { "enemy_1112_emppnt_2",   SH_EFAM_FLY, SH_EK_SHELL_MORTAR,    -1.0, NULL, { 3.0, 1.45 } },
    { "enemy_1321_wdarft",     SH_EFAM_FLY, SH_EK_BORN_BUGS,       -1.0, "enemy_1269_nhfly", { 10.0, 10.0, 3.0 } },
    { "enemy_1269_nhfly",      SH_EFAM_FLY, SH_EK_SEED_DIVE,       -1.0, NULL, { 2.0, 10.0 } },

    /* -------------------- 7. SPECIAL (53) -------------------- */
    { "enemy_1045_hammer",     SH_EFAM_SPECIAL, SH_EK_STUN3,             -1.0, NULL, { 3.0, 7.0 } },
    { "enemy_1045_hammer_2",   SH_EFAM_SPECIAL, SH_EK_STUN3,             -1.0, NULL, { 3.0, 7.0 } },
    { "enemy_1116_liprr",      SH_EFAM_SPECIAL, SH_EK_PRISONER,          -1.0, NULL, { 4.0, -50.0, 0.0, 0.5, 0.0, 0.0 } },
    { "enemy_1116_liprr_2",    SH_EFAM_SPECIAL, SH_EK_PRISONER,          -1.0, NULL, { 4.0, -50.0, 0.0, 0.5, 0.0, 0.0 } },
    { "enemy_1118_lidbox_2",   SH_EFAM_SPECIAL, SH_EK_PRISONER,          -1.0, NULL, { 4.0, -50.0, 0.0, 0.5, 0.5, 0.0 } },
    { "enemy_1119_vofsd",      SH_EFAM_SPECIAL, SH_EK_PRISONER,          -1.0, NULL, { 4.0, -50.0, 0.0, 0.5, 0.0, 30.0 } },
    { "enemy_1121_lifbos",     SH_EFAM_SPECIAL, SH_EK_PRISONER_FREE_ALL, -1.0, NULL, { 4.0, 0.0, 1000.0, 0.5, 0.0, 0.0 } },
    { "enemy_1121_lifbos_2",   SH_EFAM_SPECIAL, SH_EK_PRISONER_FREE_ALL, -1.0, NULL, { 4.0, 0.0, 1000.0, 0.5, 0.0, 0.0 } },
    { "enemy_1072_dlancer",    SH_EFAM_SPECIAL, SH_EK_RUSH_LANCER,       -1.0, NULL, { 0.5, 0.5, 25.0, 600.0 } },
    { "enemy_1320_wdrrl_2",    SH_EFAM_SPECIAL, SH_EK_FIRST_AOE,         -1.0, NULL, { 1.5 } },
    { "enemy_1302_ymtro_2",    SH_EFAM_SPECIAL, SH_EK_PASSENGER_BUS,     -1.0, NULL, { 4.0, 0.0 } },
    { "enemy_1329_cbshld",     SH_EFAM_SPECIAL, SH_EK_DEF_DECAY,         -1.0, NULL, { 80.0, -4000.0, -160.0 } },
    { "enemy_1329_cbshld_2",   SH_EFAM_SPECIAL, SH_EK_DEF_DECAY,         -1.0, NULL, { 85.0, -4250.0, -170.0 } },
    { "enemy_1249_lysdb_2",    SH_EFAM_SPECIAL, SH_EK_HIT_SHIELD,        -1.0, NULL, { 1.0 } },
    { "enemy_1402_tgshd_2",    SH_EFAM_SPECIAL, SH_EK_EXPOSE_ON_HIT,     -1.0, NULL, { 5.0, 1.2 } },
    { "enemy_1081_sotisd",     SH_EFAM_SPECIAL, SH_EK_TAUNT,             -1.0, NULL, { 1.0 } },
    { "enemy_1427_lrnazg",     SH_EFAM_SPECIAL, SH_EK_NAZG,              -1.0, NULL, { 1.3 } },
    { "enemy_1422_lrsldr",     SH_EFAM_SPECIAL, SH_EK_INFECTION_ARTS,    -1.0, NULL, {0} },
    { "enemy_1422_lrsldr_2",   SH_EFAM_SPECIAL, SH_EK_INFECTION_ARTS,    -1.0, NULL, {0} },
    { "enemy_1425_lrcmra",     SH_EFAM_SPECIAL, SH_EK_CHIMERA,           -1.0, NULL, { 50.0, -0.8 } },
    { "enemy_1425_lrcmra_2",   SH_EFAM_SPECIAL, SH_EK_CHIMERA,           -1.0, NULL, { 50.0, -0.8 } },
    { "enemy_1430_lrrook",     SH_EFAM_SPECIAL, SH_EK_CHALICE,           -1.0, NULL, { 1.7, 0.05 } },
    { "enemy_1025_reveng",     SH_EFAM_SPECIAL, SH_EK_REVENG,            -1.0, NULL, { 0.5, 1.0 } },
    { "enemy_1021_bslime",     SH_EFAM_SPECIAL, SH_EK_BSLIME,            -1.0, NULL, { 4.0 } },
    { "enemy_1067_snslime",    SH_EFAM_SPECIAL, SH_EK_SNSLIME,           -1.0, NULL, { 2.0, 10.0 } },
    { "enemy_1069_icebrk_2",   SH_EFAM_SPECIAL, SH_EK_ICEBRK,            -1.0, NULL, { 3.0 } },
    { "enemy_1026_aghost",     SH_EFAM_SPECIAL, SH_EK_UNBLOCKABLE,       -1.0, NULL, {0} },
    { "enemy_1062_rager_2",    SH_EFAM_SPECIAL, SH_EK_RAGER,             -1.0, NULL, { 500.0 } },
    { "enemy_1183_mlasrt",     SH_EFAM_SPECIAL, SH_EK_MLASRT,            -1.0, NULL, { 0.35, 4.0, 1.5 } },
    { "enemy_1273_stmgun_2",   SH_EFAM_SPECIAL, SH_EK_STMGUN,            -1.0, NULL, { 25.0, 10.0, 0.55 } },
    { "enemy_1364_spnaxe_2",   SH_EFAM_SPECIAL, SH_EK_SPNAXE,            -1.0, "enemy_1367_dseed", { 2.0, 0.5, 1.0, 0.15, 0.1, 15.0 } },
    { "enemy_1367_dseed",      SH_EFAM_SPECIAL, SH_EK_DSEED,             -1.0, NULL, { 0.1 } },
    { "enemy_1501_demonk",     SH_EFAM_SPECIAL, SH_EK_MAX_TARGETS_2,     -1.0, NULL, { 2.0 } },
    { "enemy_10018_sgrobh",    SH_EFAM_SPECIAL, SH_EK_MAX_TARGETS_2,     -1.0, NULL, { 2.0 } },
    { "enemy_2001_duckmi",     SH_EFAM_SPECIAL, SH_EK_DUCK_RUN,          -1.0, NULL, { 4.0 } },
    { "enemy_2001_duckmi_2",   SH_EFAM_SPECIAL, SH_EK_DUCK_RUN,          -1.0, NULL, { 3.0 } },
    { "enemy_10159_mntrjn",    SH_EFAM_SPECIAL, SH_EK_PASSENGER_CAMEL,   -1.0, NULL, { 5.0, -0.2 } },
    { "enemy_2009_csaudc",     SH_EFAM_SPECIAL, SH_EK_EP_NEURAL,         -1.0, NULL, { 0.2 } },
    { "enemy_2010_csdcr",      SH_EFAM_SPECIAL, SH_EK_CSDCR,             -1.0, NULL, { 0.2, 20.0, 100.0, 10.0 } },
    { "enemy_10001_trslim",    SH_EFAM_SPECIAL, SH_EK_TRSLIM,            -1.0, NULL, { 10.0, 0.0, 1.5, 3.0 } },
    { "enemy_10027_vtsk",      SH_EFAM_SPECIAL, SH_EK_VTSK,              -1.0, NULL, { 8.0, 0.8, 15.0, 10.0, 3.0 } },
    { "enemy_10044_wintun",    SH_EFAM_SPECIAL, SH_EK_WINTUN,            -1.0, NULL, { 3.0, 2.8, 30.0, 100.0, 0.8 } },
    { "enemy_10045_parrot",    SH_EFAM_SPECIAL, SH_EK_PARROT,            -1.0, NULL, { 8.0, 5.0, 3.0 } },
    { "enemy_10087_hlchgr",    SH_EFAM_SPECIAL, SH_EK_HLCHGR,            -1.0, NULL, { 6.0, 0.2, 0.2, 5.0 } },
    { "enemy_10094_crstf",     SH_EFAM_SPECIAL, SH_EK_EP_NEURAL,         -1.0, NULL, { 0.15 } },
    { "enemy_10097_crshd",     SH_EFAM_SPECIAL, SH_EK_CRSHD,             -1.0, NULL, { 0.15, 0.8 } },
    { "enemy_10098_crhro",     SH_EFAM_SPECIAL, SH_EK_CRHRO,             -1.0, NULL, { 0.15, 3.0, 0.0 } },
    { "enemy_10099_crvln",     SH_EFAM_SPECIAL, SH_EK_EP_NEURAL,         -1.0, NULL, { 0.15 } },
    { "enemy_10116_ymgtop",    SH_EFAM_SPECIAL, SH_EK_YMGTOP,            -1.0, NULL, { 60.0, 10.0, 60.0, 1.0, 1.0, 1.2 } },
    { "enemy_10118_ymgprc",    SH_EFAM_SPECIAL, SH_EK_YMGPRC,            -1.0, NULL, { 4.0, 1.5 } },
    { "enemy_10127_rkmbst_2",  SH_EFAM_SPECIAL, SH_EK_RKMBST,            -1.0, NULL, { 0.5, 100.0, 0.05 } },
    { "enemy_10156_mncrer",    SH_EFAM_SPECIAL, SH_EK_MNCRER,            -1.0, NULL, { 1.2, 5.0 } },
    { "enemy_10162_mnctpt",    SH_EFAM_SPECIAL, SH_EK_MNCTPT,            -1.0, NULL, { 3.0, 0.3, 1.5 } },

    /* -------------------- 8. BOUNTY LEADERS (29) -------------------- */
    { "enemy_1050_lslime",     SH_EFAM_LEADER, SH_EK_POMPEII,  -1.0, NULL, { 0.5, 40.0, 20.0, 0.33, 10.0, 1000.0 } },
    { "enemy_1500_skulsr",     SH_EFAM_LEADER, SH_EK_SKULSR,   -1.0, NULL, { 0.5, 0.5, 0.5 } },
    { "enemy_1502_crowns",     SH_EFAM_LEADER, SH_EK_CROWNS,   -1.0, NULL, { 15.0, 15.0, 1.5 } },
    { "enemy_1504_cqbw",       SH_EFAM_LEADER, SH_EK_CQBW,     -1.0, NULL, { 20.0, 9.0, 1.8, 2.5 } },
    { "enemy_1509_mousek",     SH_EFAM_LEADER, SH_EK_MOUSEK,   -1.0, NULL, { 4667.0, 3000.0, 0.5, 1.5, 800.0, 70.0 } },
    { "enemy_1511_mdrock",     SH_EFAM_LEADER, SH_EK_MDROCK,   -1.0, NULL, { 5500.0, 0.5, 50.0, 0.6, 17.0, 17.0 } },
    { "enemy_1513_dekght",     SH_EFAM_LEADER, SH_EK_DEKGHT,   -1.0, NULL, { 22.0, 22.0, 4.0, 3.0, 0.8, 100.0 } },
    { "enemy_1513_dekght_2",   SH_EFAM_LEADER, SH_EK_DEKGHT_2, -1.0, NULL, { 22.0, 22.0, 2.5, 1.6, 0.8, 100.0 } },
    { "enemy_1539_reid",       SH_EFAM_LEADER, SH_EK_REID,     -1.0, NULL, { 1.8, 5.0, 0.5, 5.0, 4.5, 2.0 } },
    { "enemy_2003_rockman",    SH_EFAM_LEADER, SH_EK_ROCKMAN,  -1.0, NULL, { 13.0, 13.0, 0.7, 25.0, 2.5 } },
    { "enemy_2004_balloon",    SH_EFAM_LEADER, SH_EK_BALLOON,  -1.0, NULL, { 25.0, 1.0, 7.0, 0.5 } },
    { "enemy_2005_axetro",     SH_EFAM_LEADER, SH_EK_AXETRO,   -1.0, NULL, { 0.07, 5.0, 28.0, 4.0 } },
    { "enemy_2008_flking",     SH_EFAM_LEADER, SH_EK_FLKING,   -1.0, NULL, { 0.4, 30.0, 10.0, 0.1 } },
    { "enemy_2048_smgrd",      SH_EFAM_LEADER, SH_EK_SMGRD,    -1.0, NULL, { -50.0, 2.5 } },
    { "enemy_2050_smsha",      SH_EFAM_LEADER, SH_EK_SMSHA,    -1.0, NULL, { 4.5, 3.0, 0.85, 1.6, 15.0, 15.0 } },
    { "enemy_2052_smgia",      SH_EFAM_LEADER, SH_EK_SMGIA,    -1.0, NULL, { 3.0, 15.0, 10.0, 2.0 } },
    { "enemy_1512_mcmstr",     SH_EFAM_LEADER, SH_EK_MCMSTR,   -1.0, NULL, { 3.0, 10.0, 1.5, 16.0, 0.7, 1300.0 } },
    { "enemy_1516_jakill",     SH_EFAM_LEADER, SH_EK_JAKILL,   -1.0, NULL, { 4.0, 50.0, 700.0, 1000.0, -1.5, 0.3 } },
    { "enemy_1517_xi",         SH_EFAM_LEADER, SH_EK_XI,       -1.0, NULL, { 5.0, 10.0, 0.05, 30.0, 15.0, 70.0 } },
    { "enemy_1525_blkswb",     SH_EFAM_LEADER, SH_EK_BLKSWB,   -1.0, NULL, { 0.2, 0.4, 5.0, 10.0, 0.25, 2.8 } },
    { "enemy_1535_wlfmster",   SH_EFAM_LEADER, SH_EK_WLFMSTER, -1.0, NULL, { 0.3, 40.0, 10.0, 0.5, -1.5, 55.0 } },
    { "enemy_10081_mpplai",    SH_EFAM_LEADER, SH_EK_MPPLAI,   -1.0, NULL, { 4.0, 4.0, 1.0 } },
    { "enemy_10144_xdelk_2",   SH_EFAM_LEADER, SH_EK_XDELK,    -1.0, NULL, { 20.0, 0.0, 8.0, 1.0, 5.0 } },
    { "enemy_2085_skzjxd",     SH_EFAM_LEADER, SH_EK_YUANZAI,  -1.0, NULL, { 0.8 } },
    { "enemy_2085_skzjxd_2",   SH_EFAM_LEADER, SH_EK_YUANZAI,  -1.0, NULL, { 0.8 } },
    { "enemy_1328_cbjedi",     SH_EFAM_LEADER, SH_EK_CBJEDI,   -1.0, NULL, { 400.0, 0.066 } },
    { "enemy_10112_ymgds",     SH_EFAM_LEADER, SH_EK_YMGDS,    -1.0, NULL, { 3.0 } },
    { "enemy_10138_xdsnow",    SH_EFAM_LEADER, SH_EK_XDSNOW,   -1.0, NULL, { 5000.0 } },
    { "enemy_10141_xdpeng_2",  SH_EFAM_LEADER, SH_EK_XDPENG,   -1.0, NULL, { 2.0 } },

    /* -------------------- 9. OFFICIAL BOSSES & PARTS (22) -------------------- */
    { "enemy_9013_acstmk",     SH_EFAM_BOSS, SH_EK_BOSS_HELM,        -1.0, "enemy_1005_yokai", { 0.2, 0.5, 25.0, 20.0, 50.0, 0.0 } },
    { "enemy_9013_acstmk_2",   SH_EFAM_BOSS, SH_EK_BOSS_HELM,        -1.0, "enemy_1005_yokai", { 0.2, 0.5, 25.0, 20.0, 50.0, 10.0 } },
    { "enemy_9014_acstma",     SH_EFAM_BOSS, SH_EK_BOSS_BLADE,       -1.0, NULL, { 1.0, 80.0, 25.0, 15.0, 10.0, 1.3 } },
    { "enemy_9015_acstmb",     SH_EFAM_BOSS, SH_EK_BOSS_BLADE,       -1.0, NULL, { 1.5, 80.0, 55.0, 15.0, 10.0, 1.3 } },
    { "enemy_9016_acstmr",     SH_EFAM_BOSS, SH_EK_BOSS_SHELL,       -1.0, NULL, { 10.0, 400.0 } },
    { "enemy_9017_achunt",     SH_EFAM_BOSS, SH_EK_BOSS_GUN,         -1.0, NULL, { 0.4, 80.0, 5.0, 1.2, 15.0, 0.0 } },
    { "enemy_9017_achunt_2",   SH_EFAM_BOSS, SH_EK_BOSS_GUN,         -1.0, NULL, { 0.4, 80.0, 5.0, 1.5, 15.0, 0.2 } },
    { "enemy_9018_actrpa",     SH_EFAM_BOSS, SH_EK_BOSS_SPRING_ARTS, -1.0, NULL, { 0.005, 0.2, 0.05, 25.0, 0.1 } },
    { "enemy_9019_actrpb",     SH_EFAM_BOSS, SH_EK_BOSS_SPRING_ELEM, -1.0, NULL, { 0.1, 25.0, 5.0, 4.0, 0.1 } },
    { "enemy_9020_actrpc",     SH_EFAM_BOSS, SH_EK_BOSS_SPRING_HITS, -1.0, NULL, { 5.0, 25.0, 3.0, 0.5 } },
    { "enemy_9021_acduml",     SH_EFAM_BOSS, SH_EK_BOSS_PIPE,        -1.0, "enemy_9023_acdums", { 40.0, 20.0, 0.5, 0.1, 50.0, 40.0 } },
    { "enemy_9021_acduml_2",   SH_EFAM_BOSS, SH_EK_BOSS_PIPE,        -1.0, "enemy_9023_acdums", { 40.0, 20.0, 0.5, 0.1, 50.0, 40.0 } },
    { "enemy_9022_acdumm",     SH_EFAM_BOSS, SH_EK_BOSS_STRING,      -1.0, "enemy_9023_acdums", { 40.0, 20.0, 0.5, 25.0, 12.0, 1.6 } },
    { "enemy_9023_acdums",     SH_EFAM_BOSS, SH_EK_BOSS_ECHO,        -1.0, NULL, { 10.0, 50.0, 0.5, 0.2, 0.1, 0.1 } },
    { "enemy_1521_dslily",     SH_EFAM_BOSS, SH_EK_BOSS_QUINTUS,     -1.0, NULL, { 0.2, 0.33, 75.0, 200.0, 0.4, 0.7 } },
    { "enemy_2016_csphtm",     SH_EFAM_BOSS, SH_EK_BOSS_LUCIEN,      -1.0, "enemy_2017_csphts", { 0.4, 0.4, 0.2, 10.0, 5.0, 15.0 } },
    { "enemy_2017_csphts",     SH_EFAM_BOSS, SH_EK_BOSS_PHANTOM,     -1.0, NULL, { 0.4, 0.4, 0.2, 10.0, 5.0 } },
    { "enemy_9032_aclionk",    SH_EFAM_BOSS, SH_EK_BOSS_LION,        -1.0, NULL, { 0.5, 1.0, 45.0, 25.0, 2.0, 5000.0 } },
    { "enemy_10028_vtswd",     SH_EFAM_BOSS, SH_EK_BOSS_EQUIP,       -1.0, NULL, {0} },
    { "enemy_10029_vtshld",    SH_EFAM_BOSS, SH_EK_BOSS_EQUIP,       -1.0, NULL, {0} },
    { "enemy_10030_vtwand",    SH_EFAM_BOSS, SH_EK_BOSS_EQUIP,       -1.0, NULL, { 3.0 } },
    { "enemy_9033_acdeer",     SH_EFAM_BOSS, SH_EK_BOSS_DEER,        -1.0, NULL, { 0.6, 2.0, 60.0, 40.0, 600.0, 30.0 } },

    /* -------------------- 10. REGULATION ENEMIES (61) -------------------- */
    { "enemy_1406_chghmr",     SH_EFAM_REGULATION, SH_EK_REG_CHGHMR,          -1.0, NULL, { 2.5, 0.8 } },
    { "enemy_1375_ltnclr",     SH_EFAM_REGULATION, SH_EK_REG_LTNCLR,          -1.0, NULL, { 30.0, 30.0, 10.0 } },
    { "enemy_1375_ltnclr_2",   SH_EFAM_REGULATION, SH_EK_REG_LTNCLR,          -1.0, NULL, { 30.0, 30.0, 10.0 } },
    { "enemy_1385_winbom",     SH_EFAM_REGULATION, SH_EK_REG_WINBOM,          -1.0, NULL, { 3.0, 4.0, 1.0, 10.0 } },
    { "enemy_1385_winbom_2",   SH_EFAM_REGULATION, SH_EK_REG_WINBOM,          -1.0, NULL, { 3.0, 4.0, 1.0, 10.0 } },
    { "enemy_1388_wingnt",     SH_EFAM_REGULATION, SH_EK_REG_WINGNT,          -1.0, NULL, { 1.5, 2.5 } },
    { "enemy_1388_wingnt_2",   SH_EFAM_REGULATION, SH_EK_REG_WINGNT,          -1.0, NULL, { 1.5, 2.5 } },
    { "enemy_1191_krgrg",      SH_EFAM_REGULATION, SH_EK_REG_KRGRG,           -1.0, NULL, { 1.3, 5.0, 5.0, 80.0, 0.066 } },
    { "enemy_1191_krgrg_2",    SH_EFAM_REGULATION, SH_EK_REG_KRGRG,           -1.0, NULL, { 1.5, 5.0, 5.0, 50.0, 0.066 } },
    { "enemy_1064_snsbr",      SH_EFAM_REGULATION, SH_EK_REG_SNSBR,           -1.0, NULL, { 1.5 } },
    { "enemy_1067_snslime_2",  SH_EFAM_REGULATION, SH_EK_SNSLIME,             -1.0, NULL, { 2.0, 10.0 } },
    { "enemy_1219_mtrbty",     SH_EFAM_REGULATION, SH_EK_REG_MTRBTY,          -1.0, NULL, { 1.5, 15.0, -1.0, 5000.0 } },
    { "enemy_1409_bdguad_2",   SH_EFAM_REGULATION, SH_EK_REG_BDGUAD,          -1.0, NULL, { 0.4, 10.0, 2.0, 1.1, 2.0, 0.5 } },
    { "enemy_1429_lrwzrd",     SH_EFAM_REGULATION, SH_EK_REG_LRWZRD,          -1.0, NULL, { 15.0, 0.25, 0.4, 0.4 } },
    { "enemy_1429_lrwzrd_2",   SH_EFAM_REGULATION, SH_EK_REG_LRWZRD,          -1.0, NULL, { 15.0, 0.4, 0.5, 2.0 } },
    { "enemy_1431_lrmzrd",     SH_EFAM_REGULATION, SH_EK_REG_LRMZRD,          -1.0, NULL, { 15.0, 1.0, 3.0 } },
    { "enemy_1431_lrmzrd_2",   SH_EFAM_REGULATION, SH_EK_REG_LRMZRD,          -1.0, NULL, { 15.0, 1.2, 3.0 } },
    { "enemy_9040_accrit",     SH_EFAM_REGULATION, SH_EK_REG_ACCRIT,          -1.0, NULL, { 2.0, 5.0 } },
    { "enemy_1220_dzoms",      SH_EFAM_REGULATION, SH_EK_REG_REBORN_CREATION, -1.0, NULL, { 0.9, 1.0, 6.0 } },
    { "enemy_1220_dzoms_2",    SH_EFAM_REGULATION, SH_EK_REG_REBORN_CREATION, -1.0, NULL, { 0.9, 1.0, 6.0 } },
    { "enemy_1221_dzomg",      SH_EFAM_REGULATION, SH_EK_REG_REBORN_CREATION, -1.0, NULL, { 0.9, 1.0, 6.0 } },
    { "enemy_1221_dzomg_2",    SH_EFAM_REGULATION, SH_EK_REG_REBORN_CREATION, -1.0, NULL, { 0.9, 1.0, 6.0 } },
    { "enemy_1222_dpvt",       SH_EFAM_REGULATION, SH_EK_REG_DEATHRATTLE,     -1.0, "enemy_1220_dzoms",   { 1.0 } },
    { "enemy_1222_dpvt_2",     SH_EFAM_REGULATION, SH_EK_REG_DEATHRATTLE,     -1.0, "enemy_1220_dzoms_2", { 1.0 } },
    { "enemy_1223_dmech",      SH_EFAM_REGULATION, SH_EK_REG_DEATHRATTLE,     -1.0, "enemy_1220_dzoms",   { 1.0 } },
    { "enemy_1223_dmech_2",    SH_EFAM_REGULATION, SH_EK_REG_DEATHRATTLE,     -1.0, "enemy_1220_dzoms_2", { 1.0 } },
    { "enemy_1361_dthrow",     SH_EFAM_REGULATION, SH_EK_REG_DTHROW,          -1.0, "enemy_1220_dzoms",   { 4.0, 1.1, 1.0 } },
    { "enemy_1361_dthrow_2",   SH_EFAM_REGULATION, SH_EK_REG_DTHROW,          -1.0, "enemy_1220_dzoms_2", { 4.0, 1.1, 1.0 } },
    { "enemy_1363_spnshd_2",   SH_EFAM_REGULATION, SH_EK_REG_SPNSHD,          -1.0, "enemy_1367_dseed",   { 2.0, -40.0, 5.0 } },
    { "enemy_1360_dfello",     SH_EFAM_REGULATION, SH_EK_REG_DFELLO,          -1.0, "enemy_1367_dseed",   { 0.2, 1.0, 2.2, 1.0 } },
    { "enemy_1224_dsuply",     SH_EFAM_REGULATION, SH_EK_REG_DSUPLY,          -1.0, NULL, { 0.1, 5.0, 0.1 } },
    { "enemy_1224_dsuply_2",   SH_EFAM_REGULATION, SH_EK_REG_DSUPLY,          -1.0, NULL, { 0.1, 5.0, 0.1 } },
    { "enemy_1403_gunsho",     SH_EFAM_REGULATION, SH_EK_REG_GUNSHO,          -1.0, NULL, { 5.0, 2.0 } },
    { "enemy_1403_gunsho_2",   SH_EFAM_REGULATION, SH_EK_REG_GUNSHO,          -1.0, NULL, { 5.0, 2.0 } },
    { "enemy_1405_boomer_2",   SH_EFAM_REGULATION, SH_EK_REG_BOOMER,          -1.0, NULL, { 2.0, 1.1, 0.7, -2.0 } },
    { "enemy_1309_mhboar_2",   SH_EFAM_REGULATION, SH_EK_REG_MHBOAR,          -1.0, NULL, { 0.333, 0.333, 35.0, 3.0, 600.0, 800.0 } },
    { "enemy_10163_mnctur_2",  SH_EFAM_REGULATION, SH_EK_REG_MNCTUR,          -1.0, NULL, { 10.0, 5.0, 2.0 } },
    { "enemy_1436_dsdivi",     SH_EFAM_REGULATION, SH_EK_REG_DSDIVI,          -1.0, "enemy_1436_dsdivi",   { 0.5, 0.3 } },
    { "enemy_1436_dsdivi_2",   SH_EFAM_REGULATION, SH_EK_REG_DSDIVI,          -1.0, "enemy_1436_dsdivi_2", { 0.5, 0.3 } },
    { "enemy_1226_dklord",     SH_EFAM_REGULATION, SH_EK_REG_DKLORD,          -1.0, "enemy_1221_dzomg",    { 1.0, 0.15, 6.0 } },
    { "enemy_1226_dklord_2",   SH_EFAM_REGULATION, SH_EK_REG_DKLORD,          -1.0, "enemy_1221_dzomg_2",  { 1.0, 0.25, 6.0 } },
    { "enemy_1362_dfat",       SH_EFAM_REGULATION, SH_EK_REG_DFAT,            -1.0, "enemy_1221_dzomg",    { 4.0, 4.0 } },
    { "enemy_1362_dfat_2",     SH_EFAM_REGULATION, SH_EK_REG_DFAT,            -1.0, "enemy_1221_dzomg_2",  { 4.0, 4.0 } },
    { "enemy_1225_dkmage",     SH_EFAM_REGULATION, SH_EK_REG_DKMAGE,          -1.0, "enemy_1221_dzomg",    { 0.3, 4.0, 0.85, 1.6, 1.0 } },
    { "enemy_1225_dkmage_2",   SH_EFAM_REGULATION, SH_EK_REG_DKMAGE,          -1.0, "enemy_1221_dzomg_2",  { 0.3, 4.0, 0.85, 1.6, 1.0 } },
    { "enemy_1437_dsfull",     SH_EFAM_REGULATION, SH_EK_REG_DSFULL,          -1.0, "enemy_1433_dsbasi",   { 0.2, 0.5, 2.0, 1.0, 0.0 } },
    { "enemy_1437_dsfull_2",   SH_EFAM_REGULATION, SH_EK_REG_DSFULL,          -1.0, "enemy_1433_dsbasi_2", { 0.2, 0.7, 2.0, 1.0, 1.0 } },
    { "enemy_1104_lfkght_3",   SH_EFAM_REGULATION, SH_EK_REG_LFKGHT,          -1.0, NULL, { 5.0, 10.0, 10.0, -0.5, 25.0 } },
    { "enemy_1104_lfkght",     SH_EFAM_REGULATION, SH_EK_REG_LFKGHT,          -1.0, NULL, { 5.0, 25.0, 25.0, -0.5, 25.0 } },
    { "enemy_1103_wdkght_2",   SH_EFAM_REGULATION, SH_EK_REG_WDKGHT,          -1.0, NULL, { 0.1, 5.0, 10.0 } },
    { "enemy_1133_harchn",     SH_EFAM_REGULATION, SH_EK_REG_HARCHN,          -1.0, "enemy_1137_plasm", { 4.0, 0.2, 5.0, 5.0, 1.0 } },
    { "enemy_1133_harchn_2",   SH_EFAM_REGULATION, SH_EK_REG_HARCHN,          -1.0, "enemy_1138_tumor", { 4.0, 0.2, 5.0, 5.0, 1.0 } },
    { "enemy_1131_sbeast",     SH_EFAM_REGULATION, SH_EK_REG_HARCHN,          -1.0, "enemy_1137_plasm", { 2.0, 0.2, 0.0, 0.0, 0.0 } },
    { "enemy_1131_sbeast_2",   SH_EFAM_REGULATION, SH_EK_REG_HARCHN,          -1.0, "enemy_1138_tumor", { 2.0, 0.2, 0.0, 0.0, 0.0 } },
    { "enemy_1132_sarchn",     SH_EFAM_REGULATION, SH_EK_REG_HARCHN,          -1.0, "enemy_1137_plasm", { 3.0, 0.2, 0.0, 0.0, 0.0 } },
    { "enemy_1132_sarchn_2",   SH_EFAM_REGULATION, SH_EK_REG_HARCHN,          -1.0, "enemy_1138_tumor", { 3.0, 0.2, 0.0, 0.0, 0.0 } },
    { "enemy_9030_acpara",     SH_EFAM_REGULATION, SH_EK_REG_ACPARA,          -1.0, "enemy_1221_dzomg", { 1.5 } },
    { "enemy_9034_acblk",      SH_EFAM_REGULATION, SH_EK_REG_ACBLK,           -1.0, NULL, { 1.8, -1.0 } },
    { "enemy_9039_acrefm",     SH_EFAM_REGULATION, SH_EK_REG_ACREFM,          -1.0, NULL, { 70.0, -50.0, 3.0 } },
    { "enemy_9031_acrefd",     SH_EFAM_REGULATION, SH_EK_REG_ACREFD,          -1.0, NULL, { 70.0, 1.2, 10.0 } },
    { "enemy_9038_achest",     SH_EFAM_REGULATION, SH_EK_REG_ACHEST,          -1.0, NULL, {0} },

    /* -------------------- 11. REGULATION BOSSES & PARTS (11) -------------------- */
    { "enemy_9029_acfnc",      SH_EFAM_REGULATION_BOSS, SH_EK_REGBOSS_MECH,   -1.0, "enemy_9028_acfncb", { 0.5, 0.5, 0.0, 0.8, 25.0, 0.0 } },
    { "enemy_9029_acfnc_2",    SH_EFAM_REGULATION_BOSS, SH_EK_REGBOSS_MECH,   -1.0, "enemy_9028_acfncb", { 0.0, 0.5, 2.0, 0.8, 45.0, 1.0 } },
    { "enemy_9028_acfncb",     SH_EFAM_REGULATION_BOSS, SH_EK_REGBOSS_GEAR,   -1.0, NULL, { 2.0 } },
    { "enemy_9027_acfnca",     SH_EFAM_REGULATION_BOSS, SH_EK_REGBOSS_ARMOR,  -1.0, NULL, { 5.0, 500.0, 0.05, 0.5, 5.0, -100.0 } },
    { "enemy_9035_acspider",   SH_EFAM_REGULATION_BOSS, SH_EK_REGBOSS_SPIDER, -1.0, "enemy_9036_acweb",  { 3.0, 6.0, 0.25, 0.5, 0.0, 0.0 } },
    { "enemy_9035_acspider_2", SH_EFAM_REGULATION_BOSS, SH_EK_REGBOSS_SPIDER, -1.0, "enemy_9036_acweb",  { 4.0, 8.0, 0.25, 0.8, 50.0, 5.0 } },
    { "enemy_9036_acweb",      SH_EFAM_REGULATION_BOSS, SH_EK_REGBOSS_WEB,    -1.0, NULL, { 25.0, 0.04, 1.0 } },
    { "enemy_9037_aceel",      SH_EFAM_REGULATION_BOSS, SH_EK_REGBOSS_EEL,    -1.0, NULL, { 0.4, 0.0, 0.4, 1.5, 0.0, 24.0 } },
    { "enemy_9037_aceel_2",    SH_EFAM_REGULATION_BOSS, SH_EK_REGBOSS_EEL,    -1.0, NULL, { 0.4, 0.75, 0.7, 1.75, 30.0, 24.0 } },
    { "enemy_2124_dyjsfg",     SH_EFAM_REGULATION_BOSS, SH_EK_REGBOSS_BEAST,  -1.0, "enemy_2123_dyjsww", { 0.35, 0.9, 1.6, 1.0, 2.5, 2.0 } },
    { "enemy_2123_dyjsww",     SH_EFAM_REGULATION_BOSS, SH_EK_REGBOSS_TAIL,   -1.0, NULL, { 1.5, 0.2, 20.0, 0.5, 1.0, 500.0 } },

    /* -------------------- 12. ENEMY-SIDE DEVICES (1) -------------------- */
    { "trap_196_cnnon",        SH_EFAM_DEVICE, SH_EK_SALT_CANNON, -1.0, NULL, {0} },

    /* -------------------- 13. STATS_ONLY (38) -------------------- */
    { "enemy_1000_gopro_2",    SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1001_bigbo",      SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1005_yokai",      SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1005_yokai_2",    SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1005_yokai_3",    SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1006_shield",     SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1006_shield_2",   SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1006_shield_3",   SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1007_slime",      SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1010_demon",      SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1010_demon_2",    SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1041_lazerd",     SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1041_lazerd_2",   SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1043_zomsbr",     SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1061_zomshd",     SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1046_agent",      SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1071_dftman",     SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1092_mdgint",     SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1251_lysyta",     SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1251_lysyta_2",   SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1252_lysytb_2",   SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1254_lypa_2",     SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1325_cbgpro",     SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1325_cbgpro_2",   SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1381_winman",     SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1381_winman_2",   SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1387_winshd",     SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1415_mmkabi_2",   SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1433_dsbasi",     SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1433_dsbasi_2",   SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_1438_dspred",     SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_2002_bearmi",     SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_2002_bearmi_2",   SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_9012_acloon",     SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_10040_cnvbln",    SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_10043_sailor",    SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_10073_mpcar",     SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
    { "enemy_10124_uashld_2",  SH_EFAM_STATS_ONLY, SH_EK_STATS_ONLY, -1.0, NULL, {0} },
};

static const int32_t k_registry_count = (int32_t)(sizeof(k_registry) / sizeof(k_registry[0]));

/* Thread-safe lazily built O(1) open-addressed FNV-1a lookup table */
static int16_t g_reg_ht[SH_EF_HT_SIZE];
static atomic_int g_reg_ht_state = 0; /* 0 = uninit, 1 = building, 2 = ready */

static void ensure_registry_ht(void) {
    if (atomic_load_explicit(&g_reg_ht_state, memory_order_acquire) == 2) return;
    int expected = 0;
    if (atomic_compare_exchange_strong(&g_reg_ht_state, &expected, 1)) {
        for (int32_t i = 0; i < SH_EF_HT_SIZE; i++) g_reg_ht[i] = -1;
        for (int32_t i = 0; i < k_registry_count; i++) {
            uint32_t h = sh_key_hash(k_registry[i].id) & (SH_EF_HT_SIZE - 1u);
            while (g_reg_ht[h] >= 0) h = (h + 1u) & (SH_EF_HT_SIZE - 1u);
            g_reg_ht[h] = (int16_t)i;
        }
        atomic_store_explicit(&g_reg_ht_state, 2, memory_order_release);
    } else {
        while (atomic_load_explicit(&g_reg_ht_state, memory_order_acquire) != 2) {
            /* spin briefly while initializer thread finishes */
        }
    }
}

int32_t sh_enemies_full_lookup_handler(const char *enemy_id) {
    if (!enemy_id || !enemy_id[0]) return -1;
    ensure_registry_ht();
    uint32_t h = sh_key_hash(enemy_id) & (SH_EF_HT_SIZE - 1u);
    for (int32_t probe = 0; probe < SH_EF_HT_SIZE; probe++) {
        int16_t idx = g_reg_ht[h];
        if (idx < 0) return -1;
        if (strcmp(k_registry[idx].id, enemy_id) == 0) return (int32_t)idx;
        h = (h + 1u) & (SH_EF_HT_SIZE - 1u);
    }
    return -1;
}

bool sh_enemies_full_has_handler(const char *enemy_id) {
    return sh_enemies_full_lookup_handler(enemy_id) >= 0;
}

int32_t sh_enemies_full_registered_count(void) {
    return k_registry_count;
}

int32_t sh_enemies_full_active_kit_count(void) {
    int32_t n = 0;
    for (int32_t i = 0; i < k_registry_count; i++) {
        if (k_registry[i].kind != SH_EK_STATS_ONLY) n++;
    }
    return n;
}

int32_t sh_enemies_full_boss_count(void) {
    int32_t n = 0;
    for (int32_t i = 0; i < k_registry_count; i++) {
        if (k_registry[i].family == SH_EFAM_BOSS ||
            k_registry[i].family == SH_EFAM_REGULATION_BOSS) {
            n++;
        }
    }
    return n;
}

const char *sh_enemies_full_handler_id(int32_t handler_idx) {
    if (handler_idx < 0 || handler_idx >= k_registry_count) return NULL;
    return k_registry[handler_idx].id;
}

ShEnemyFamily sh_enemies_full_handler_family(int32_t handler_idx) {
    if (handler_idx < 0 || handler_idx >= k_registry_count) return SH_EFAM_NONE;
    return k_registry[handler_idx].family;
}

ShEnemyHandlerKind sh_enemies_full_handler_kind(int32_t handler_idx) {
    if (handler_idx < 0 || handler_idx >= k_registry_count) return SH_EK_NONE;
    return k_registry[handler_idx].kind;
}

bool sh_enemies_full_is_boss_key(const char *enemy_id) {
    int32_t idx = sh_enemies_full_lookup_handler(enemy_id);
    if (idx < 0) return false;
    return k_registry[idx].family == SH_EFAM_BOSS ||
           k_registry[idx].family == SH_EFAM_REGULATION_BOSS;
}

bool sh_enemies_full_is_self_bound(const char *enemy_id) {
    if (!enemy_id) return false;
    return strcmp(enemy_id, "enemy_9013_acstmk") == 0 ||
           strcmp(enemy_id, "enemy_9013_acstmk_2") == 0 ||
           strcmp(enemy_id, "enemy_9021_acduml") == 0 ||
           strcmp(enemy_id, "enemy_9021_acduml_2") == 0 ||
           strcmp(enemy_id, "enemy_1521_dslily") == 0 ||
           strcmp(enemy_id, "enemy_9032_aclionk") == 0 ||
           strcmp(enemy_id, "enemy_9033_acdeer") == 0;
}

bool sh_enemies_full_is_hover_key(const char *enemy_id) {
    if (!enemy_id) return false;
    return strcmp(enemy_id, "enemy_2025_syufo") == 0 ||
           strcmp(enemy_id, "enemy_10045_parrot") == 0;
}

double sh_enemies_full_stealth_restore_for(const char *enemy_id) {
    int32_t idx = sh_enemies_full_lookup_handler(enemy_id);
    if (idx >= 0 && k_registry[idx].stealth_restore >= 0.0) {
        return k_registry[idx].stealth_restore;
    }
    return SH_STEALTH_RESTORE;
}

/* Helper to read numeric BB from ShDataStore if available, else fallback */
static double enemy_bb(const ShEnemyFullCtx *ctx, const ShUnit *e, const char *key, double fallback) {
    if (!ctx || !ctx->ds || !e || !key) return fallback;
    if (e->def_id >= 0 && e->def_id < ctx->ds->enemy_count) {
        const ShEnemyDef *ed = &ctx->ds->enemies[e->def_id];
        return sh_data_bb_get(ed->bb, ed->bb_count, key, fallback);
    }
    return fallback;
}

static inline const ShEnemyRegEntry *ext_reg(const ShEnemyExtState *ext) {
    if (!ext || ext->handler_idx < 0 || ext->handler_idx >= k_registry_count) return NULL;
    return &k_registry[ext->handler_idx];
}

static inline ShEnemySkillSlot *add_skill_slot(ShEnemyExtState *ext, uint8_t sub_id,
                                               double cd, double icd, double clip,
                                               int32_t priority, uint8_t flags, double sp_cost) {
    if (!ext || ext->skill_count >= SH_ENEMY_FULL_MAX_SKILLS) return NULL;
    ShEnemySkillSlot *sk = &ext->skills[ext->skill_count++];
    memset(sk, 0, sizeof(*sk));
    sk->enabled = true;
    sk->sub_id = sub_id;
    sk->cd = cd;
    sk->icd = icd;
    sk->left = icd;
    sk->clip = clip;
    sk->priority = priority;
    sk->flags = flags;
    sk->sp_cost = sp_cost;
    ext->has_tick = true;
    if ((flags & SH_ESK_FLAG_ATK_TURN) && (flags & SH_ESK_FLAG_OWN_TURN)) {
        ext->own_turn = true;
    }
    return sk;
}

/* =========================================================================
 * Shared Complex Mechanic Helpers
 * ========================================================================= */

static void add_pollution_zone(ShEnemyFullCtx *ctx, int32_t src_slot, int32_t src_id,
                               double x, double y, double r, double life,
                               double dmg_low, double dmg_high) {
    if (!ctx || !(life > 0.0)) return;
    ShEnemyZone *z = alloc_zone(ctx);
    if (!z) return;
    z->kind = SH_EZONE_POLLUTION;
    z->dmg_type = SH_DMG_TRUE;
    z->ignore_select = true;
    z->src_slot = src_slot;
    z->src_id = src_id;
    z->x = x;
    z->y = y;
    z->radius = r;
    z->life_left = life;
    z->interval = SH_EF_POLLUTION_INTERVAL;
    z->dmg_low = dmg_low;
    z->dmg_high = dmg_high;
}

static void add_damage_zone(ShEnemyFullCtx *ctx, int32_t src_slot, int32_t src_id,
                            double x, double y, double r, double life, double iv,
                            double amount, ShDmgType type, int8_t elem_id, double elem_amt,
                            bool no_air) {
    if (!ctx || !(life > 0.0) || !(iv > 0.0)) return;
    ShEnemyZone *z = alloc_zone(ctx);
    if (!z) return;
    z->kind = SH_EZONE_DAMAGE;
    z->dmg_type = (uint8_t)type;
    z->elem_id = elem_id;
    z->elem_amount = elem_amt;
    z->no_air = no_air;
    z->src_slot = src_slot;
    z->src_id = src_id;
    z->x = x;
    z->y = y;
    z->radius = r;
    z->life_left = life;
    z->interval = iv;
    z->dmg_low = amount;
    z->dmg_high = amount;
}

static void stun_blast_3x3(ShEnemyFullCtx *ctx, ShBattle *b, int32_t credit_slot, int32_t by_slot,
                           int32_t r0, int32_t c0, double stun_dur, double dot_dmg, double dot_dur) {
    ShUnit *by = valid_slot(b, by_slot) ? &b->units[by_slot] : NULL;
    int32_t targets[SH_MAX_ALLIES];
    int32_t n = collect_area_allies_tiles(b, by, r0, c0, true, 1, false, targets, SH_MAX_ALLIES);
    for (int32_t i = 0; i < n; i++) {
        int32_t aslot = targets[i];
        ShUnit *u = &b->units[aslot];
        if (stun_dur > 0.0) {
            sh_unit_apply_status_ex(b, u, SH_STATUS_STUN, stun_dur, 0.0, credit_slot, false, false);
        }
        if (dot_dmg > 0.0 && dot_dur > 0.0 && u->alive) {
            ShEnemyAllyDot *d = find_or_alloc_dot(ctx, aslot, u->deploy_seq,
                                                  SH_EDOT_SHELL_DOT, sh_key_hash("boss:shellDot"));
            if (d) {
                d->src_slot = credit_slot;
                d->src_id = valid_slot(b, credit_slot) ? b->units[credit_slot].id : 0;
                d->dmg_type = SH_DMG_PHYS;
                d->time_left = dot_dur;
                d->interval = 1.0;
                d->acc = 0.0;
                d->amount = dot_dmg;
            }
        }
    }
}

static void liberate_prisoner(ShEnemyFullCtx *ctx, ShBattle *b, int32_t eslot, bool free_all);

static void free_all_prisoners(ShEnemyFullCtx *ctx, ShBattle *b) {
    if (!ctx || !b) return;
    ctx->freed_all_prisoners = true;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t s = b->enemy_slots[i];
        ShEnemyExtState *ox = sh_enemies_full_get_ext(ctx, b, s);
        if (!ox) continue;
        if ((ox->kind == SH_EK_PRISONER || ox->kind == SH_EK_PRISONER_FREE_ALL) &&
            !(ox->flags & SH_EEXT_FLAG_FREED)) {
            liberate_prisoner(ctx, b, s, false);
        }
    }
}

static void liberate_prisoner(ShEnemyFullCtx *ctx, ShBattle *b, int32_t eslot, bool free_all) {
    ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, eslot);
    if (!ext || (ext->flags & SH_EEXT_FLAG_FREED)) return;
    ShUnit *e = &b->units[eslot];
    if (!e->alive) return;
    ext->flags |= SH_EEXT_FLAG_FREED;
    remove_buff_by_key(b, e, sh_key_hash("ab:confined"));
    const ShEnemyRegEntry *reg = ext_reg(ext);
    double atk_pct = enemy_bb(ctx, e, "liberty.atk", reg ? reg->p[3] : 0.5);
    double def_pen = enemy_bb(ctx, e, "liberty.def_penetrate", reg ? reg->p[4] : 0.0);
    double res_flat = enemy_bb(ctx, e, "liberty.magic_resistance", reg ? reg->p[5] : 0.0);
    double regen = enemy_bb(ctx, e, "liberty.hp_recovery_per_sec", 0.0);
    double add_v[SH_ADD_COUNT] = {0};
    uint32_t mask = 0;
    if (atk_pct != 0.0) { mask |= (1u << SH_ADD_ATK_PCT); add_v[SH_ADD_ATK_PCT] = atk_pct; }
    if (def_pen != 0.0) { mask |= (1u << SH_ADD_DEF_IGNORE_PCT); add_v[SH_ADD_DEF_IGNORE_PCT] = def_pen; }
    if (res_flat != 0.0) { mask |= (1u << SH_ADD_RES_FLAT); add_v[SH_ADD_RES_FLAT] = res_flat; }
    if (regen != 0.0) { mask |= (1u << SH_ADD_HP_REGEN); add_v[SH_ADD_HP_REGEN] = regen; }
    add_simple_buff(b, e, sh_key_hash("ab:liberty"), INFINITY, true, true, 0,
                    mask, add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
    sh_enemies_full_set_form(ctx, b, eslot, SH_EFORM_LIBERTY);
    if (free_all && !ctx->freed_all_prisoners) {
        ctx->freed_all_prisoners = true;
        free_all_prisoners(ctx, b);
    }
}

static void sync_reborn_blocker(ShEnemyFullCtx *ctx, ShBattle *b, int32_t ally_slot) {
    if (!ctx || !valid_slot(b, ally_slot)) return;
    ShUnit *u = &b->units[ally_slot];
    if (!u->alive || u->side != SH_SIDE_ALLY) return;
    int32_t total = 0;
    int32_t cap = 6;
    if (u->ally_idx >= 0 && b->ally_ranges) {
        int16_t *blk = b->ally_ranges[u->ally_idx].blocking;
        for (int32_t i = 0; i < u->blocking_count; i++) {
            int32_t es = blk[i];
            ShEnemyExtState *ox = sh_enemies_full_get_ext(ctx, b, es);
            if (!ox || !(ox->flags & SH_EEXT_FLAG_REBORN_CREATION)) continue;
            if (!b->units[es].alive || b->units[es].blocked_by != ally_slot) continue;
            int32_t step = (ox->i[0] > 0) ? ox->i[0] : 1;
            int32_t c = (ox->i[1] > 0) ? ox->i[1] : 6;
            total += step;
            if (c < cap) cap = c;
        }
    }
    if (total > cap) total = cap;
    uint32_t k = sh_key_hash("reg:rebornBlocker");
    if (total > 0) {
        double add_v[SH_ADD_COUNT] = {0};
        add_v[SH_ADD_BLOCK_CNT] = (double)total;
        add_simple_buff(b, u, k, INFINITY, true, false, 0,
                        (1u << SH_ADD_BLOCK_CNT), add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
    } else {
        remove_buff_by_key(b, u, k);
    }
}

static void set_echo_form(ShEnemyFullCtx *ctx, ShBattle *b, int32_t eslot, bool gold) {
    ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, eslot);
    if (!ext) return;
    ShUnit *e = &b->units[eslot];
    ext->i[0] = gold ? 1 : 0; /* 1 = gold, 0 = dark */
    ext->i[1] = 0;            /* strikes reset */
    sh_enemies_full_set_form(ctx, b, eslot, gold ? SH_EFORM_ECHO_GOLD : SH_EFORM_ECHO_DARK);
    double add_v[SH_ADD_COUNT] = {0};
    double mul_v[SH_MUL_COUNT] = {0};
    uint32_t am = 0, mm = 0;
    if (gold) {
        am = (1u << SH_ADD_ASPD);
        add_v[SH_ADD_ASPD] = enemy_bb(ctx, e, "1.attack_speed", 50.0);
    } else {
        am = (1u << SH_ADD_ATK_PCT);
        add_v[SH_ADD_ATK_PCT] = enemy_bb(ctx, e, "2.atk", 0.5);
        mm = (1u << SH_MUL_MOVE);
        mul_v[SH_MUL_MOVE] = 1.0 - enemy_bb(ctx, e, "2.move_speed", 0.2);
    }
    add_simple_buff(b, e, sh_key_hash("boss:echoForm"), INFINITY, true, true, 0,
                    am, add_v, mm, mul_v, SH_REFRESH_REPLACE, 1);
}

static void echo_on_hit(ShEnemyFullCtx *ctx, ShBattle *b, int32_t eslot) {
    ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, eslot);
    if (!ext) return;
    ShUnit *e = &b->units[eslot];
    /* Keep the pulse earned by the lethal hit too (matches JS echoHit) */
    if (ext->i[2] > 0) {
        ext->i[3]++; /* queued pulses */
        return;
    }
    ext->i[2] = 1;
    ext->i[3] = 1;
    int32_t guard = 0;
    while (ext->i[3] > 0 && guard++ < 32) {
        ext->i[3]--;
        double atk = sh_unit_stats_fast(b, e)->atk;
        double scale = enemy_bb(ctx, e, "3.atk_scale", 0.1);
        double ep_r = enemy_bb(ctx, e, "3.ep_damage_ratio", 0.1);
        int32_t targets[SH_MAX_ALLIES];
        int32_t n = collect_area_allies(b, e, e->x, e->y, SH_EF_ECHO_PULSE_RADIUS, false, targets, SH_MAX_ALLIES);
        for (int32_t i = 0; i < n; i++) {
            hurt_ally(b, eslot, targets[i], atk * scale, SH_DMG_ARTS, false);
            elem_ally(ctx, b, eslot, targets[i], SH_ELEM_APOPTOSIS, atk * ep_r);
        }
        bool gold = (ext->i[0] != 0);
        int32_t need = (int32_t)enemy_bb(ctx, e, gold ? "1.hit_times_to_switch" : "2.hit_times_to_switch", 10.0);
        ext->i[1]++;
        if (e->alive && need > 0 && ext->i[1] >= need) {
            set_echo_form(ctx, b, eslot, !gold);
        }
    }
    ext->i[2] = 0;
}

static void boss_aspd_floor(ShBattle *b, ShUnit *e, double extra) {
    if (!b || !e) return;
    const ShUnitBase *ub = sh_unit_base_ro(b, e);
    double def_aspd = (ub && ub->aspd > 1e-6) ? ub->aspd : 100.0;
    double target = (extra > SH_EF_ASPD_FLOOR) ? extra : SH_EF_ASPD_FLOOR;
    double add_v[SH_ADD_COUNT] = {0};
    add_v[SH_ADD_ASPD] = target - def_aspd;
    add_simple_buff(b, e, sh_key_hash("boss:aspd"), INFINITY, true, false, 0,
                    (1u << SH_ADD_ASPD), add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
}

static void finish_reborn(ShEnemyFullCtx *ctx, ShBattle *b, int32_t eslot) {
    ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, eslot);
    if (!ext || ext->phase != 1) return;
    ShUnit *e = &b->units[eslot];
    if (!e->alive) return;

    ext->phase = 2;
    ext->flags |= SH_EEXT_FLAG_REBORN_DONE;
    remove_buff_by_key(b, e, sh_key_hash("ab:reborn"));
    if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
        b->spawns[e->spawn_idx].profile.no_attack = ext->no_attack_saved;
    }

    double hp_ratio = (ext->f[0] > 0.0) ? ext->f[0] : 1.0;
    double inv_dur = ext->f[1];
    bool inv_untarget = false;

    switch ((ShEnemyHandlerKind)ext->kind) {
        case SH_EK_MCMSTR: {
            /* 大祭司 pilot ejects: noAttack, unblockable, faster, own DEF/RES, true HP loss/s */
            if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                b->spawns[e->spawn_idx].profile.no_attack = true;
            }
            const ShUnitBase *ub = sh_unit_base_ro(b, e);
            double spd = enemy_bb(ctx, e, "bird_run.move_speed", 0.7);
            double bdef = enemy_bb(ctx, e, "bird_run.def", 200.0);
            double bres = enemy_bb(ctx, e, "bird_run.magic_resistance", 30.0);
            double add_v[SH_ADD_COUNT] = {0};
            double mul_v[SH_MUL_COUNT] = {0};
            add_v[SH_ADD_DEF_FLAT] = bdef - (ub ? ub->def : 0.0);
            add_v[SH_ADD_RES_FLAT] = bres - (ub ? ub->res : 0.0);
            mul_v[SH_MUL_MOVE] = 1.0 + spd;
            add_simple_buff(b, e, sh_key_hash("ab:pilot"), INFINITY, true, true, SH_FLAG_UNBLOCKABLE,
                            (1u << SH_ADD_DEF_FLAT) | (1u << SH_ADD_RES_FLAT), add_v,
                            (1u << SH_MUL_MOVE), mul_v, SH_REFRESH_REPLACE, 1);
            ext->has_tick = true;
            break;
        }
        case SH_EK_JAKILL: {
            /* 杰斯顿杀手形态: melee physical */
            ext->atk_dmg_type_override = -1;
            ext->atk_count = 0;
            if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                b->spawns[e->spawn_idx].base.melee_apply = true;
                b->spawns[e->spawn_idx].profile.ranged = false;
                b->spawns[e->spawn_idx].profile.dmg_type = SH_DMG_PHYS;
                e->is_ranged_enemy = false;
            }
            remove_buff_by_key(b, e, sh_key_hash("ab:warden"));
            const ShUnitBase *ub = sh_unit_base_ro(b, e);
            double bat = (ub && ub->bat > 0.0) ? ub->bat : 1.0;
            double add_v[SH_ADD_COUNT] = {0};
            add_v[SH_ADD_DEF_FLAT] = enemy_bb(ctx, e, "enhance.def", 1000.0);
            add_v[SH_ADD_ATK_FLAT] = enemy_bb(ctx, e, "enhance.atk", 700.0);
            add_v[SH_ADD_BAT_PCT] = enemy_bb(ctx, e, "enhance.base_attack_time", -1.5) / bat;
            add_v[SH_ADD_MOVE_FLAT] = enemy_bb(ctx, e, "enhance.move_speed", 0.3);
            add_simple_buff(b, e, sh_key_hash("ab:killer"), INFINITY, true, true, 0,
                            (1u << SH_ADD_DEF_FLAT) | (1u << SH_ADD_ATK_FLAT) |
                            (1u << SH_ADD_BAT_PCT) | (1u << SH_ADD_MOVE_FLAT), add_v,
                            0, NULL, SH_REFRESH_REPLACE, 1);
            break;
        }
        case SH_EK_XI: {
            /* 自在第二形态: ATK +5%, double hit, untargetable invuln 10s (#510) */
            inv_untarget = true;
            double add_v[SH_ADD_COUNT] = {0};
            add_v[SH_ADD_ATK_PCT] = enemy_bb(ctx, e, "reborn.atk", 0.05);
            add_simple_buff(b, e, sh_key_hash("ab:xiReborn"), INFINITY, true, true, 0,
                            (1u << SH_ADD_ATK_PCT), add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
            break;
        }
        case SH_EK_BLKSWB: {
            /* 锏第二形态: permanent stealth + ClearSp tracker reset */
            ext->f[4] = 1.0; /* next HP threshold */
            ext->stealth_active = true;
            add_simple_buff(b, e, sh_key_hash("ab:stealth"), INFINITY, true, false, SH_FLAG_STEALTH,
                            0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            break;
        }
        case SH_EK_WLFMSTER: {
            /* 扎罗第二形态: ranged 1.25 double hits, ATK +50%, BAT -1.5, Ancient Awe */
            const ShUnitBase *ub = sh_unit_base_ro(b, e);
            double bat = (ub && ub->bat > 0.0) ? ub->bat : 1.0;
            double add_v[SH_ADD_COUNT] = {0};
            add_v[SH_ADD_ATK_PCT] = enemy_bb(ctx, e, "Passive2.atk", 0.5);
            add_v[SH_ADD_BAT_PCT] = enemy_bb(ctx, e, "Passive2.base_attack_time", -1.5) / bat;
            add_simple_buff(b, e, sh_key_hash("ab:wolfRage"), INFINITY, true, true, 0,
                            (1u << SH_ADD_ATK_PCT) | (1u << SH_ADD_BAT_PCT), add_v,
                            0, NULL, SH_REFRESH_REPLACE, 1);
            if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                if (b->spawns[e->spawn_idx].base.range_radius < 1.25)
                    b->spawns[e->spawn_idx].base.range_radius = 1.25;
                b->spawns[e->spawn_idx].base.melee_apply = false;
                b->spawns[e->spawn_idx].profile.ranged = true;
                e->is_ranged_enemy = true;
            }
            break;
        }
        default:
            break;
    }

    const ShUnitStats *s = sh_unit_stats(b, e);
    double nhp = s->max_hp * clamp01(hp_ratio);
    if (nhp < 1.0) nhp = 1.0;
    e->hp = nhp;
    ext->last_hp = nhp;

    if (inv_dur > 0.0) {
        ext->invuln_until = b->time + inv_dur;
        uint64_t fl = SH_FLAG_INVULNERABLE | (inv_untarget ? SH_FLAG_UNTARGETABLE : 0u);
        add_simple_buff(b, e, sh_key_hash("ab:reborn:inv"), inv_dur, false, true, fl,
                        0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
    }
    invalidate_enemy_route(b, e);
    e->atk_cd = 0.0;
    rebirth_cooldowns(ext);
    sh_enemies_full_set_form(ctx, b, eslot, SH_EFORM_FORM2);
}

static bool start_reborn(ShEnemyFullCtx *ctx, ShBattle *b, int32_t eslot, double dur,
                         double hp_ratio, double inv_dur) {
    ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, eslot);
    if (!ext) return false;
    if (ext->phase == 1) {
        ShUnit *eu = &b->units[eslot];
        double mhp = sh_unit_stats_fast(b, eu)->max_hp;
        eu->hp = (mhp < 1.0) ? mhp : 1.0;
        eu->alive = true;
        return true;
    }
    if (ext->phase != 0) return false;
    ShUnit *e = &b->units[eslot];
    ext->phase = 1;
    ext->reborn_t0 = b->time;
    ext->reborn_until = b->time + dur;
    ext->f[0] = hp_ratio;
    ext->f[1] = inv_dur;
    ext->has_tick = true;
    ctx->reborn_procs++;

    const ShAttackProfile *prof = sh_unit_profile_ro(b, e);
    ext->no_attack_saved = prof ? prof->no_attack : false;
    e->unbalance_until = -INFINITY;
    rebirth_cleanse(b, e);
    release_enemy_blocker(b, e);
    e->alive = true;
    e->deployed = true;
    e->removed = false;
    double mhp = sh_unit_stats_fast(b, e)->max_hp;
    e->hp = (mhp < 1.0) ? mhp : 1.0;

    /* Per-boss onKo side effects */
    if (ext->kind == SH_EK_MCMSTR) {
        /* Self-destruct 2.17s into rebirth */
        ShEnemyDelayed *d = alloc_delayed(ctx);
        if (d) {
            d->kind = SH_EDELAY_MCMSTR_BOMB;
            d->src_slot = eslot;
            d->src_id = e->id;
            d->due = b->time + 2.17;
            d->x = e->x;
            d->y = e->y;
            d->radius = 3.0;
            d->amount = enemy_bb(ctx, e, "atk_scale", 1.5);
            d->status_dur = enemy_bb(ctx, e, "stun", 16.0);
        }
    } else if (ext->kind == SH_EK_JAKILL) {
        free_all_prisoners(ctx, b);
    } else if (ext->kind == SH_EK_XI) {
        remove_buff_by_key(b, e, sh_key_hash("ab:xiShield"));
    } else if (ext->kind == SH_EK_WLFMSTER) {
        /* Cure all FearCage debuffs, drop wolfGuard, remove stun immunity */
        for (int32_t i = 0; i < SH_ENEMY_FULL_MAX_DOTS; i++) {
            if (ctx->dots[i].active && ctx->dots[i].kind == SH_EDOT_FEAR_CAGE) {
                int32_t ts = ctx->dots[i].target_slot;
                if (valid_slot(b, ts)) remove_buff_by_key(b, &b->units[ts], sh_key_hash("ab:fearCage"));
                ctx->dots[i].active = false;
            }
        }
        remove_buff_by_key(b, e, sh_key_hash("ab:wolfGuard"));
        ext->immune_mask &= ~SH_ESTAT_IMM_STUN;
    }

    if (!(dur > 0.0)) {
        finish_reborn(ctx, b, eslot);
        return true;
    }
    if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
        b->spawns[e->spawn_idx].profile.no_attack = true;
    }
    add_simple_buff(b, e, sh_key_hash("ab:reborn"), INFINITY, true, true,
                    SH_FLAG_INVULNERABLE | SH_FLAG_UNTARGETABLE | SH_FLAG_UNBLOCKABLE |
                    SH_FLAG_NO_MOVE | SH_FLAG_STUN,
                    0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
    sh_enemies_full_set_form(ctx, b, eslot, SH_EFORM_REBORN);
    return true;
}

static bool start_husk(ShEnemyFullCtx *ctx, ShBattle *b, int32_t eslot,
                       double hits, double delay, bool stealthy, bool unblock) {
    ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, eslot);
    if (!ext) return false;
    ShUnit *e = &b->units[eslot];
    if (ext->phase == 3 && b->time < ext->reborn_until - 1e-9) {
        /* HP loss during 1s rebirth cannot kill it early */
        e->hp = sh_unit_stats_fast(b, e)->max_hp;
        return true;
    }
    if (ext->phase == 3 || !(hits > 0.0) || !(delay > 0.0)) return false;

    ext->phase = 3;
    ext->reborn_until = b->time + SH_EF_HUSK_REBIRTH;
    ext->f[2] = b->time + SH_EF_HUSK_REBIRTH + delay;
    ext->has_tick = true;
    ctx->husk_procs++;

    const ShAttackProfile *prof = sh_unit_profile_ro(b, e);
    ext->no_attack_saved = prof ? prof->no_attack : false;
    e->unbalance_until = -INFINITY;
    rebirth_cleanse(b, e);
    if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
        b->spawns[e->spawn_idx].profile.no_attack = true;
    }
    e->last_attack_at = -INFINITY;
    e->alive = true;
    e->deployed = true;
    e->removed = false;

    set_hits_hp(b, e, hits);
    set_hit_count_flag(b, e, true, false);

    bool was_blocked_pre = (e->blocked_by >= 0);
    uint64_t fl = SH_FLAG_DISARM | (stealthy ? SH_FLAG_STEALTH : 0u) | (unblock ? SH_FLAG_UNBLOCKABLE : 0u);
    add_simple_buff(b, e, sh_key_hash("ab:husk"), INFINITY, true, true, fl,
                    0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
    if (stealthy && b->buff_pool) {
        int32_t hidx = sh_unit_find_buff(b, e, sh_key_hash("ab:husk"));
        if (hidx >= 0) b->buff_pool[e->buff_ids[hidx]].stealth_restore = SH_STEALTH_RESTORE;
    }
    add_simple_buff(b, e, sh_key_hash("ab:husk:reborn"), SH_EF_HUSK_REBIRTH, false, false,
                    SH_FLAG_INVULNERABLE | SH_FLAG_UNTARGETABLE | SH_FLAG_UNBLOCKABLE |
                    SH_FLAG_NO_MOVE | SH_FLAG_NO_DISPLACE,
                    0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
    if (stealthy && was_blocked_pre) {
        /* Blocked warrior entering ember husk keeps stealth suppressed for STEALTH_RESTORE (3s) */
        ShBuff so;
        memset(&so, 0, sizeof(so));
        so.key_hash = sh_key_hash("stealth:off");
        so.source_uid = eslot;
        so.duration = SH_STEALTH_RESTORE;
        so.stacks = 1;
        so.max_stacks = 1;
        so.refresh = SH_REFRESH_EXTEND;
        so.flags = SH_FLAG_STEALTH_OFF;
        so.stealth_target_key = sh_key_hash("ab:husk");
        sh_unit_add_buff(b, e, &so);
    }
    release_enemy_blocker(b, e);
    invalidate_enemy_route(b, e);
    sh_enemies_full_set_form(ctx, b, eslot, SH_EFORM_HUSK);

    ShEnemyDelayed *d1 = alloc_delayed(ctx);
    if (d1) {
        d1->kind = SH_EDELAY_HUSK_START;
        d1->src_slot = eslot;
        d1->src_id = e->id;
        d1->due = b->time + SH_EF_HUSK_REBIRTH;
    }
    ShEnemyDelayed *d2 = alloc_delayed(ctx);
    if (d2) {
        d2->kind = SH_EDELAY_HUSK_REVIVE;
        d2->src_slot = eslot;
        d2->src_id = e->id;
        d2->due = b->time + SH_EF_HUSK_REBIRTH + delay;
    }
    return true;
}

static void finish_husk_revive(ShEnemyFullCtx *ctx, ShBattle *b, int32_t eslot) {
    ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, eslot);
    if (!ext || ext->phase != 3) return;
    ShUnit *e = &b->units[eslot];
    if (!e->alive) return;
    ext->phase = 0;
    ext->stealth_active = false;
    set_hit_count_flag(b, e, false, false);
    remove_buff_by_key(b, e, sh_key_hash("ab:hitsMaxHp"));
    if (ext->orig_max_hp > 0.0 && e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count && !b->shared_wave) {
        b->spawns[e->spawn_idx].base.max_hp = ext->orig_max_hp;
    }
    remove_buff_by_key(b, e, sh_key_hash("ab:husk"));
    remove_buff_by_key(b, e, sh_key_hash("ab:husk:reborn"));
    if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
        b->spawns[e->spawn_idx].profile.no_attack = ext->no_attack_saved;
    }
    sh_unit_mark_dirty(e);
    const ShUnitStats *s = sh_unit_stats(b, e);
    e->hp = s->max_hp;
    ext->last_hp = e->hp;
    e->atk_cd = 0.0;
    invalidate_enemy_route(b, e);
    sh_enemies_full_set_form(ctx, b, eslot, SH_EFORM_REVIVED);
}

static bool start_statue(ShEnemyFullCtx *ctx, ShBattle *b, int32_t eslot, double dur) {
    ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, eslot);
    if (!ext || ext->phase != 0 || !(dur > 0.0)) return false;
    ShUnit *e = &b->units[eslot];
    ext->phase = 1;
    ctx->statue_procs++;
    const ShAttackProfile *prof = sh_unit_profile_ro(b, e);
    ext->no_attack_saved = prof ? prof->no_attack : false;
    rebirth_cleanse(b, e);
    rebirth_cooldowns(ext);
    release_enemy_blocker(b, e);
    if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
        b->spawns[e->spawn_idx].profile.no_attack = true;
    }
    e->alive = true;
    e->deployed = true;
    e->removed = false;
    e->hp = sh_unit_stats(b, e)->max_hp;
    ext->immune_mask |= SH_ESTAT_IMM_LEVITATE;
    double add_v[SH_ADD_COUNT] = {0};
    add_v[SH_ADD_DEF_FLAT] = enemy_bb(ctx, e, "stone.def", 800.0);
    add_v[SH_ADD_RES_FLAT] = enemy_bb(ctx, e, "stone.magic_resistance", 30.0);
    add_simple_buff(b, e, sh_key_hash("ab:stone"), dur, false, true,
                    SH_FLAG_NO_MOVE | SH_FLAG_SELF_BOUND | SH_FLAG_UNBLOCKABLE | SH_FLAG_NO_DISPLACE,
                    (1u << SH_ADD_DEF_FLAT) | (1u << SH_ADD_RES_FLAT), add_v,
                    0, NULL, SH_REFRESH_REPLACE, 1);
    sh_enemies_full_set_form(ctx, b, eslot, SH_EFORM_STONE);
    ShEnemyDelayed *d = alloc_delayed(ctx);
    if (d) {
        d->kind = SH_EDELAY_STATUE_FLY;
        d->src_slot = eslot;
        d->src_id = e->id;
        d->due = b->time + dur;
    }
    return true;
}

/* =========================================================================
 * Passenger Bus (passengers.js: 伊利昂的木驮兽 & “越长尘”)
 * ========================================================================= */

static void passenger_bus_unload(ShEnemyFullCtx *ctx, ShBattle *b, int32_t eslot, ShEnemyExtState *ext) {
    if (!ctx || !b || !ext || ext->passenger_count <= 0) return;
    ShUnit *e = &b->units[eslot];
    bool camel = (ext->flags & SH_EEXT_FLAG_CAMEL_BUS) != 0u;
    for (int32_t i = 0; i < ext->passenger_count; i++) {
        int32_t ps = ext->passenger_slots[i];
        int32_t pid = ext->passenger_ids[i];
        if (!valid_slot(b, ps)) continue;
        ShUnit *p = &b->units[ps];
        ShEnemyExtState *px = &ctx->ext[ps];
        if (px->active && px->unit_id == p->id && px->carrier_slot == eslot) {
            px->carrier_slot = -1;
            px->carrier_id = 0;
        }
        if (!p->alive || p->id != pid) continue;
        if (camel) {
            p->x = e->x + sh_rng_range(&b->rng, -SH_EF_UNLOAD_HALF, SH_EF_UNLOAD_HALF);
            p->y = e->y + sh_rng_range(&b->rng, -SH_EF_UNLOAD_HALF, SH_EF_UNLOAD_HALF);
        } else {
            p->x = (double)iround_coord(e->x);
            p->y = (double)iround_coord(e->y);
        }
        clamp_enemy_pos(b, p);
        /* Camel replaces passenger route with carrier's remaining route */
        if (camel && p->route_idx >= 0 && b->routes && e->route_idx >= 0) {
            ShRoute *pr = &b->routes[p->route_idx];
            const ShRoute *er = &b->routes[e->route_idx];
            pr->leg_idx = er->leg_idx;
            pr->leg_count = er->leg_count;
            pr->end_x = er->end_x;
            pr->end_y = er->end_y;
            invalidate_enemy_route(b, p);
        } else {
            invalidate_enemy_route(b, p);
        }
        p->swing_active = false;
        p->atk_stand_until = -INFINITY;
        set_enemy_hidden(b, p, false);
        ctx->passenger_unloads++;
    }
    ext->passenger_count = 0;
    ext->seats = 0;
}

static void passenger_bus_tick(ShEnemyFullCtx *ctx, ShBattle *b, int32_t eslot, ShEnemyExtState *ext) {
    ShUnit *e = &b->units[eslot];
    if (!e->alive) return;
    bool camel = (ext->flags & SH_EEXT_FLAG_CAMEL_BUS) != 0u;

    /* Compact still-alive passengers */
    int32_t w = 0;
    for (int32_t i = 0; i < ext->passenger_count; i++) {
        int32_t ps = ext->passenger_slots[i];
        int32_t pid = ext->passenger_ids[i];
        if (unit_alive_at(b, ps, pid) && ctx->ext[ps].carrier_slot == eslot) {
            ext->passenger_slots[w] = ps;
            ext->passenger_ids[w] = pid;
            w++;
        } else if (valid_slot(b, ps) && ctx->ext[ps].carrier_slot == eslot) {
            ctx->ext[ps].carrier_slot = -1;
            ctx->ext[ps].carrier_id = 0;
        }
    }
    ext->passenger_count = w;

    /* Pick up eligible ground non-leader non-machine enemies within 0.5 */
    const ShUnitStats *es = sh_unit_stats_fast(b, e);
    bool picking = can_cast_enemy(b, e, false) &&
                   !(es->flags & (SH_FLAG_FREEZE | SH_FLAG_SLEEP | SH_FLAG_LEVITATE));
    int32_t max_cap = ext->passenger_max;
    if (max_cap > SH_ENEMY_FULL_MAX_PASSENGERS) max_cap = SH_ENEMY_FULL_MAX_PASSENGERS;
    if (picking && ext->passenger_count < max_cap) {
        double r2 = (SH_EF_BOARD_RADIUS + 1e-9) * (SH_EF_BOARD_RADIUS + 1e-9);
        for (int32_t i = 0; i < b->enemy_count && ext->passenger_count < max_cap; i++) {
            int32_t ps = b->enemy_slots[i];
            if (ps == eslot) continue;
            ShUnit *p = &b->units[ps];
            if (!p->alive || !p->deployed || p->hidden) continue;
            if (p->motion == SH_MOTION_FLY || is_unit_leader(b, p) || is_unit_machine(ctx->ds, p)) continue;
            if (ctx->ext[ps].active && ctx->ext[ps].unit_id == p->id && ctx->ext[ps].carrier_slot >= 0) continue;
            if (dist2_pts(p->x, p->y, e->x, e->y) > r2) continue;

            if (!ctx->ext[ps].active || ctx->ext[ps].unit_id != p->id) {
                memset(&ctx->ext[ps], 0, sizeof(ctx->ext[ps]));
                ctx->ext[ps].active = true;
                ctx->ext[ps].unit_id = p->id;
                ctx->ext[ps].handler_idx = -1;
                ctx->ext[ps].carrier_slot = -1;
                ctx->ext[ps].link_slot = -1;
                ctx->ext[ps].atk_dmg_type_override = -1;
            }
            ctx->ext[ps].carrier_slot = eslot;
            ctx->ext[ps].carrier_id = e->id;
            p->swing_active = false;
            p->atk_stand_until = -INFINITY;
            set_enemy_hidden(b, p, true);
            ext->passenger_slots[ext->passenger_count] = ps;
            ext->passenger_ids[ext->passenger_count] = p->id;
            ext->passenger_count++;
            ctx->passenger_boards++;
        }
    }

    /* Follow carrier position */
    for (int32_t i = 0; i < ext->passenger_count; i++) {
        ShUnit *p = &b->units[ext->passenger_slots[i]];
        p->x = e->x;
        p->y = e->y;
        p->tile_r = e->tile_r;
        p->tile_c = e->tile_c;
        p->moving = false;
    }

    /* Camel speed cut per passenger (0.1 floor) */
    if (camel && ext->seats != ext->passenger_count) {
        ext->seats = ext->passenger_count;
        double spd_cut = enemy_bb(ctx, e, "bus.move_speed", -0.2);
        double mm = 1.0 + spd_cut * (double)ext->seats;
        if (mm < 0.0) mm = 0.0;
        double mul_v[SH_MUL_COUNT] = {0};
        mul_v[SH_MUL_MOVE] = mm;
        add_simple_buff(b, e, sh_key_hash("ab:busSpeed"), INFINITY, true, false, 0,
                        0, NULL, (1u << SH_MUL_MOVE), mul_v, SH_REFRESH_REPLACE, 1);
    }
}

/* =========================================================================
 * Salt Cannon (saltCannon.js: trap_196_cnnon)
 * ========================================================================= */

static void salt_cannon_release(ShEnemyFullCtx *ctx, ShBattle *b, ShSaltCannonRuntime *sc,
                                int32_t pslot, int32_t pid, double x, double y) {
    if (!ctx || !b || !sc || !valid_slot(b, pslot)) return;
    ShUnit *p = &b->units[pslot];
    if (p->id != pid) return;
    if (ctx->ext[pslot].active && ctx->ext[pslot].carrier_slot == sc->unit_slot) {
        ctx->ext[pslot].carrier_slot = -1;
        ctx->ext[pslot].carrier_id = 0;
    }
    if (sc->passenger_slot == pslot) {
        sc->passenger_slot = -1;
        sc->passenger_id = 0;
    }
    if (!p->alive) return;
    p->x = x + sh_rng_range(&b->rng, -SH_EF_UNLOAD_HALF, SH_EF_UNLOAD_HALF);
    p->y = y + sh_rng_range(&b->rng, -SH_EF_UNLOAD_HALF, SH_EF_UNLOAD_HALF);
    clamp_enemy_pos(b, p);
    if (p->route_idx >= 0 && b->routes) b->routes[p->route_idx].plan_valid = false;
    p->swing_active = false;
    p->unbalance_until = -INFINITY;
    p->atk_stand_until = -INFINITY;
    ctx->ext[pslot].cannon_board_after = b->time + SH_EF_CANNON_REBOARD_DELAY;
    set_enemy_hidden(b, p, false);

    /* enemy_10043_sailor speed boost upon cannon release */
    if (ctx->ext[pslot].active && strcmp(ctx->ext[pslot].enemy_key, "enemy_10043_sailor") == 0) {
        double spd = enemy_bb(ctx, p, "MoveSpeedUp.move_speed", 2.0);
        double dur = enemy_bb(ctx, p, "MoveSpeedUp.speed_up_duration", 5.0);
        if (spd > 0.0 && dur > 0.0) {
            double mul_v[SH_MUL_COUNT] = {0};
            mul_v[SH_MUL_MOVE] = spd;
            add_simple_buff(b, p, sh_key_hash("ab:sailorCannon"), dur, false, true, 0,
                            0, NULL, (1u << SH_MUL_MOVE), mul_v, SH_REFRESH_REPLACE, 1);
        }
    }
}

static void salt_cannon_fire(ShEnemyFullCtx *ctx, ShBattle *b, ShSaltCannonRuntime *sc) {
    if (!ctx || !b || !sc || !valid_slot(b, sc->unit_slot)) return;
    ShUnit *c = &b->units[sc->unit_slot];
    double dist = dist_pts(c->x, c->y, sc->to_x, sc->to_y);
    sc->flight_active = true;
    sc->flight_final = sc->dying;
    sc->flight_time_left = dist / SH_EF_CANNON_SHOT_SPEED;
    sc->flight_passenger_slot = sc->passenger_slot;
    sc->flight_passenger_id = sc->passenger_id;
    sc->shots_fired++;
    ctx->salt_cannon_shots++;
}

static void tick_salt_cannons(ShEnemyFullCtx *ctx, ShBattle *b, double dt) {
    for (int32_t i = 0; i < SH_ENEMY_FULL_MAX_CANNONS; i++) {
        ShSaltCannonRuntime *sc = &ctx->cannons[i];
        if (!sc->active) continue;
        /* In-flight shell tick */
        if (sc->flight_active) {
            sc->flight_time_left -= dt;
            if (sc->flight_time_left <= 1e-9) {
                sc->flight_active = false;
                sc->impacts++;
                ShUnit *c = valid_slot(b, sc->unit_slot) ? &b->units[sc->unit_slot] : NULL;
                int32_t r0 = iround_coord(sc->to_y), c0 = iround_coord(sc->to_x);
                double atk = c ? sh_unit_stats_fast(b, c)->atk : 0.0;
                int32_t targets[SH_MAX_ALLIES];
                int32_t n = collect_area_allies_tiles(b, c, r0, c0, true, 1, false, targets, SH_MAX_ALLIES);
                for (int32_t j = 0; j < n; j++) {
                    hurt_ally(b, sc->unit_slot, targets[j], atk, SH_DMG_PHYS, false);
                }
                if (sc->flight_passenger_slot >= 0) {
                    salt_cannon_release(ctx, b, sc, sc->flight_passenger_slot, sc->flight_passenger_id,
                                        sc->to_x, sc->to_y);
                }
                if (sc->flight_final && c && c->alive) {
                    sh_battle_kill_unit(b, sc->unit_slot, -1);
                }
            }
        }
        if (!unit_alive_at(b, sc->unit_slot, sc->unit_id)) continue;
        ShUnit *c = &b->units[sc->unit_slot];

        if (sc->passenger_slot >= 0 &&
            (!unit_alive_at(b, sc->passenger_slot, sc->passenger_id) ||
             ctx->ext[sc->passenger_slot].carrier_slot != sc->unit_slot)) {
            sc->passenger_slot = -1;
            sc->passenger_id = 0;
        }
        if (sc->passenger_slot >= 0) {
            ShUnit *p = &b->units[sc->passenger_slot];
            p->x = c->x; p->y = c->y;
            p->tile_r = c->tile_r; p->tile_c = c->tile_c;
            p->moving = false;
        }
        const ShUnitStats *cs = sh_unit_stats_fast(b, c);
        if (sc->dying || c->hidden ||
            (cs->flags & (SH_FLAG_STUN | SH_FLAG_FREEZE | SH_FLAG_SLEEP | SH_FLAG_LEVITATE))) {
            continue;
        }
        if (sc->passenger_slot < 0 && !unbalanced_now(b, c)) {
            double r2 = (SH_EF_CANNON_BOARD_RADIUS + 1e-9) * (SH_EF_CANNON_BOARD_RADIUS + 1e-9);
            for (int32_t j = 0; j < b->enemy_count; j++) {
                int32_t ps = b->enemy_slots[j];
                if (ps == sc->unit_slot) continue;
                ShUnit *p = &b->units[ps];
                if (!p->alive || !p->deployed || p->hidden || p->kind != SH_KIND_ENEMY) continue;
                if (sh_unit_is_flying_fast(b, p)) continue;
                const ShUnitStats *ps_st = sh_unit_stats_fast(b, p);
                if (ps_st->mass_level > (double)SH_EF_CANNON_MAX_WEIGHT) continue;
                if (ps_st->flags & (SH_FLAG_SLEEP | SH_FLAG_UNTARGETABLE)) continue;
                if (ctx->ext[ps].active && ctx->ext[ps].unit_id == p->id) {
                    if (ctx->ext[ps].carrier_slot >= 0) continue;
                    if (ctx->ext[ps].cannon_board_after > b->time + 1e-9) continue;
                }
                if (dist2_pts(p->x, p->y, c->x, c->y) > r2) continue;

                if (!ctx->ext[ps].active || ctx->ext[ps].unit_id != p->id) {
                    memset(&ctx->ext[ps], 0, sizeof(ctx->ext[ps]));
                    ctx->ext[ps].active = true;
                    ctx->ext[ps].unit_id = p->id;
                    ctx->ext[ps].handler_idx = -1;
                    ctx->ext[ps].carrier_slot = -1;
                    ctx->ext[ps].link_slot = -1;
                    ctx->ext[ps].atk_dmg_type_override = -1;
                }
                sc->passenger_slot = ps;
                sc->passenger_id = p->id;
                ctx->ext[ps].carrier_slot = sc->unit_slot;
                ctx->ext[ps].carrier_id = c->id;
                p->swing_active = false;
                p->atk_stand_until = -INFINITY;
                set_enemy_hidden(b, p, true);
                ctx->passenger_boards++;
                break;
            }
        }
        if (!(cs->flags & SH_FLAG_NO_SP)) {
            sc->sp += dt * sc->sp_recovery;
        }
        if (sc->sp + 1e-9 >= sc->sp_cost && sc->sp_cost > 0.0) {
            sc->sp = 0.0;
            salt_cannon_fire(ctx, b, sc);
        }
    }
}

/* =========================================================================
 * Zone, Ally DoT & Delayed Action Tick Processors
 * ========================================================================= */

static void tick_zones(ShEnemyFullCtx *ctx, ShBattle *b, double dt) {
    for (int32_t i = 0; i < SH_ENEMY_FULL_MAX_ZONES; i++) {
        ShEnemyZone *z = &ctx->zones[i];
        if (!z->active) continue;
        if (z->kind == SH_EZONE_ACID_RAIN && !unit_alive_at(b, z->src_slot, z->src_id)) {
            z->active = false;
            continue;
        }
        z->acc += dt;
        int32_t guard = 0;
        while (z->interval > 0.0 && z->acc >= z->interval - 1e-9 && guard++ < 4) {
            z->acc -= z->interval;
            z->life_left -= z->interval;
            ctx->zone_ticks++;

            if (z->kind == SH_EZONE_POLLUTION) {
                double r2 = (z->radius + 1e-9) * (z->radius + 1e-9);
                for (int32_t j = 0; j < b->ally_count; j++) {
                    int32_t as = b->ally_slots[j];
                    ShUnit *u = &b->units[as];
                    if (!u->alive || !u->deployed || u->hidden || u->kind == SH_KIND_DEVICE) continue;
                    if (dist2_pts(u->x, u->y, z->x, z->y) > r2) continue;
                    double v = u->ground ? z->dmg_low : z->dmg_high;
                    if (!(v > 0.0)) continue;
                    if (b->time - ctx->ally_polluted_at[as] < SH_EF_POLLUTION_INTERVAL - 1e-6) continue;
                    ctx->ally_polluted_at[as] = b->time;
                    hurt_ally(b, z->src_slot, as, v, SH_DMG_TRUE, true);
                }
            } else if (z->kind == SH_EZONE_DAMAGE) {
                ShUnit *src = (z->src_slot >= 0 && valid_slot(b, z->src_slot)) ? &b->units[z->src_slot] : NULL;
                int32_t targets[SH_MAX_ALLIES];
                int32_t n = collect_area_allies(b, src, z->x, z->y, z->radius, z->no_air, targets, SH_MAX_ALLIES);
                for (int32_t j = 0; j < n; j++) {
                    hurt_ally(b, z->src_slot, targets[j], z->dmg_low, (ShDmgType)z->dmg_type, false);
                    if (z->elem_id >= 0 && z->elem_amount > 0.0) {
                        elem_ally(ctx, b, z->src_slot, targets[j], (ShElemId)z->elem_id, z->elem_amount);
                    }
                }
            } else if (z->kind == SH_EZONE_BARREL_BUFF) {
                double r2 = (z->radius + 1e-9) * (z->radius + 1e-9);
                double add_v[SH_ADD_COUNT] = {0};
                add_v[SH_ADD_ASPD] = z->buff_aspd;
                add_v[SH_ADD_DODGE_PHYS] = z->buff_dodge;
                for (int32_t j = 0; j < b->enemy_count; j++) {
                    int32_t es = b->enemy_slots[j];
                    ShUnit *o = &b->units[es];
                    if (!o->alive || o->hidden) continue;
                    if (dist2_pts(o->x, o->y, z->x, z->y) <= r2) {
                        add_aura_buff(b, o, sh_key_hash("ab:barrelZone"), z->interval,
                                      (1u << SH_ADD_ASPD) | (1u << SH_ADD_DODGE_PHYS), add_v,
                                      0, NULL, 0, false);
                    }
                }
            } else if (z->kind == SH_EZONE_ACID_RAIN) {
                double add_v[SH_ADD_COUNT] = {0};
                add_v[SH_ADD_ASPD] = z->buff_aspd;
                for (int32_t j = 0; j < b->ally_count; j++) {
                    int32_t as = b->ally_slots[j];
                    ShUnit *u = &b->units[as];
                    if (!u->alive || !u->deployed) continue;
                    if (z->target_player_idx >= 0 && u->player_idx != z->target_player_idx) continue;
                    add_aura_buff(b, u, sh_key_hash("reg:acid"), z->interval + 0.05,
                                  (1u << SH_ADD_ASPD), add_v, 0, NULL, 0, true);
                    hurt_ally(b, z->src_slot, as, z->dmg_low, SH_DMG_TRUE, false);
                }
            }
            if (z->life_left <= 1e-6) {
                z->active = false;
                break;
            }
        }
    }
}

static void tick_ally_dots(ShEnemyFullCtx *ctx, ShBattle *b, double dt) {
    for (int32_t i = 0; i < SH_ENEMY_FULL_MAX_DOTS; i++) {
        ShEnemyAllyDot *d = &ctx->dots[i];
        if (!d->active) continue;
        if (!valid_slot(b, d->target_slot)) { d->active = false; continue; }
        ShUnit *u = &b->units[d->target_slot];
        if (!u->alive || !u->deployed || u->deploy_seq != d->target_deploy_seq) {
            d->active = false;
            continue;
        }
        /* Bleed removed externally by heal hook */
        if (d->kind == SH_EDOT_BLEED && sh_unit_find_buff(b, u, sh_key_hash("ab:bleed")) < 0) {
            d->active = false;
            continue;
        }
        /* FearCage boss-HP-drop cure & source-gone check */
        if (d->kind == SH_EDOT_FEAR_CAGE) {
            if (!unit_alive_at(b, d->src_slot, d->src_id)) {
                remove_buff_by_key(b, u, sh_key_hash("ab:fearCage"));
                d->active = false;
                continue;
            }
            double cur_r = unit_hp_ratio(b, &b->units[d->src_slot]);
            if (cur_r <= d->src_hp0 - d->cure_drop + 1e-9) {
                remove_buff_by_key(b, u, sh_key_hash("ab:fearCage"));
                d->active = false;
                continue;
            }
        }
        if (d->kind == SH_EDOT_PARASITE && !unit_alive_at(b, d->src_slot, d->src_id)) {
            remove_buff_by_key(b, u, sh_key_hash("ab:parasite"));
            d->active = false;
            continue;
        }

        d->acc += dt;
        int32_t guard = 0;
        while (d->interval > 0.0 && d->acc >= d->interval - 1e-9 && guard++ < 4 && u->alive) {
            d->acc -= d->interval;
            ctx->dot_ticks++;
            if (d->kind == SH_EDOT_FEAR_CAGE) {
                double ramp = (d->ramp_dur > 1.0) ? d->ramp_dur : 40.0;
                double k = clamp01((b->time - d->started_at) / ramp);
                double loss = sh_unit_stats_fast(b, u)->max_hp * d->amount * k;
                if (loss > 0.0) sh_deal_hp_lose(b, d->src_slot, d->target_slot, loss);
            } else if (d->kind == SH_EDOT_PARASITE) {
                if (unit_alive_at(b, d->src_slot, d->src_id)) {
                    double amt = sh_unit_stats_fast(b, &b->units[d->src_slot])->atk * d->amount;
                    hurt_ally(b, d->src_slot, d->target_slot, amt, SH_DMG_ARTS, true);
                }
            } else if (d->is_hp_loss) {
                sh_deal_hp_lose(b, d->src_slot, d->target_slot, d->amount);
            } else {
                hurt_ally(b, d->src_slot, d->target_slot, d->amount, (ShDmgType)d->dmg_type, true);
            }
        }
        if (isfinite(d->time_left)) {
            d->time_left -= dt;
            if (d->time_left <= 1e-6) d->active = false;
        }
    }
}

static void tick_delayed(ShEnemyFullCtx *ctx, ShBattle *b) {
    for (int32_t i = 0; i < SH_ENEMY_FULL_MAX_DELAYED; i++) {
        ShEnemyDelayed *d = &ctx->delayed[i];
        if (!d->active || d->kind == SH_EDELAY_INTERNAL_META) continue;
        if (b->time + 1e-9 < d->due) continue;
        ShEnemyDelayed item = *d;
        d->active = false;

        ShUnit *src = unit_alive_at(b, item.src_slot, item.src_id) ? &b->units[item.src_slot] : NULL;
        ShEnemyExtState *sext = src ? sh_enemies_full_get_ext(ctx, b, item.src_slot) : NULL;

        switch ((ShEnemyDelayedKind)item.kind) {
            case SH_EDELAY_SHELL_BLAST:
            case SH_EDELAY_DTHROW_BLAST: {
                int32_t targets[SH_MAX_ALLIES];
                int32_t n = collect_area_allies(b, src, item.x, item.y, item.radius, false, targets, SH_MAX_ALLIES);
                for (int32_t j = 0; j < n; j++) {
                    hurt_ally(b, (item.kind == SH_EDELAY_SHELL_BLAST) ? -1 : item.src_slot,
                              targets[j], item.amount, SH_DMG_PHYS, false);
                }
                break;
            }
            case SH_EDELAY_BOMBD_RELEASE: {
                if (!src || !sext) break;
                if (sh_unit_stats_fast(b, src)->flags & SH_FLAG_STUN) {
                    /* Interrupted before release: re-arm skill */
                    src->pause_until = b->time;
                    sext->i[0] = 0;
                    if (sext->skill_count > 0) {
                        sext->skills[0].cd = 1.0;
                        sext->skills[0].left = 1.0;
                        sext->skills[0].flags &= ~SH_ESK_FLAG_ONCE_DONE;
                    }
                    break;
                }
                sext->i[0] = 2; /* released */
                sh_enemies_full_set_form(ctx, b, item.src_slot, SH_EFORM_BOMBED);
                double tx = item.x, ty = item.y;
                if (valid_slot(b, item.target_slot) && b->units[item.target_slot].alive &&
                    b->units[item.target_slot].deploy_seq == item.target_deploy_seq) {
                    tx = b->units[item.target_slot].x;
                    ty = b->units[item.target_slot].y;
                }
                double flight = dist_pts(src->x, src->y, tx, ty) / 5.0;
                double atk = sh_unit_stats_fast(b, src)->atk;
                ShEnemyDelayed *dl = alloc_delayed(ctx);
                if (dl) {
                    dl->kind = SH_EDELAY_BOMBD_LAND;
                    dl->src_slot = item.src_slot;
                    dl->src_id = item.src_id;
                    dl->target_slot = item.target_slot;
                    dl->target_deploy_seq = item.target_deploy_seq;
                    dl->due = b->time + flight;
                    dl->x = tx; dl->y = ty;
                    dl->amount = atk;
                }
                ShEnemyDelayed *df = alloc_delayed(ctx);
                if (df) {
                    df->kind = SH_EDELAY_BOMBD_FINISH;
                    df->src_slot = item.src_slot;
                    df->src_id = item.src_id;
                    df->due = b->time + ((flight > SH_EF_BOMBD_POST_DELAY) ? flight : SH_EF_BOMBD_POST_DELAY);
                    df->extra = item.extra;
                }
                break;
            }
            case SH_EDELAY_BOMBD_LAND: {
                int32_t r0 = iround_coord(item.y), c0 = iround_coord(item.x);
                int32_t hit_t = -1;
                if (valid_slot(b, item.target_slot) && b->units[item.target_slot].alive &&
                    b->units[item.target_slot].deploy_seq == item.target_deploy_seq) {
                    hit_t = item.target_slot;
                    r0 = b->units[hit_t].tile_r;
                    c0 = b->units[hit_t].tile_c;
                    hurt_ally(b, item.src_slot, hit_t, item.amount, SH_DMG_PHYS, false);
                }
                int32_t targets[SH_MAX_ALLIES];
                int32_t n = collect_area_allies_tiles(b, src, r0, c0, true, 1, false, targets, SH_MAX_ALLIES);
                for (int32_t j = 0; j < n; j++) {
                    if (targets[j] != hit_t) hurt_ally(b, item.src_slot, targets[j], item.amount, SH_DMG_PHYS, false);
                }
                break;
            }
            case SH_EDELAY_BOMBD_FINISH: {
                if (!src) break;
                src->pause_until = b->time;
                double ms = (item.extra > 0.0) ? item.extra : 2.0;
                double mul_v[SH_MUL_COUNT] = {0};
                mul_v[SH_MUL_MOVE] = ms;
                add_simple_buff(b, src, sh_key_hash("ab:bombRun"), INFINITY, true, false, 0,
                                0, NULL, (1u << SH_MUL_MOVE), mul_v, SH_REFRESH_REPLACE, 1);
                break;
            }
            case SH_EDELAY_CROSSBOW_BOLT:
            case SH_EDELAY_GUNSHO_BOLT: {
                if (!src || src->hidden) break;
                if (sh_unit_stats_fast(b, src)->flags & (SH_FLAG_STUN | SH_FLAG_SILENCE)) break;
                /* Nearest targetable ally along aimed direction (dx, dy) */
                int32_t best = -1;
                double bd = INFINITY;
                for (int32_t j = 0; j < b->ally_count; j++) {
                    int32_t as = b->ally_slots[j];
                    ShUnit *u = &b->units[as];
                    if (!can_target_ally(b, src, u, true)) continue;
                    double along = (item.dx != 0.0) ? (u->x - src->x) * item.dx : (u->y - src->y) * item.dy;
                    double off = (item.dx != 0.0) ? fabs(u->y - src->y) : fabs(u->x - src->x);
                    if (off >= 0.5 || along < -SH_ALLY_COLLIDER_RADIUS || along > item.radius + 1e-9) continue;
                    if (along < bd) { bd = along; best = as; }
                }
                if (best >= 0) {
                    hurt_ally(b, item.src_slot, best, sh_unit_stats_fast(b, src)->atk * item.amount,
                              (ShDmgType)item.dmg_type, false);
                    if (item.status_id != SH_STATUS_NONE && item.status_dur > 0.0 && b->units[best].alive) {
                        sh_unit_apply_status(b, &b->units[best], (ShStatusId)item.status_id,
                                             item.status_dur, 0.0, item.src_slot);
                    }
                }
                break;
            }
            case SH_EDELAY_DEVOUR_KILL: {
                if (!src || !sext) break;
                if (!unit_alive_at(b, item.target_slot, item.target_deploy_seq)) break;
                int32_t max_ammo = (sext->i[1] > 0) ? sext->i[1] : 3;
                sext->i[0] += 1;
                if (sext->i[0] > max_ammo) sext->i[0] = max_ammo;
                sh_battle_kill_unit(b, item.target_slot, -1);
                break;
            }
            case SH_EDELAY_CANNON_SHOT: {
                if (!src || !sext) break;
                if (item.count <= 1) sext->immune_mask = (uint32_t)sext->i[0];
                int32_t r0 = iround_coord(item.y), c0 = iround_coord(item.x);
                int32_t targets[SH_MAX_ALLIES];
                int32_t n = collect_area_allies_tiles(b, src, r0, c0, true, 1, false, targets, SH_MAX_ALLIES);
                int32_t best = -1;
                double best_r = -1.0;
                for (int32_t j = 0; j < n; j++) {
                    double hr = unit_hp_ratio(b, &b->units[targets[j]]);
                    if (hr > best_r) { best_r = hr; best = targets[j]; }
                }
                if (best >= 0) {
                    hurt_ally(b, item.src_slot, best, sh_unit_stats_fast(b, src)->atk * item.amount,
                              SH_DMG_ARTS, false);
                }
                break;
            }
            case SH_EDELAY_VTSK_BARRAGE: {
                if (!src || item.count <= 0) break;
                int32_t cands[SH_MAX_ALLIES];
                int32_t nc = collect_all_targets(b, src, cands, SH_MAX_ALLIES);
                int32_t lock = -1;
                double best_hp = -1.0;
                for (int32_t j = 0; j < nc; j++) {
                    if (b->units[cands[j]].hp > best_hp) { best_hp = b->units[cands[j]].hp; lock = cands[j]; }
                }
                if (lock < 0) break;
                int32_t lr = b->units[lock].tile_r, lc = b->units[lock].tile_c;
                double atk = sh_unit_stats_fast(b, src)->atk;
                for (int32_t s = 0; s < item.count; s++) {
                    int32_t area[SH_MAX_ALLIES];
                    int32_t na = collect_area_allies_tiles(b, src, lr, lc, true, 1, false, area, SH_MAX_ALLIES);
                    int32_t best = -1;
                    double bhp = -1.0;
                    for (int32_t j = 0; j < na; j++) {
                        if (b->units[area[j]].hp > bhp) { bhp = b->units[area[j]].hp; best = area[j]; }
                    }
                    if (best >= 0) hurt_ally(b, item.src_slot, best, atk, SH_DMG_PHYS, false);
                }
                break;
            }
            case SH_EDELAY_CATAPULT_STONE: {
                double sx = item.x, sy = item.y;
                int32_t skip = -1;
                if (valid_slot(b, item.target_slot) && b->units[item.target_slot].alive &&
                    b->units[item.target_slot].deploy_seq == item.target_deploy_seq) {
                    sx = b->units[item.target_slot].x;
                    sy = b->units[item.target_slot].y;
                    if (can_target_ally(b, src, &b->units[item.target_slot], true)) {
                        hurt_ally(b, item.src_slot, item.target_slot, item.amount, SH_DMG_PHYS, false);
                        skip = item.target_slot;
                    }
                }
                int32_t area[SH_MAX_ALLIES];
                int32_t na = collect_area_allies(b, src, sx, sy, item.radius, false, area, SH_MAX_ALLIES);
                for (int32_t j = 0; j < na; j++) {
                    if (area[j] != skip) hurt_ally(b, item.src_slot, area[j], item.amount, SH_DMG_PHYS, false);
                }
                break;
            }
            case SH_EDELAY_C4_BLAST: {
                if (!src) break;
                int32_t area[SH_MAX_ALLIES];
                int32_t na = collect_area_allies(b, src, item.x, item.y, item.radius, false, area, SH_MAX_ALLIES);
                double dmg = sh_unit_stats_fast(b, src)->atk * item.amount;
                bool hit_locked = false;
                if (valid_slot(b, item.target_slot) && b->units[item.target_slot].alive &&
                    b->units[item.target_slot].deploy_seq == item.target_deploy_seq) {
                    hurt_ally(b, item.src_slot, item.target_slot, dmg, SH_DMG_PHYS, true);
                    hit_locked = true;
                }
                for (int32_t j = 0; j < na; j++) {
                    if (hit_locked && area[j] == item.target_slot) continue;
                    hurt_ally(b, item.src_slot, area[j], dmg, SH_DMG_PHYS, false);
                }
                break;
            }
            case SH_EDELAY_CHARGE_BLAST:
            case SH_EDELAY_TRIPLE_ARROW: {
                if (!src) break;
                if (item.kind == SH_EDELAY_CHARGE_BLAST && (sh_unit_stats_fast(b, src)->flags & SH_FLAG_STUN)) break;
                int32_t r0 = iround_coord(item.y), c0 = iround_coord(item.x);
                double dmg = sh_unit_stats_fast(b, src)->atk * item.amount;
                int32_t area[SH_MAX_ALLIES];
                int32_t na = collect_area_allies_tiles(b, src, r0, c0, false, 1, false, area, SH_MAX_ALLIES);
                bool hit_t = false;
                if (item.kind == SH_EDELAY_TRIPLE_ARROW && valid_slot(b, item.target_slot) &&
                    b->units[item.target_slot].alive && b->units[item.target_slot].deploy_seq == item.target_deploy_seq) {
                    hurt_ally(b, item.src_slot, item.target_slot, dmg, SH_DMG_ARTS, true);
                    hit_t = true;
                }
                for (int32_t j = 0; j < na; j++) {
                    if (hit_t && area[j] == item.target_slot) continue;
                    hurt_ally(b, item.src_slot, area[j], dmg, (ShDmgType)item.dmg_type, false);
                }
                break;
            }
            case SH_EDELAY_MCMSTR_BOMB: {
                if (!src) break;
                double dmg = sh_unit_stats_fast(b, src)->atk * item.amount;
                int32_t area[SH_MAX_ALLIES];
                int32_t na = collect_area_allies(b, src, item.x, item.y, item.radius, false, area, SH_MAX_ALLIES);
                for (int32_t j = 0; j < na; j++) {
                    hurt_ally(b, item.src_slot, area[j], dmg, SH_DMG_PHYS, false);
                    if (item.status_dur > 0.0 && b->units[area[j]].alive) {
                        sh_unit_apply_status(b, &b->units[area[j]], SH_STATUS_STUN, item.status_dur, 0.0, item.src_slot);
                    }
                }
                break;
            }
            case SH_EDELAY_ROCKFALL: {
                if (!src) break;
                if (valid_slot(b, item.target_slot) && b->units[item.target_slot].alive &&
                    b->units[item.target_slot].deploy_seq == item.target_deploy_seq) {
                    hurt_ally(b, item.src_slot, item.target_slot, sh_unit_stats_fast(b, src)->atk * item.amount,
                              SH_DMG_PHYS, false);
                }
                break;
            }
            case SH_EDELAY_SPECIES_DOOM: {
                if (src) sh_enemies_full_lp_loss(ctx, b, item.amount, item.src_slot);
                break;
            }
            case SH_EDELAY_PIPE_STRIKE: {
                if (!src || !unit_alive_at(b, item.target_slot, item.target_deploy_seq)) break;
                ShUnit *echo = &b->units[item.target_slot];
                double atk = sh_unit_stats_fast(b, src)->atk;
                int32_t area[SH_MAX_ALLIES];
                int32_t na = collect_area_allies(b, src, echo->x, echo->y, item.radius, false, area, SH_MAX_ALLIES);
                for (int32_t j = 0; j < na; j++) {
                    hurt_ally(b, item.src_slot, area[j], atk, SH_DMG_ARTS, false);
                    elem_ally(ctx, b, item.src_slot, area[j], SH_ELEM_APOPTOSIS, atk * item.extra);
                }
                echo_on_hit(ctx, b, item.target_slot);
                break;
            }
            case SH_EDELAY_SPAWN_REPLACE: {
                int32_t cnt = (item.count > 0) ? item.count : 1;
                for (int32_t k = 0; k < cnt; k++) {
                    double off = (cnt > 1) ? ((double)k - (double)(cnt - 1) * 0.5) * 0.2 : 0.0;
                    spawn_child_enemy(ctx, b, NULL, item.spawn_key, item.x + off, item.y, false,
                                      false, 1.0, item.amount, 0, -1, 0, 0.0, 0.0);
                }
                break;
            }
            case SH_EDELAY_MNCTUR_RUN: {
                if (!src || !sext || sext->i[0] != 1) break;
                if (src->hidden || (sh_unit_stats_fast(b, src)->flags & SH_FLAG_STUN)) {
                    sext->i[0] = 0;
                    break;
                }
                sext->i[0] = 2; /* run mode */
                release_enemy_blocker(b, src);
                add_simple_buff(b, src, sh_key_hash("reg:mncturRun"), INFINITY, false, false,
                                SH_FLAG_UNBLOCKABLE | SH_FLAG_DISARM | SH_FLAG_NO_MOVE,
                                0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
                break;
            }
            case SH_EDELAY_BDGUAD_SHOT: {
                if (!src) break;
                if (valid_slot(b, item.target_slot) && b->units[item.target_slot].alive &&
                    b->units[item.target_slot].deploy_seq == item.target_deploy_seq) {
                    hurt_ally(b, item.src_slot, item.target_slot,
                              sh_unit_stats_fast(b, src)->atk * item.amount, SH_DMG_PHYS, false);
                }
                break;
            }
            case SH_EDELAY_HUSK_START: {
                if (!src || !sext || sext->phase != 3) break;
                rebirth_cooldowns(sext);
                if (sext->kind == SH_EK_REGEN) {
                    int32_t blk = (int32_t)enemy_bb(ctx, src, "Aura.max_damage_block_cnt", 5.0);
                    double r2 = 1.8 * 1.8 + 1e-6;
                    for (int32_t j = 0; j < b->enemy_count; j++) {
                        int32_t os = b->enemy_slots[j];
                        if (os == item.src_slot) continue;
                        ShUnit *o = &b->units[os];
                        if (o->alive && dist2_pts(o->x, o->y, src->x, src->y) <= r2) {
                            grant_hit_shield(b, o, blk);
                        }
                    }
                }
                break;
            }
            case SH_EDELAY_HUSK_REVIVE: {
                if (src && sext && sext->phase == 3) finish_husk_revive(ctx, b, item.src_slot);
                break;
            }
            case SH_EDELAY_STATUE_FLY: {
                if (!src || !sext || sext->phase != 1) break;
                sext->phase = 2;
                src->motion = SH_MOTION_FLY;
                sext->atk_dmg_type_override = SH_DMG_ARTS;
                if (src->spawn_idx >= 0 && b->spawns && src->spawn_idx < b->spawn_count) {
                    if (sext->f[4] > 0.0) b->spawns[src->spawn_idx].base.range_radius = sext->f[4];
                    b->spawns[src->spawn_idx].profile.no_attack = sext->no_attack_saved;
                    b->spawns[src->spawn_idx].profile.dmg_type = SH_DMG_ARTS;
                    b->spawns[src->spawn_idx].profile.ranged = true;
                    b->spawns[src->spawn_idx].base.melee_apply = false;
                    src->is_ranged_enemy = true;
                }
                add_simple_buff(b, src, sh_key_hash("ab:flight"), INFINITY, true, false, SH_FLAG_NO_DISPLACE,
                                0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
                if (src->route_idx >= 0 && b->routes) b->routes[src->route_idx].plan_valid = false;
                sh_enemies_full_set_form(ctx, b, item.src_slot, SH_EFORM_FLYING);
                break;
            }
            case SH_EDELAY_TRANSLATOR_FINISH: {
                if (!src || !sext || sext->phase != 1) break;
                sext->phase = 2;
                remove_buff_by_key(b, src, sh_key_hash("ab:origin"));
                sext->immune_mask = 0;
                int32_t form_id = sext->i[0]; /* 1=fuchou, 2=shushi, 3=youling */
                double hp_f = 0.0, atk_f = 0.0, def_f = 0.0, res_f = 0.0, ms_d = 0.0, bat_d = 0.0, mass_d = 0.0;
                if (form_id == 1) {
                    hp_f = enemy_bb(ctx, src, "Mode_Fuchou_Passive.max_hp", 4000.0);
                    atk_f = enemy_bb(ctx, src, "Mode_Fuchou_Passive.atk", 500.0);
                    def_f = enemy_bb(ctx, src, "Mode_Fuchou_Passive.def", 250.0);
                    res_f = enemy_bb(ctx, src, "Mode_Fuchou_Passive.magic_resistance", 20.0);
                    ms_d = enemy_bb(ctx, src, "Mode_Fuchou_Passive.move_speed", -0.55);
                    bat_d = enemy_bb(ctx, src, "Mode_Fuchou_Passive.base_attack_time", 1.3);
                    mass_d = enemy_bb(ctx, src, "Mode_Fuchou_Passive.mass_level", 1.0);
                } else if (form_id == 2) {
                    hp_f = enemy_bb(ctx, src, "Mode_Shushi_Passive.max_hp", 2000.0);
                    atk_f = enemy_bb(ctx, src, "Mode_Shushi_Passive.atk", 300.0);
                    def_f = enemy_bb(ctx, src, "Mode_Shushi_Passive.def", 200.0);
                    res_f = enemy_bb(ctx, src, "Mode_Shushi_Passive.magic_resistance", 30.0);
                    ms_d = enemy_bb(ctx, src, "Mode_Shushi_Passive.move_speed", -0.4);
                    bat_d = enemy_bb(ctx, src, "Mode_Shushi_Passive.base_attack_time", 3.0);
                    mass_d = enemy_bb(ctx, src, "Mode_Shushi_Passive.mass_level", 1.0);
                }
                const ShUnitBase *ub = sh_unit_base_ro(b, src);
                double base_ms = (ub && ub->move_speed > 0.0) ? ub->move_speed : 1.0;
                double base_bat = (ub && ub->bat > 0.0) ? ub->bat : 1.0;
                double add_v[SH_ADD_COUNT] = {0};
                double mul_v[SH_MUL_COUNT] = {0};
                add_v[SH_ADD_HP_FLAT] = hp_f;
                add_v[SH_ADD_ATK_FLAT] = atk_f;
                add_v[SH_ADD_DEF_FLAT] = def_f;
                add_v[SH_ADD_RES_FLAT] = res_f;
                add_v[SH_ADD_BAT_PCT] = bat_d / base_bat;
                add_v[SH_ADD_MASS_FLAT] = mass_d;
                mul_v[SH_MUL_MOVE] = (1.0 + ms_d / base_ms > 0.0) ? (1.0 + ms_d / base_ms) : 0.0;
                add_simple_buff(b, src, sh_key_hash("ab:form"), INFINITY, true, true,
                                (form_id == 3) ? SH_FLAG_UNBLOCKABLE : 0u,
                                (1u << SH_ADD_HP_FLAT) | (1u << SH_ADD_ATK_FLAT) |
                                (1u << SH_ADD_DEF_FLAT) | (1u << SH_ADD_RES_FLAT) |
                                (1u << SH_ADD_BAT_PCT) | (1u << SH_ADD_MASS_FLAT), add_v,
                                (1u << SH_MUL_MOVE), mul_v, SH_REFRESH_REPLACE, 1);
                if (form_id != 3) {
                    bool is_melee = (form_id == 1);
                    sext->atk_dmg_type_override = is_melee ? SH_DMG_PHYS : SH_DMG_ARTS;
                    if (src->spawn_idx >= 0 && b->spawns && src->spawn_idx < b->spawn_count) {
                        b->spawns[src->spawn_idx].profile.no_attack = false;
                        b->spawns[src->spawn_idx].profile.dmg_type = (uint8_t)sext->atk_dmg_type_override;
                        b->spawns[src->spawn_idx].profile.max_targets = is_melee ? 1 : 2;
                        b->spawns[src->spawn_idx].base.melee_apply = is_melee;
                        b->spawns[src->spawn_idx].profile.ranged = !is_melee;
                        src->is_ranged_enemy = !is_melee;
                    }
                    src->atk_cd = 0.0;
                }
                invalidate_enemy_route(b, src);
                sh_unit_mark_dirty(src);
                src->hp = sh_unit_stats(b, src)->max_hp;
                break;
            }
            case SH_EDELAY_BLADE_REPLACE: {
                if (!src || !sext || sext->phase != 2) break;
                sext->phase = 3;
                src->motion = SH_MOTION_FLY;
                double hx = sext->f[0], hy = sext->f[1];
                spawn_child_enemy(ctx, b, src, sext->enemy_key, hx, hy, true, true,
                                  1.0, 0.0, 0, -1, 0, src->hp, 0.0);
                sh_battle_kill_unit(b, item.src_slot, -1);
                break;
            }
            case SH_EDELAY_BOOMER_LIGHT: {
                if (!src || !sext || sext->phase != 1) break;
                sext->phase = 2;
                double add_v[SH_ADD_COUNT] = {0};
                add_v[SH_ADD_MOVE_FLAT] = enemy_bb(ctx, src, "Light.move_speed", 0.7);
                add_v[SH_ADD_MASS_FLAT] = enemy_bb(ctx, src, "Light.mass_level", -2.0);
                add_simple_buff(b, src, sh_key_hash("reg:boomerLight"), INFINITY, true, false, 0,
                                (1u << SH_ADD_MOVE_FLAT) | (1u << SH_ADD_MASS_FLAT), add_v,
                                0, NULL, SH_REFRESH_REPLACE, 1);
                break;
            }
            default:
                break;
        }
    }
}

/* =========================================================================
 * Boss / Regulation Boss Helper Spawners
 * ========================================================================= */

static int32_t find_nearest_enemy_kind(const ShBattle *b, int32_t self_slot,
                                       ShEnemyFullCtx *ctx, ShEnemyHandlerKind kind) {
    if (!b || !ctx || !valid_slot(b, self_slot)) return -1;
    const ShUnit *self = &b->units[self_slot];
    int32_t best = -1;
    double bd = INFINITY;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t os = b->enemy_slots[i];
        if (os == self_slot) continue;
        const ShUnit *o = &b->units[os];
        if (!o->alive) continue;
        const ShEnemyExtState *ox = sh_enemies_full_get_ext(ctx, b, os);
        if (!ox || ox->kind != (uint16_t)kind) continue;
        double d = dist_pts(o->x, o->y, self->x, self->y);
        if (d < bd) { bd = d; best = os; }
    }
    return best;
}

static bool is_spring_kind(uint16_t kind) {
    return kind == SH_EK_BOSS_SPRING_ARTS || kind == SH_EK_BOSS_SPRING_ELEM || kind == SH_EK_BOSS_SPRING_HITS;
}

static void boss_spring_raise(ShEnemyFullCtx *ctx, ShBattle *b, int32_t eslot, ShEnemyExtState *ext) {
    ShUnit *e = &b->units[eslot];
    ext->spring_up = true;
    const ShEnemyRegEntry *reg = ext_reg(ext);
    if (ext->kind == SH_EK_BOSS_SPRING_ARTS) {
        double sr = enemy_bb(ctx, e, "1.shield_ratio", reg ? reg->p[0] : 0.005);
        double sh = sh_unit_stats_fast(b, e)->max_hp * sr;
        ext->arts_barrier_max = sh;
        ext->arts_barrier = 0.0; /* handled by native post-RES arts shield buff */
        if (sh > 0.0) {
            ShBuff bf;
            memset(&bf, 0, sizeof(bf));
            bf.key_hash = sh_key_hash("boss:springShield");
            bf.source_uid = eslot;
            bf.duration = INFINITY;
            bf.stacks = 1; bf.max_stacks = 1;
            bf.refresh = SH_REFRESH_REPLACE;
            bf.persist = true; bf.visible = true;
            bf.shield = sh;
            bf.shield_type_mask = (uint8_t)(1u << SH_DMG_ARTS);
            sh_unit_add_buff(b, e, &bf);
        }
    } else if (ext->kind == SH_EK_BOSS_SPRING_HITS) {
        ext->shield_hits = (int32_t)enemy_bb(ctx, e, "1.block_damage_max_times", reg ? reg->p[0] : 5.0);
        grant_hit_shield(b, e, ext->shield_hits);
    }
    if (ext->kind != SH_EK_BOSS_SPRING_ARTS) {
        ext->atk_count = 0;
        remove_buff_by_key(b, e, sh_key_hash("boss:springRegen"));
    }
}

static void boss_spring_drop(ShEnemyFullCtx *ctx, ShBattle *b, int32_t eslot, ShEnemyExtState *ext) {
    ShUnit *e = &b->units[eslot];
    ext->spring_up = false;
    ext->spring_down_at = b->time;
    ext->arts_barrier = 0.0;
    ext->shield_hits = 0;
    remove_buff_by_key(b, e, sh_key_hash("boss:springShield"));
    remove_buff_by_key(b, e, sh_key_hash("ab:hitShield"));
    double regen = enemy_bb(ctx, e, "1.regenerate_duration", 25.0);
    if (ext->kind != SH_EK_BOSS_SPRING_ARTS && regen > 0.0) {
        sh_unit_apply_status_ex(b, e, SH_STATUS_SILENCE, regen, 0.0, eslot, true, false);
    }
}

static void reg_mech_spawn_armors(ShEnemyFullCtx *ctx, ShBattle *b, int32_t boss_slot) {
    ShUnit *boss = &b->units[boss_slot];
    for (int32_t i = 0; i < 2; i++) {
        int32_t dir = (i == 0) ? -1 : 1;
        spawn_child_enemy(ctx, b, boss, "enemy_9027_acfnca", boss->x + (double)dir, boss->y,
                          true, true, 1.0, 0.0, 0, boss_slot, dir, 0.0, 0.0);
    }
}

static void reg_mech_kill_armors(ShEnemyFullCtx *ctx, ShBattle *b, int32_t boss_id) {
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t os = b->enemy_slots[i];
        ShEnemyExtState *ox = sh_enemies_full_get_ext(ctx, b, os);
        if (ox && ox->kind == SH_EK_REGBOSS_ARMOR && ox->link_id == boss_id && b->units[os].alive) {
            sh_battle_kill_unit(b, os, -1);
        }
    }
}

static void reg_tail_enter_form2(ShEnemyFullCtx *ctx, ShBattle *b, int32_t eslot, ShEnemyExtState *ext) {
    if (ext->phase >= 2) return;
    ext->phase = 2;
    ShUnit *e = &b->units[eslot];
    remove_buff_by_key(b, e, sh_key_hash("reg:untarget"));
    sh_enemies_full_set_form(ctx, b, eslot, SH_EFORM_FORM2);
    ctx->boss_phase_shifts++;
    /* Redirect other alive enemies toward Tail */
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t os = b->enemy_slots[i];
        if (os == eslot) continue;
        ShUnit *o = &b->units[os];
        if (o->alive && o->route_idx >= 0 && b->routes) {
            ShRoute *r = &b->routes[o->route_idx];
            r->end_x = (double)iround_coord(e->x);
            r->end_y = (double)iround_coord(e->y);
            r->plan_valid = false;
        }
    }
}

/* =========================================================================
 * Skill Readiness & Execution Dispatcher
 * ========================================================================= */

static bool enemy_skill_cond(ShEnemyFullCtx *ctx, ShBattle *b, int32_t eslot,
                             ShEnemyExtState *ext, const ShEnemySkillSlot *sk) {
    ShUnit *e = &b->units[eslot];
    int32_t tmp[SH_MAX_ALLIES];
    const ShUnitBase *ub = sh_unit_base_ro(b, e);
    double rr = (ub && ub->range_radius > 0.0) ? ub->range_radius : 2.5;

    switch ((ShEnemyHandlerKind)ext->kind) {
        case SH_EK_CROSSBOW:
        case SH_EK_REG_GUNSHO: {
            for (int32_t i = 0; i < b->ally_count; i++) {
                ShUnit *u = &b->units[b->ally_slots[i]];
                if (!can_target_ally(b, e, u, true)) continue;
                if ((fabs(u->y - e->y) < 0.5 || fabs(u->x - e->x) < 0.5) &&
                    dist_pts(u->x, u->y, e->x, e->y) <= 6.0 + 1e-9) return true;
            }
            return false;
        }
        case SH_EK_JAZZ: {
            if (enemy_is_stealthed(b, e)) return false;
            if (ext->i[0] > 0) return false; /* already channeling */
            return collect_targets_near(b, e, e->x, e->y, rr, true, tmp, SH_MAX_ALLIES) > 0;
        }
        case SH_EK_DEATH_EYE: {
            return collect_targets_near(b, e, e->x, e->y, rr, true, tmp, SH_MAX_ALLIES) > 0;
        }
        case SH_EK_BOMBD: {
            if (sk->flags & SH_ESK_FLAG_ONCE_DONE) return false;
            return collect_targets_near(b, e, e->x, e->y, rr > 0.0 ? rr : 2.0, true, tmp, SH_MAX_ALLIES) > 0;
        }
        case SH_EK_BLACK_CLOUD: {
            if (sk->sub_id == 0) {
                /* KillOthers: flying normal enemy within 3.75 */
                double r2 = 3.75 * 3.75 + 1e-6;
                for (int32_t i = 0; i < b->enemy_count; i++) {
                    int32_t os = b->enemy_slots[i];
                    if (os == eslot) continue;
                    ShUnit *o = &b->units[os];
                    if (!o->alive || o->hidden || !sh_unit_is_flying_fast(b, o) || o->is_boss) continue;
                    const ShUnitBase *oub = sh_unit_base_ro(b, o);
                    if (oub && oub->rank != SH_RANK_NORMAL) continue;
                    if (sh_unit_find_buff(b, o, sh_key_hash("ab:devoured")) >= 0) continue;
                    if (dist2_pts(o->x, o->y, e->x, e->y) <= r2) return true;
                }
                return false;
            }
            /* FireWeapon: needs ammo >= 1 & any target */
            return ext->i[0] >= 1 && collect_all_targets(b, e, tmp, SH_MAX_ALLIES) > 0;
        }
        case SH_EK_STMGUN: {
            return collect_targets_near(b, e, e->x, e->y, rr + SH_ALLY_COLLIDER_RADIUS, true, tmp, SH_MAX_ALLIES) > 0;
        }
        case SH_EK_TRSLIM:
            return unit_hp_ratio(b, e) < 0.5;
        case SH_EK_CROWNS:
        case SH_EK_BALLOON:
            return e->blocked_by >= 0;
        case SH_EK_CQBW: {
            double r = enemy_bb(ctx, e, "range_radius", 2.5);
            return collect_targets_near(b, e, e->x, e->y, r, true, tmp, SH_MAX_ALLIES) > 0;
        }
        case SH_EK_MOUSEK:
            return collect_all_targets(b, e, tmp, SH_MAX_ALLIES) > 0;
        case SH_EK_DEKGHT:
            return e->blocked_by >= 0 && valid_slot(b, e->blocked_by) && b->units[e->blocked_by].alive;
        case SH_EK_DEKGHT_2:
            return collect_targets_near(b, e, e->x, e->y, rr, true, tmp, SH_MAX_ALLIES) > 0;
        case SH_EK_REID:
            return e->blocked_by < 0 && collect_targets_near(b, e, e->x, e->y, 3.0, true, tmp, SH_MAX_ALLIES) > 0;
        case SH_EK_ROCKMAN: {
            int32_t n = collect_targets_near(b, e, e->x, e->y, rr, true, tmp, SH_MAX_ALLIES);
            for (int32_t i = 0; i < n; i++) {
                if (!(sh_unit_stats_fast(b, &b->units[tmp[i]])->flags & SH_FLAG_STUN)) return true;
            }
            return false;
        }
        case SH_EK_SMSHA: {
            double r2 = (rr > 0.0 ? rr : 3.5) * (rr > 0.0 ? rr : 3.5);
            for (int32_t i = 0; i < b->enemy_count; i++) {
                int32_t os = b->enemy_slots[i];
                if (os != eslot && b->units[os].alive &&
                    dist2_pts(b->units[os].x, b->units[os].y, e->x, e->y) <= r2) return true;
            }
            return false;
        }
        case SH_EK_XI: {
            if (sk->sub_id == 0) return ext->phase < 2;
            if (sk->sub_id == 1) return ext->phase >= 2;
            return collect_all_targets(b, e, tmp, SH_MAX_ALLIES) > 0;
        }
        case SH_EK_BLKSWB: {
            if (sk->sub_id == 0) return ext->phase < 2 && e->blocked_by >= 0;
            if (sk->sub_id == 1) return ext->phase >= 2 && e->blocked_by >= 0;
            if (sk->sub_id == 2) return ext->phase < 2 && collect_targets_near(b, e, e->x, e->y, 1.5, true, tmp, SH_MAX_ALLIES) > 0;
            return ext->phase >= 2 && collect_targets_near(b, e, e->x, e->y, 1.5, true, tmp, SH_MAX_ALLIES) > 0;
        }
        case SH_EK_WLFMSTER: {
            if (ext->phase >= 2 || b->time < ext->f[3]) return false;
            for (int32_t i = 0; i < SH_ENEMY_FULL_MAX_DOTS; i++) {
                if (ctx->dots[i].active && ctx->dots[i].kind == SH_EDOT_FEAR_CAGE) return false;
            }
            int32_t n = collect_all_targets(b, e, tmp, SH_MAX_ALLIES);
            for (int32_t i = 0; i < n; i++) {
                if (b->units[tmp[i]].kind == SH_KIND_OP) return true;
            }
            return false;
        }
        case SH_EK_XDELK:
            return ext->i[0] == 0 && e->blocked_by >= 0 && valid_slot(b, e->blocked_by) && b->units[e->blocked_by].alive;
        case SH_EK_BOSS_HELM: {
            if (sk->sub_id == 0) {
                int32_t n = collect_targets_near(b, e, e->x, e->y, rr > 0.0 ? rr : 8.0, true, tmp, SH_MAX_ALLIES);
                for (int32_t i = 0; i < n; i++) if (b->units[tmp[i]].kind == SH_KIND_OP) return true;
                return false;
            }
            return true;
        }
        case SH_EK_BOSS_BLADE: {
            if (ext->phase != 0) return false;
            int32_t n = collect_all_targets(b, e, tmp, SH_MAX_ALLIES);
            for (int32_t i = 0; i < n; i++) if (b->units[tmp[i]].kind == SH_KIND_OP) return true;
            return false;
        }
        case SH_EK_BOSS_GUN: {
            if (sk->sub_id == 0) {
                if (ext->i[2] != 0) return false; /* already charging */
                int32_t n = collect_all_targets(b, e, tmp, SH_MAX_ALLIES);
                for (int32_t i = 0; i < n; i++) if (b->units[tmp[i]].ground) return true;
                return false;
            }
            /* 末日布道: any alive spring */
            for (int32_t i = 0; i < b->enemy_count; i++) {
                ShEnemyExtState *ox = sh_enemies_full_get_ext(ctx, b, b->enemy_slots[i]);
                if (ox && is_spring_kind(ox->kind) && b->units[b->enemy_slots[i]].alive) return true;
            }
            return false;
        }
        case SH_EK_BOSS_PIPE: {
            for (int32_t i = 0; i < b->enemy_count; i++) {
                ShEnemyExtState *ox = sh_enemies_full_get_ext(ctx, b, b->enemy_slots[i]);
                if (ox && ox->kind == SH_EK_BOSS_ECHO && ox->i[0] == 0 && b->units[b->enemy_slots[i]].alive) return true;
            }
            return false;
        }
        case SH_EK_BOSS_STRING: {
            for (int32_t i = 0; i < b->enemy_count; i++) {
                ShEnemyExtState *ox = sh_enemies_full_get_ext(ctx, b, b->enemy_slots[i]);
                if (ox && ox->kind == SH_EK_BOSS_ECHO && ox->i[0] == 1 && b->units[b->enemy_slots[i]].alive) return true;
            }
            return false;
        }
        case SH_EK_BOSS_QUINTUS: {
            if (sk->sub_id == 2) return ext->i[0] < 7; /* SummonTentac: 7 branch phases max */
            if (sk->sub_id == 3) return ext->phase >= 2; /* Doom only in stage 2 (3rd form) */
            return true;
        }
        case SH_EK_BOSS_LUCIEN:
        case SH_EK_BOSS_PHANTOM: {
            if (sk->sub_id == 0) return collect_targets_near(b, e, e->x, e->y, SH_EF_LUCIEN_AOE_RADIUS, true, tmp, SH_MAX_ALLIES) > 0;
            return e->blocked_by >= 0;
        }
        case SH_EK_BOSS_LION: {
            if (sk->sub_id == 0) {
                double cost = (ext->f[1] > 0.0) ? ext->f[1] : 25.0;
                return ext->sp >= cost && collect_targets_near(b, e, e->x, e->y, rr > 0.0 ? rr : 3.4, true, tmp, SH_MAX_ALLIES) > 0;
            }
            return true;
        }
        case SH_EK_BOSS_DEER: {
            if (sk->sub_id == 0) return collect_all_targets(b, e, tmp, SH_MAX_ALLIES) > 0;
            return true;
        }
        case SH_EK_REG_BDGUAD: {
            double r = enemy_bb(ctx, e, "projectile_range", 1.1);
            for (int32_t i = 0; i < b->ally_count; i++) {
                ShUnit *u = &b->units[b->ally_slots[i]];
                if (!u->alive) continue;
                if ((fabs(u->y - e->y) < 0.5 || fabs(u->x - e->x) < 0.5) &&
                    dist_pts(u->x, u->y, e->x, e->y) <= r + 1e-9) return true;
            }
            return false;
        }
        case SH_EK_REG_LRWZRD:
            return ext->i[0] > 0 && ext->i[1] == 0 && collect_targets_near(b, e, e->x, e->y, rr > 0.0 ? rr : 1.7, true, tmp, SH_MAX_ALLIES) > 0;
        case SH_EK_REG_MNCTUR:
            return ext->i[0] == 0 && e->blocked_by < 0 && collect_all_targets(b, e, tmp, SH_MAX_ALLIES) > 0;
        case SH_EK_REGBOSS_MECH: {
            if (sk->sub_id == 2) return b->ally_count > 0;
            return true;
        }
        case SH_EK_REGBOSS_BEAST:
            return e->blocked_by >= 0;
        default:
            return true;
    }
}

static void fire_enemy_skill(ShEnemyFullCtx *ctx, ShBattle *b, int32_t eslot,
                             ShEnemyExtState *ext, ShEnemySkillSlot *sk) {
    ShUnit *e = &b->units[eslot];
    const ShUnitStats *es = sh_unit_stats_fast(b, e);
    const ShUnitBase *ub = sh_unit_base_ro(b, e);
    double rr = (ub && ub->range_radius > 0.0) ? ub->range_radius : 2.5;
    int32_t tmp[SH_MAX_ALLIES];

    sk->casts++;
    double reset_cd = sk->cd + (sk->clip > 0.0 ? sk->clip : 0.0);
    sk->left = (reset_cd > SH_TICK) ? reset_cd : SH_TICK;
    if (ext->family == SH_EFAM_BOSS || ext->family == SH_EFAM_REGULATION_BOSS) {
        ctx->boss_skill_casts++;
    }

    switch ((ShEnemyHandlerKind)ext->kind) {
        case SH_EK_CROSSBOW: {
            int32_t best = -1;
            double bd = INFINITY;
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t as = b->ally_slots[i];
                ShUnit *u = &b->units[as];
                if (!can_target_ally(b, e, u, true)) continue;
                if (!(fabs(u->y - e->y) < 0.5 || fabs(u->x - e->x) < 0.5)) continue;
                double d = dist_pts(u->x, u->y, e->x, e->y);
                if (d <= 6.0 + 1e-9 && d < bd) { bd = d; best = as; }
            }
            if (best < 0) break;
            double dx = (b->units[best].x > e->x + 0.5) ? 1.0 : ((b->units[best].x < e->x - 0.5) ? -1.0 : 0.0);
            double dy = (b->units[best].y > e->y + 0.5) ? 1.0 : ((b->units[best].y < e->y - 0.5) ? -1.0 : 0.0);
            add_simple_buff(b, e, sh_key_hash("ab:revealed"), 2.5, false, false, SH_FLAG_REVEAL,
                            0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            add_simple_buff(b, e, sh_key_hash("ab:aim"), 2.5, false, false, SH_FLAG_NO_MOVE | SH_FLAG_DISARM,
                            0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            ShEnemyDelayed *d = alloc_delayed(ctx);
            if (d) {
                d->kind = SH_EDELAY_CROSSBOW_BOLT;
                d->src_slot = eslot; d->src_id = e->id;
                d->due = b->time + 1.4;
                d->dx = dx; d->dy = dy;
                d->radius = 6.0;
                d->amount = enemy_bb(ctx, e, "atk_scale", 1.0);
                d->dmg_type = SH_DMG_ARTS;
                d->status_id = SH_STATUS_STUN;
                d->status_dur = enemy_bb(ctx, e, "stun", 5.0);
            }
            break;
        }
        case SH_EK_JAZZ: {
            int32_t n = collect_targets_near(b, e, e->x, e->y, rr, true, tmp, SH_MAX_ALLIES);
            if (n <= 0) break;
            sort_by_priority(b, e, tmp, n);
            int32_t t = tmp[0];
            double dur = enemy_bb(ctx, e, "enemy_cnvsax[cd].duration", 10.6);
            double iv = enemy_bb(ctx, e, "hit_interval", 0.5);
            if (!(dur > 0.0) || !(iv > 0.0)) break;
            int32_t ticks = (int32_t)floor(dur / iv + 1e-9);
            if (ticks < 1) ticks = 1;
            add_simple_buff(b, e, sh_key_hash("ab:channel"), dur, false, false, SH_FLAG_DISARM | SH_FLAG_NO_MOVE,
                            0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            ext->i[0] = ticks;        /* remaining ticks */
            ext->i[1] = t;            /* locked target slot */
            ext->i[2] = b->units[t].deploy_seq;
            ext->f[0] = iv;
            ext->f[1] = 0.0;          /* channel acc */
            break;
        }
        case SH_EK_INVIS_SHIELD: {
            double dur = enemy_bb(ctx, e, "InvisibleShield.duration", 3.0);
            double r = (rr > 0.0) ? rr : 2.0;
            double r2 = r * r + 1e-6;
            for (int32_t i = 0; i < b->enemy_count; i++) {
                int32_t os = b->enemy_slots[i];
                if (os == eslot) continue;
                ShUnit *o = &b->units[os];
                if (!o->alive || dist2_pts(o->x, o->y, e->x, e->y) > r2) continue;
                ShBuff bf;
                memset(&bf, 0, sizeof(bf));
                bf.key_hash = sh_key_hash("ab:veiled");
                bf.source_uid = eslot;
                bf.duration = dur;
                bf.stacks = 1; bf.max_stacks = 1;
                bf.refresh = SH_REFRESH_REPLACE;
                bf.visible = true;
                bf.flags = SH_FLAG_STEALTH;
                bf.stealth_restore = 0.0;
                sh_unit_add_buff(b, o, &bf);
            }
            break;
        }
        case SH_EK_DEATH_EYE: {
            int32_t n = collect_targets_near(b, e, e->x, e->y, rr, true, tmp, SH_MAX_ALLIES);
            if (n <= 0) break;
            sort_by_priority(b, e, tmp, n);
            int32_t t = tmp[0];
            double dur = enemy_bb(ctx, e, "hit_duration", 8.0);
            if (!(dur > 0.0)) break;
            add_simple_buff(b, e, sh_key_hash("ab:channel"), dur, false, false, SH_FLAG_DISARM | SH_FLAG_NO_MOVE,
                            0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            ext->i[0] = (int32_t)floor(dur + 0.5);
            ext->i[1] = t;
            ext->i[2] = b->units[t].deploy_seq;
            ext->f[0] = 0.0; /* acc */
            break;
        }
        case SH_EK_BOMBD: {
            int32_t n = collect_targets_near(b, e, e->x, e->y, rr > 0.0 ? rr : 2.0, true, tmp, SH_MAX_ALLIES);
            if (n <= 0) break;
            sort_by_priority(b, e, tmp, n);
            int32_t t = tmp[0];
            sk->cd = INFINITY;
            sk->left = INFINITY;
            sk->flags |= SH_ESK_FLAG_ONCE_DONE;
            e->pause_until = b->time + SH_EF_BOMBD_RELEASE + 10.0 + SH_EF_BOMBD_POST_DELAY;
            ext->i[0] = 1; /* pending release */
            ShEnemyDelayed *d = alloc_delayed(ctx);
            if (d) {
                d->kind = SH_EDELAY_BOMBD_RELEASE;
                d->src_slot = eslot; d->src_id = e->id;
                d->target_slot = t; d->target_deploy_seq = b->units[t].deploy_seq;
                d->x = b->units[t].x; d->y = b->units[t].y;
                d->due = b->time + SH_EF_BOMBD_RELEASE;
                d->extra = enemy_bb(ctx, e, "move_speed", 2.0);
            }
            break;
        }
        case SH_EK_ROAR: {
            double dur = enemy_bb(ctx, e, "duration", 15.0);
            double aspd = enemy_bb(ctx, e, "attack_speed", -30.0);
            int32_t n = collect_field_allies(b, e, true, tmp, SH_MAX_ALLIES);
            double add_v[SH_ADD_COUNT] = {0};
            add_v[SH_ADD_ASPD] = aspd;
            for (int32_t i = 0; i < n; i++) {
                add_simple_buff(b, &b->units[tmp[i]], sh_key_hash("ab:roar"), dur, false, true, 0,
                                (1u << SH_ADD_ASPD), add_v, 0, NULL, SH_REFRESH_EXTEND, 1);
            }
            break;
        }
        case SH_EK_BLACK_CLOUD: {
            if (sk->sub_id == 0) {
                /* KillOthers: devour up to 3 normal flyers within 3.75 */
                double dur = enemy_bb(ctx, e, "duration", 4.0);
                double r2 = 3.75 * 3.75 + 1e-6;
                int32_t prey[3] = { -1, -1, -1 };
                double pdist[3] = { INFINITY, INFINITY, INFINITY };
                int32_t pn = 0;
                for (int32_t i = 0; i < b->enemy_count; i++) {
                    int32_t os = b->enemy_slots[i];
                    if (os == eslot) continue;
                    ShUnit *o = &b->units[os];
                    if (!o->alive || o->hidden || !sh_unit_is_flying_fast(b, o) || o->is_boss) continue;
                    const ShUnitBase *oub = sh_unit_base_ro(b, o);
                    if (oub && oub->rank != SH_RANK_NORMAL) continue;
                    if (sh_unit_find_buff(b, o, sh_key_hash("ab:devoured")) >= 0) continue;
                    double d2 = dist2_pts(o->x, o->y, e->x, e->y);
                    if (d2 > r2) continue;
                    if (pn < 3) { prey[pn] = os; pdist[pn] = d2; pn++; }
                    else {
                        int32_t worst = 0;
                        if (pdist[1] > pdist[worst]) worst = 1;
                        if (pdist[2] > pdist[worst]) worst = 2;
                        if (d2 < pdist[worst]) { prey[worst] = os; pdist[worst] = d2; }
                    }
                }
                if (pn <= 0) break;
                add_simple_buff(b, e, sh_key_hash("ab:grabbing"), dur, false, false,
                                SH_FLAG_BIND | SH_FLAG_NO_MOVE, 0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
                for (int32_t i = 0; i < pn; i++) {
                    ShUnit *o = &b->units[prey[i]];
                    add_simple_buff(b, o, sh_key_hash("ab:devoured"), dur + 0.5, false, true,
                                    SH_FLAG_BIND | SH_FLAG_NO_MOVE | SH_FLAG_DISARM,
                                    0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
                    ShEnemyDelayed *dl = alloc_delayed(ctx);
                    if (dl) {
                        dl->kind = SH_EDELAY_DEVOUR_KILL;
                        dl->src_slot = eslot; dl->src_id = e->id;
                        dl->target_slot = prey[i]; dl->target_deploy_seq = o->id;
                        dl->due = b->time + 0.5 + dur;
                    }
                }
            } else {
                /* FireWeapon: spend all ammo */
                int32_t hits = ext->i[0];
                if (hits <= 0) break;
                ext->i[0] = 0;
                double scale = enemy_bb(ctx, e, "atk_scale", 1.3);
                for (int32_t k = 0; k < hits; k++) {
                    int32_t n = collect_all_targets(b, e, tmp, SH_MAX_ALLIES);
                    if (n <= 0) break;
                    int32_t pick = tmp[sh_rng_int(&b->rng, n)];
                    hurt_ally(b, eslot, pick, es->atk * scale, SH_DMG_PHYS, false);
                }
            }
            break;
        }
        case SH_EK_BORN_BUGS: {
            spawn_children(ctx, b, e, "enemy_1269_nhfly", 3, false, 0.0);
            break;
        }
        case SH_EK_STMGUN: {
            int32_t n = collect_targets_near(b, e, e->x, e->y, rr + SH_ALLY_COLLIDER_RADIUS, true, tmp, SH_MAX_ALLIES);
            if (n <= 0) break;
            int32_t lock = tmp[0];
            double best_hp = sh_unit_stats_fast(b, &b->units[lock])->max_hp;
            for (int32_t i = 1; i < n; i++) {
                double mhp = sh_unit_stats_fast(b, &b->units[tmp[i]])->max_hp;
                if (mhp > best_hp) { best_hp = mhp; lock = tmp[i]; }
            }
            double scale = enemy_bb(ctx, e, "atk_scale", 0.55);
            add_simple_buff(b, e, sh_key_hash("ab:cannon"), 5.0, false, false, SH_FLAG_NO_DISPLACE,
                            0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            ext->i[0] = (int32_t)ext->immune_mask;
            ext->immune_mask |= SH_ESTAT_IMM_STUN | SH_ESTAT_IMM_FREEZE | SH_ESTAT_IMM_COLD |
                                SH_ESTAT_IMM_LEVITATE | SH_ESTAT_IMM_SLEEP;
            for (int32_t k = 1; k <= 10; k++) {
                ShEnemyDelayed *d = alloc_delayed(ctx);
                if (d) {
                    d->kind = SH_EDELAY_CANNON_SHOT;
                    d->src_slot = eslot; d->src_id = e->id;
                    d->x = (double)b->units[lock].tile_c;
                    d->y = (double)b->units[lock].tile_r;
                    d->amount = scale;
                    d->count = 11 - k;
                    d->due = b->time + 0.5 * (double)k;
                }
            }
            break;
        }
        case SH_EK_TRSLIM: {
            double dur = enemy_bb(ctx, e, "block_free_time", 3.0);
            double ms = enemy_bb(ctx, e, "move_speed", 1.5);
            double mul_v[SH_MUL_COUNT] = {0};
            mul_v[SH_MUL_MOVE] = 1.0 + ms;
            add_simple_buff(b, e, sh_key_hash("ab:run"), dur, false, true, SH_FLAG_UNBLOCKABLE,
                            0, NULL, (1u << SH_MUL_MOVE), mul_v, SH_REFRESH_REPLACE, 1);
            break;
        }
        case SH_EK_VTSK: {
            /* MultiCombat.times = 3 (do NOT call enemy_bb("times") which collides with Appear.times = 8) */
            const ShEnemyRegEntry *vreg = ext_reg(ext);
            ext->i[0] = vreg ? (int32_t)vreg->p[4] : 3;
            break;
        }
        case SH_EK_YMGTOP: {
            double dur = enemy_bb(ctx, e, "EndRotate.rotate_duration", 60.0);
            ext->f[0] = b->time + dur; /* spin_until */
            break;
        }
        case SH_EK_CROWNS: {
            double dist = enemy_bb(ctx, e, "dist", 1.5);
            sh_enemies_full_blink_forward(b, eslot, dist, NULL, NULL);
            break;
        }
        case SH_EK_CQBW: {
            double r = enemy_bb(ctx, e, "range_radius", 2.5);
            double scale = enemy_bb(ctx, e, "atk_scale", 1.8);
            int32_t n = collect_targets_near(b, e, e->x, e->y, r, true, tmp, SH_MAX_ALLIES);
            sort_by_priority(b, e, tmp, n);
            int32_t cnt = (unit_hp_ratio(b, e) < 0.5) ? 2 : 1;
            for (int32_t i = 0; i < cnt && i < n; i++) {
                ShEnemyDelayed *d = alloc_delayed(ctx);
                if (d) {
                    d->kind = SH_EDELAY_C4_BLAST;
                    d->src_slot = eslot; d->src_id = e->id;
                    d->target_slot = tmp[i]; d->target_deploy_seq = b->units[tmp[i]].deploy_seq;
                    d->x = b->units[tmp[i]].x; d->y = b->units[tmp[i]].y;
                    d->radius = 1.0; d->amount = scale;
                    d->due = b->time + 1.0;
                }
            }
            break;
        }
        case SH_EK_MOUSEK: {
            int32_t n = collect_all_targets(b, e, tmp, SH_MAX_ALLIES);
            if (n <= 0) break;
            if (sk->sub_id == 0) {
                /* DriftSand: highest maxHP + cross phys */
                int32_t best = tmp[0];
                double bm = sh_unit_stats_fast(b, &b->units[best])->max_hp;
                for (int32_t i = 1; i < n; i++) {
                    double m = sh_unit_stats_fast(b, &b->units[tmp[i]])->max_hp;
                    if (m > bm) { bm = m; best = tmp[i]; }
                }
                double dmg = enemy_bb(ctx, e, "damage", 800.0);
                int32_t area[SH_MAX_ALLIES];
                int32_t na = collect_area_allies_tiles(b, e, b->units[best].tile_r, b->units[best].tile_c,
                                                       false, 1, false, area, SH_MAX_ALLIES);
                for (int32_t i = 0; i < na; i++) hurt_ally(b, eslot, area[i], dmg, SH_DMG_PHYS, false);
            } else {
                /* SandStorm: lowest maxHP + radius 1 ATK down & arts DoT */
                int32_t best = tmp[0];
                double bm = sh_unit_stats_fast(b, &b->units[best])->max_hp;
                for (int32_t i = 1; i < n; i++) {
                    double m = sh_unit_stats_fast(b, &b->units[tmp[i]])->max_hp;
                    if (m < bm) { bm = m; best = tmp[i]; }
                }
                double dur = enemy_bb(ctx, e, "duration", 15.0);
                double dmg = 70.0;
                double atk_cut = enemy_bb(ctx, e, "atk", -0.7);
                int32_t area[SH_MAX_ALLIES];
                int32_t na = collect_area_allies(b, e, b->units[best].x, b->units[best].y, 1.0, false, area, SH_MAX_ALLIES);
                double add_v[SH_ADD_COUNT] = {0};
                add_v[SH_ADD_ATK_PCT] = atk_cut;
                for (int32_t i = 0; i < na; i++) {
                    ShUnit *u = &b->units[area[i]];
                    add_simple_buff(b, u, sh_key_hash("ab:sandStorm"), dur, false, true, 0,
                                    (1u << SH_ADD_ATK_PCT), add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
                    ShEnemyAllyDot *d = find_or_alloc_dot(ctx, area[i], u->deploy_seq,
                                                          SH_EDOT_SANDSTORM, sh_key_hash("ab:sandStorm"));
                    if (d) {
                        d->src_slot = eslot; d->src_id = e->id;
                        d->dmg_type = SH_DMG_ARTS; d->time_left = dur;
                        d->interval = 1.0; d->acc = 0.0; d->amount = dmg;
                    }
                }
            }
            break;
        }
        case SH_EK_MDROCK: {
            ext->arts_barrier = ext->arts_barrier_max;
            double add_v[SH_ADD_COUNT] = {0};
            add_v[SH_ADD_HP_PCT] = enemy_bb(ctx, e, "shield.max_hp", 0.5);
            add_v[SH_ADD_ASPD] = enemy_bb(ctx, e, "shield.attack_speed", 50.0);
            add_simple_buff(b, e, sh_key_hash("ab:rockPower"), INFINITY, true, true, 0,
                            (1u << SH_ADD_HP_PCT) | (1u << SH_ADD_ASPD), add_v,
                            0, NULL, SH_REFRESH_REPLACE, 1);
            break;
        }
        case SH_EK_DEKGHT: {
            if (e->blocked_by < 0 || !valid_slot(b, e->blocked_by)) break;
            ShUnit *bl = &b->units[e->blocked_by];
            double dur = enemy_bb(ctx, e, "duration", 4.0);
            double scale = enemy_bb(ctx, e, "dekght[aoe].atk_scale", 3.0);
            add_simple_buff(b, e, sh_key_hash("ab:charging"), dur, false, true, SH_FLAG_DISARM,
                            0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            ShEnemyDelayed *d = alloc_delayed(ctx);
            if (d) {
                d->kind = SH_EDELAY_CHARGE_BLAST;
                d->src_slot = eslot; d->src_id = e->id;
                d->x = (double)bl->tile_c; d->y = (double)bl->tile_r;
                d->amount = scale; d->dmg_type = SH_DMG_PHYS;
                d->due = b->time + dur;
            }
            break;
        }
        case SH_EK_DEKGHT_2: {
            int32_t n = collect_targets_near(b, e, e->x, e->y, rr, true, tmp, SH_MAX_ALLIES);
            sort_by_priority(b, e, tmp, n);
            double delay = enemy_bb(ctx, e, "dekght_2[aoe].interval", 2.5);
            double scale = enemy_bb(ctx, e, "dekght_2[aoe].atk_scale", 1.6);
            for (int32_t i = 0; i < n && i < 3; i++) {
                ShEnemyDelayed *d = alloc_delayed(ctx);
                if (d) {
                    d->kind = SH_EDELAY_TRIPLE_ARROW;
                    d->src_slot = eslot; d->src_id = e->id;
                    d->target_slot = tmp[i]; d->target_deploy_seq = b->units[tmp[i]].deploy_seq;
                    d->x = (double)b->units[tmp[i]].tile_c;
                    d->y = (double)b->units[tmp[i]].tile_r;
                    d->amount = scale; d->dmg_type = SH_DMG_ARTS;
                    d->due = b->time + delay;
                }
            }
            break;
        }
        case SH_EK_REID: {
            double dur = enemy_bb(ctx, e, "duration", 4.5);
            double ms = enemy_bb(ctx, e, "move_speed", 2.0);
            double mul_v[SH_MUL_COUNT] = {0};
            mul_v[SH_MUL_MOVE] = 1.0 + ms;
            add_simple_buff(b, e, sh_key_hash("ab:rush"), dur, false, true, 0,
                            0, NULL, (1u << SH_MUL_MOVE), mul_v, SH_REFRESH_REPLACE, 1);
            break;
        }
        case SH_EK_ROCKMAN: {
            int32_t n = collect_targets_near(b, e, e->x, e->y, rr, true, tmp, SH_MAX_ALLIES);
            sort_by_priority(b, e, tmp, n);
            for (int32_t i = 0; i < n; i++) {
                ShUnit *u = &b->units[tmp[i]];
                if (sh_unit_stats_fast(b, u)->flags & SH_FLAG_STUN) continue;
                hurt_ally(b, eslot, tmp[i], es->atk * enemy_bb(ctx, e, "atk_scale", 0.7), SH_DMG_PHYS, false);
                if (u->alive) {
                    sh_unit_apply_status(b, u, SH_STATUS_STUN, enemy_bb(ctx, e, "stun", 25.0), 0.0, eslot);
                }
                break;
            }
            break;
        }
        case SH_EK_BALLOON: {
            double dur = enemy_bb(ctx, e, "duration", 7.0);
            double ms = enemy_bb(ctx, e, "balloon_s[fly].move_speed", 0.5);
            double mul_v[SH_MUL_COUNT] = {0};
            mul_v[SH_MUL_MOVE] = 1.0 + ms;
            release_enemy_blocker(b, e);
            add_simple_buff(b, e, sh_key_hash("ab:takeoff"), dur, false, true,
                            SH_FLAG_UNBLOCKABLE | SH_FLAG_FLOAT | SH_FLAG_NO_DISPLACE,
                            0, NULL, (1u << SH_MUL_MOVE), mul_v, SH_REFRESH_REPLACE, 1);
            double brake_v[SH_MUL_COUNT] = {0};
            brake_v[SH_MUL_MOVE] = 0.1;
            add_simple_buff(b, e, sh_key_hash("ab:takeoffBrake"), 1.5, false, false, 0,
                            0, NULL, (1u << SH_MUL_MOVE), brake_v, SH_REFRESH_REPLACE, 1);
            ext->f[0] = b->time + dur;
            break;
        }
        case SH_EK_FLKING: {
            double hr = enemy_bb(ctx, e, "hp_ratio", 0.1);
            ShBuff bf;
            memset(&bf, 0, sizeof(bf));
            bf.key_hash = sh_key_hash("ab:tombShield");
            bf.source_uid = eslot;
            bf.duration = INFINITY;
            bf.stacks = 1; bf.max_stacks = 1;
            bf.refresh = SH_REFRESH_REPLACE;
            bf.persist = true; bf.visible = true;
            bf.shield = es->max_hp * hr;
            sh_unit_add_buff(b, e, &bf);
            break;
        }
        case SH_EK_SMSHA: {
            double dur = enemy_bb(ctx, e, "duration", 10.0);
            double ms = enemy_bb(ctx, e, "move_speed", 1.0);
            double aspd = enemy_bb(ctx, e, "attack_speed", 100.0);
            int32_t max_t = (int32_t)enemy_bb(ctx, e, "chain.max_target", 3.0);
            double jump = enemy_bb(ctx, e, "projectile_range", 1.6);
            int32_t seen[8];
            int32_t sn = 0;
            double cx = e->x, cy = e->y;
            double sr = (rr > 0.0) ? rr : 3.5;
            double add_v[SH_ADD_COUNT] = {0};
            double mul_v[SH_MUL_COUNT] = {0};
            add_v[SH_ADD_ASPD] = aspd;
            mul_v[SH_MUL_MOVE] = 1.0 + ms;
            for (int32_t k = 0; k < max_t && k < 8; k++) {
                int32_t best = -1;
                double bd = (k == 0) ? sr : jump;
                for (int32_t i = 0; i < b->enemy_count; i++) {
                    int32_t os = b->enemy_slots[i];
                    if (os == eslot || !b->units[os].alive) continue;
                    bool dup = false;
                    for (int32_t s = 0; s < sn; s++) if (seen[s] == os) { dup = true; break; }
                    if (dup) continue;
                    double d = dist_pts(b->units[os].x, b->units[os].y, cx, cy);
                    if (d <= bd + 1e-9 && (best < 0 || d < bd - 1e-9)) { bd = d; best = os; }
                }
                if (best < 0) break;
                seen[sn++] = best;
                add_simple_buff(b, &b->units[best], sh_key_hash("ab:chainBuff"), dur, false, true, 0,
                                (1u << SH_ADD_ASPD), add_v, (1u << SH_MUL_MOVE), mul_v, SH_REFRESH_REPLACE, 1);
                cx = b->units[best].x; cy = b->units[best].y;
            }
            break;
        }
        case SH_EK_XI: {
            if (sk->sub_id == 0 || sk->sub_id == 1) {
                /* ShieldBurst / ShieldBurstReborn */
                bool f2 = (sk->sub_id == 1);
                double dur = 15.0;
                double sh = f2 ? 3000.0 : 2500.0;
                double scale = f2 ? 8.0 : 6.0;
                ShBuff bf;
                memset(&bf, 0, sizeof(bf));
                bf.key_hash = sh_key_hash("ab:xiShield");
                bf.source_uid = eslot;
                bf.duration = dur;
                bf.stacks = 1; bf.max_stacks = 1;
                bf.refresh = SH_REFRESH_REPLACE;
                bf.visible = true;
                bf.shield = sh;
                sh_unit_add_buff(b, e, &bf);
                ext->f[2] = b->time + dur; /* shield_expire_at */
                ext->f[3] = scale;
                ext->i[0] = 1;
            } else {
                /* CrossAttack: nearest (+ farthest in form 2) */
                int32_t n = collect_all_targets(b, e, tmp, SH_MAX_ALLIES);
                if (n <= 0) break;
                int32_t near_s = tmp[0], far_s = tmp[0];
                double nd = dist_pts(b->units[near_s].x, b->units[near_s].y, e->x, e->y);
                double fd = nd;
                for (int32_t i = 1; i < n; i++) {
                    double d = dist_pts(b->units[tmp[i]].x, b->units[tmp[i]].y, e->x, e->y);
                    if (d < nd) { nd = d; near_s = tmp[i]; }
                    if (d > fd) { fd = d; far_s = tmp[i]; }
                }
                int32_t picks[2] = { near_s, far_s };
                int32_t pn = (ext->phase >= 2 && far_s != near_s) ? 2 : 1;
                double scale = enemy_bb(ctx, e, "atk_scale", 1.0);
                for (int32_t p = 0; p < pn; p++) {
                    int32_t r0 = b->units[picks[p]].tile_r, c0 = b->units[picks[p]].tile_c;
                    int32_t area[SH_MAX_ALLIES];
                    int32_t na = collect_area_allies_tiles(b, e, r0, c0, false, 2, false, area, SH_MAX_ALLIES);
                    for (int32_t j = 0; j < na; j++) {
                        if (b->units[area[j]].tile_r == r0 || b->units[area[j]].tile_c == c0) {
                            hurt_ally(b, eslot, area[j], es->atk * scale, SH_DMG_ARTS, false);
                        }
                    }
                }
            }
            break;
        }
        case SH_EK_BLKSWB: {
            if (sk->sub_id == 0 || sk->sub_id == 1) {
                /* Blink / Blink2 */
                int32_t bl = e->blocked_by;
                double fx = e->x, fy = e->y;
                if (!sh_enemies_full_blink_forward(b, eslot, 1.5, &fx, &fy)) break;
                double dmg = es->atk * 1.5;
                for (int32_t i = 0; i < b->ally_count; i++) {
                    int32_t as = b->ally_slots[i];
                    ShUnit *u = &b->units[as];
                    if (as != bl && (seg_dist(u->x, u->y, fx, fy, e->x, e->y) > 0.5 || !area_selectable(b, e, u))) continue;
                    hurt_ally(b, eslot, as, dmg, SH_DMG_PHYS, as == bl);
                }
            } else {
                /* CircleAttack / CircleAttack2 */
                int32_t area[SH_MAX_ALLIES];
                int32_t na = collect_area_allies(b, e, e->x, e->y, 1.5, false, area, SH_MAX_ALLIES);
                for (int32_t i = 0; i < na; i++) hurt_ally(b, eslot, area[i], es->atk, SH_DMG_PHYS, false);
            }
            break;
        }
        case SH_EK_WLFMSTER: {
            /* FearCage: up to 3 operators, ASPD -70, ramping HP loss up to 30%/s over 40s */
            int32_t n = collect_all_targets(b, e, tmp, SH_MAX_ALLIES);
            int32_t ops[SH_MAX_ALLIES];
            int32_t on = 0;
            for (int32_t i = 0; i < n; i++) {
                if (b->units[tmp[i]].kind == SH_KIND_OP &&
                    sh_unit_find_buff(b, &b->units[tmp[i]], sh_key_hash("ab:fearCage")) < 0) {
                    ops[on++] = tmp[i];
                }
            }
            /* Deterministic Fisher-Yates shuffle */
            for (int32_t i = on - 1; i > 0; i--) {
                int32_t j = sh_rng_int(&b->rng, i + 1);
                int32_t t = ops[i]; ops[i] = ops[j]; ops[j] = t;
            }
            int32_t cnt = (on < 3) ? on : 3;
            double add_v[SH_ADD_COUNT] = {0};
            add_v[SH_ADD_ASPD] = -70.0;
            double hp0 = unit_hp_ratio(b, e);
            for (int32_t i = 0; i < cnt; i++) {
                ShUnit *u = &b->units[ops[i]];
                add_simple_buff(b, u, sh_key_hash("ab:fearCage"), INFINITY, false, true, 0,
                                (1u << SH_ADD_ASPD), add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
                ShEnemyAllyDot *d = find_or_alloc_dot(ctx, ops[i], u->deploy_seq,
                                                      SH_EDOT_FEAR_CAGE, sh_key_hash("ab:fearCage"));
                if (d) {
                    d->src_slot = eslot; d->src_id = e->id;
                    d->is_hp_loss = true; d->time_left = INFINITY;
                    d->interval = 1.0; d->acc = 0.0;
                    d->amount = 0.3; d->ramp_dur = 40.0;
                    d->started_at = b->time; d->src_hp0 = hp0; d->cure_drop = 0.2;
                }
            }
            ext->i[0] = cnt; /* caught count */
            break;
        }
        case SH_EK_XDELK: {
            if (e->blocked_by < 0 || !valid_slot(b, e->blocked_by)) break;
            double dur = enemy_bb(ctx, e, "duration", 8.0);
            ext->i[0] = 1;
            ext->i[1] = e->blocked_by;
            ext->f[0] = b->time + dur;
            add_simple_buff(b, e, sh_key_hash("ab:elkCharge"), dur + 0.1, false, true, SH_FLAG_DISARM,
                            0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            break;
        }
        case SH_EK_BOSS_HELM: {
            if (sk->sub_id == 0) {
                /* 灭顶之灾: spawn 刺胄之弹 aimed at highest-ATK operator (tie-break aggroCmp) */
                int32_t n = collect_targets_near(b, e, e->x, e->y, rr > 0.0 ? rr : 8.0, true, tmp, SH_MAX_ALLIES);
                int32_t best = -1;
                double batk = -1.0;
                for (int32_t i = 0; i < n; i++) {
                    if (b->units[tmp[i]].kind != SH_KIND_OP) continue;
                    double a = sh_unit_stats_fast(b, &b->units[tmp[i]])->atk;
                    if (best < 0 || a > batk + 1e-9 ||
                        (fabs(a - batk) <= 1e-9 && aggro_cmp_slots(b, tmp[i], best) < 0)) {
                        batk = a; best = tmp[i];
                    }
                }
                if (best >= 0) {
                    spawn_child_enemy(ctx, b, e, "enemy_9016_acstmr", e->x, e->y, true, true,
                                      1.0, 0.0, 0, eslot, 0, (double)b->units[best].tile_c, (double)b->units[best].tile_r);
                }
            } else {
                /* 死亡集群: spawn drone on boss_summon_enemy branch route linked to Helm (2% pool HP on death) */
                double d_hp = (ext->flags & SH_EEXT_FLAG_HIDDEN_VARIANT) ? 0.5 : 1.0;
                ShRouteSpec rspec;
                memset(&rspec, 0, sizeof(rspec));
                rspec.allow_diagonal = true;
                double sx = e->x, sy = e->y;
                if (b->player_count < 2) {
                    /* act1autochess_h07_01_s / h08_01_s extraRoute[1]: start [5,10] */
                    static const int16_t SOLO_PTS[7][2] = {
                        {5,7}, {2,7}, {2,5}, {5,5}, {5,3}, {2,3}, {1,3}
                    };
                    sx = 10.0; sy = 5.0;
                    rspec.leg_count = 7;
                    for (int32_t k = 0; k < 7; k++) {
                        rspec.legs[k] = (ShRouteLeg){ .type = SH_LEG_MOVE, .r = SOLO_PTS[k][0], .c = SOLO_PTS[k][1] };
                    }
                } else if (ext->flags & SH_EEXT_FLAG_HIDDEN_VARIANT) {
                    /* act1autochess_h08_01 extraRoute[5]: start [5,10] (compressed to 12 legs) */
                    static const int16_t H8_PTS[12][2] = {
                        {5,4}, {4,4}, {4,15}, {5,15}, {5,11}, {2,11}, {2,9}, {5,9}, {5,7}, {2,7}, {2,3}, {1,3}
                    };
                    sx = 10.0; sy = 5.0;
                    rspec.leg_count = 12;
                    for (int32_t k = 0; k < 12; k++) {
                        rspec.legs[k] = (ShRouteLeg){ .type = SH_LEG_MOVE, .r = H8_PTS[k][0], .c = H8_PTS[k][1] };
                    }
                } else {
                    /* act1autochess_h07_01 extraRoute[1]: start [6,10] (compressed to 12 legs) */
                    static const int16_t H1_PTS[12][2] = {
                        {6,17}, {5,17}, {5,15}, {2,15}, {2,13}, {5,13}, {5,11}, {2,11}, {2,7}, {5,7}, {2,3}, {1,3}
                    };
                    sx = 10.0; sy = 6.0;
                    rspec.leg_count = 12;
                    for (int32_t k = 0; k < 12; k++) {
                        rspec.legs[k] = (ShRouteLeg){ .type = SH_LEG_MOVE, .r = H1_PTS[k][0], .c = H1_PTS[k][1] };
                    }
                }
                spawn_child_enemy_route(ctx, b, e, "enemy_1005_yokai", sx, sy, false, true,
                                        d_hp, 0.0, SH_EEXT_FLAG_DRONE_LINKED, eslot, 0, 0.02, 0.0, &rspec);
            }
            break;
        }
        case SH_EK_BOSS_BLADE: {
            /* 掷剑 / 掷锤 -> 出击模式 diving lowest-ATK operator (tie-break aggroCmp) */
            int32_t best = -1;
            double min_atk = INFINITY;
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t as = b->ally_slots[i];
                ShUnit *u = &b->units[as];
                if (!u->alive || !u->deployed || u->kind != SH_KIND_OP) continue;
                double a = sh_unit_stats_fast(b, u)->atk;
                if (best < 0 || a < min_atk - 1e-9 ||
                    (fabs(a - min_atk) <= 1e-9 && aggro_cmp_slots(b, as, best) < 0)) {
                    min_atk = a; best = as;
                }
            }
            if (best < 0) break;
            ext->phase = 1; /* dive */
            ext->hit_count = 0;
            ext->f[2] = (double)b->units[best].tile_c;
            ext->f[3] = (double)b->units[best].tile_r;
            remove_buff_by_key(b, e, sh_key_hash("boss:hover"));
            add_simple_buff(b, e, sh_key_hash("boss:sortie"), INFINITY, true, false, SH_FLAG_DISARM,
                            0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            /* Blink to <hand>_blink route start: left_hand (acstma) [5,16], right_hand (acstmb) [5,4] */
            bool is_left = (strcmp(ext->enemy_key, "enemy_9014_acstma") == 0);
            e->motion = SH_MOTION_FLY;
            e->x = is_left ? 16.0 : 4.0;
            e->y = 5.0;
            e->tile_c = is_left ? 16 : 4;
            e->tile_r = 5;
            invalidate_enemy_route(b, e);
            sh_enemies_full_set_form(ctx, b, eslot, SH_EFORM_FLYING);
            break;
        }
        case SH_EK_BOSS_GUN: {
            if (sk->sub_id == 0) {
                /* 最终之罚: charge highest-DEF ground unit */
                int32_t n = collect_all_targets(b, e, tmp, SH_MAX_ALLIES);
                int32_t best = -1;
                double bdef = -1.0;
                for (int32_t i = 0; i < n; i++) {
                    if (!b->units[tmp[i]].ground) continue;
                    double df = sh_unit_stats_fast(b, &b->units[tmp[i]])->def;
                    if (best < 0 || df > bdef + 1e-9 ||
                        (fabs(df - bdef) <= 1e-9 && aggro_cmp_slots(b, tmp[i], best) < 0)) {
                        bdef = df; best = tmp[i];
                    }
                }
                if (best < 0) break;
                double dur = enemy_bb(ctx, e, "3.duration", 15.0);
                ext->i[2] = 1; /* charging */
                ext->f[0] = b->units[best].x;
                ext->f[1] = b->units[best].y;
                ext->f[2] = b->time + dur;
                ext->i[3] = 0; /* hit bitmask reset */
                add_simple_buff(b, e, sh_key_hash("boss:charge"), dur, false, true,
                                SH_FLAG_NO_MOVE | SH_FLAG_DISARM, 0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            } else {
                /* 末日布道: all springs chase Gun for 5s */
                double dur = enemy_bb(ctx, e, "dog_duration", 5.0);
                double mul = 1.0 + enemy_bb(ctx, e, "move_speed", 8.0);
                for (int32_t i = 0; i < b->enemy_count; i++) {
                    int32_t os = b->enemy_slots[i];
                    ShEnemyExtState *ox = sh_enemies_full_get_ext(ctx, b, os);
                    if (!ox || !is_spring_kind(ox->kind) || !b->units[os].alive) continue;
                    ox->i[2] = 1; /* dashing */
                    ox->link_slot = eslot;
                    ox->link_id = e->id;
                    ox->f[0] = b->time + dur;
                    ox->f[1] = mul;
                    add_simple_buff(b, &b->units[os], sh_key_hash("boss:dash"), dur, false, true,
                                    SH_FLAG_INVULNERABLE | SH_FLAG_NO_MOVE | SH_FLAG_UNBLOCKABLE | SH_FLAG_DISARM,
                                    0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
                }
            }
            break;
        }
        case SH_EK_BOSS_PIPE: {
            /* 裂管之奏: 3 strikes on every dark echo */
            double r = enemy_bb(ctx, e, "range_radius", 0.8);
            double ep = enemy_bb(ctx, e, "ep_damage_ratio", 0.25);
            for (int32_t i = 0; i < b->enemy_count; i++) {
                int32_t os = b->enemy_slots[i];
                ShEnemyExtState *ox = sh_enemies_full_get_ext(ctx, b, os);
                if (!ox || ox->kind != SH_EK_BOSS_ECHO || ox->i[0] != 0 || !b->units[os].alive) continue;
                for (int32_t k = 0; k < 3; k++) {
                    ShEnemyDelayed *d = alloc_delayed(ctx);
                    if (d) {
                        d->kind = SH_EDELAY_PIPE_STRIKE;
                        d->src_slot = eslot; d->src_id = e->id;
                        d->target_slot = os; d->target_deploy_seq = b->units[os].id;
                        d->radius = r; d->extra = ep;
                        d->due = b->time + 0.4 * (double)k;
                    }
                }
            }
            break;
        }
        case SH_EK_BOSS_STRING: {
            /* 断弦之奏: AoE on every gold echo + flip to dark */
            double r = enemy_bb(ctx, e, "range_radius", 1.6);
            double ep = enemy_bb(ctx, e, "ep_damage_ratio", 0.25);
            for (int32_t i = 0; i < b->enemy_count; i++) {
                int32_t os = b->enemy_slots[i];
                ShEnemyExtState *ox = sh_enemies_full_get_ext(ctx, b, os);
                if (!ox || ox->kind != SH_EK_BOSS_ECHO || ox->i[0] != 1 || !b->units[os].alive) continue;
                ShUnit *echo = &b->units[os];
                int32_t area[SH_MAX_ALLIES];
                int32_t na = collect_area_allies(b, e, echo->x, echo->y, r, false, area, SH_MAX_ALLIES);
                for (int32_t j = 0; j < na; j++) {
                    hurt_ally(b, eslot, area[j], es->atk, SH_DMG_ARTS, false);
                    elem_ally(ctx, b, eslot, area[j], SH_ELEM_APOPTOSIS, es->atk * ep);
                }
                set_echo_form(ctx, b, os, false);
            }
            break;
        }
        case SH_EK_BOSS_ECHO: {
            /* 合奏 */
            bool gold = (ext->i[0] != 0);
            double r = gold ? 0.8 : 1.6;
            double ratio = gold ? enemy_bb(ctx, e, "4.ep_damage_ratio_passion", 0.3)
                                : enemy_bb(ctx, e, "4.ep_damage_ratio_depassion", 0.5);
            int32_t area[SH_MAX_ALLIES];
            int32_t na = collect_area_allies(b, e, e->x, e->y, r, false, area, SH_MAX_ALLIES);
            for (int32_t j = 0; j < na; j++) {
                hurt_ally(b, eslot, area[j], es->atk, SH_DMG_ARTS, false);
                elem_ally(ctx, b, eslot, area[j], SH_ELEM_APOPTOSIS, es->atk * ratio);
            }
            break;
        }
        case SH_EK_BOSS_QUINTUS: {
            int32_t stg = (int32_t)ext->phase;
            if (sk->sub_id == 0) {
                /* Tidewater */
                double as = (stg == 2) ? 0.2 : 0.5;
                double er = (stg == 0) ? 0.5 : (stg == 1 ? 0.667 : 0.2);
                int32_t n = collect_field_allies(b, e, false, tmp, SH_MAX_ALLIES);
                for (int32_t i = 0; i < n; i++) {
                    hurt_ally(b, eslot, tmp[i], es->atk * as, SH_DMG_ARTS, false);
                    elem_ally(ctx, b, eslot, tmp[i], SH_ELEM_NEURAL, es->atk * er);
                }
            } else if (sk->sub_id == 1) {
                /* Rockfall: 2/4/8 highest-DEF delayed 1s */
                static const int32_t RF_N[3] = { 2, 4, 8 };
                int32_t want = RF_N[stg < 3 ? stg : 2];
                int32_t n = collect_all_targets(b, e, tmp, SH_MAX_ALLIES);
                for (int32_t i = 1; i < n; i++) {
                    int32_t k = tmp[i], j = i - 1;
                    double kd = sh_unit_stats_fast(b, &b->units[k])->def;
                    while (j >= 0) {
                        double jd = sh_unit_stats_fast(b, &b->units[tmp[j]])->def;
                        if (jd > kd + 1e-9 ||
                            (fabs(jd - kd) <= 1e-9 && aggro_cmp_slots(b, tmp[j], k) <= 0)) break;
                        tmp[j + 1] = tmp[j]; j--;
                    }
                    tmp[j + 1] = k;
                }
                for (int32_t i = 0; i < n && i < want; i++) {
                    ShEnemyDelayed *d = alloc_delayed(ctx);
                    if (d) {
                        d->kind = SH_EDELAY_ROCKFALL;
                        d->src_slot = eslot; d->src_id = e->id;
                        d->target_slot = tmp[i]; d->target_deploy_seq = b->units[tmp[i]].deploy_seq;
                        d->amount = 1.4; d->due = b->time + 1.0;
                    }
                }
            } else if (sk->sub_id == 2) {
                /* SummonTentac: 7 official phases of trap_039_dstnta#1..4 devices ([5,9],[5,11],[3,9],[3,11]) */
                static const int16_t DEV_POS[4][2] = { {5,9}, {5,11}, {3,9}, {3,11} };
                static const uint8_t PHASE_MASK[7] = { 1u, 2u, 4u, 8u, 12u, 3u, 15u };
                int32_t ph = ext->i[0];
                if (ph < 0) ph = 0;
                if (ph > 6) ph = 6;
                ext->i[0]++;
                uint8_t mask = PHASE_MASK[ph];
                for (int32_t d = 0; d < 4; d++) {
                    if (!(mask & (1u << d))) continue;
                    int32_t area[SH_MAX_ALLIES];
                    int32_t na = collect_area_allies(b, e, (double)DEV_POS[d][1],
                                                     (double)DEV_POS[d][0], 1.0, false, area, SH_MAX_ALLIES);
                    for (int32_t i = 0; i < na; i++) {
                        sh_unit_apply_status(b, &b->units[area[i]], SH_STATUS_STUN, 5.0, 0.0, eslot);
                    }
                }
            } else {
                /* Doom: 4s delay -> LP -100 */
                ShEnemyDelayed *d = alloc_delayed(ctx);
                if (d) {
                    d->kind = SH_EDELAY_SPECIES_DOOM;
                    d->src_slot = eslot; d->src_id = e->id;
                    d->amount = 100.0; d->due = b->time + 4.0;
                }
            }
            break;
        }
        case SH_EK_BOSS_LUCIEN:
        case SH_EK_BOSS_PHANTOM: {
            if (sk->sub_id == 0) {
                /* Crimson AoE radius 2 */
                double as = enemy_bb(ctx, e, "atk_scale", 0.8);
                double er = enemy_bb(ctx, e, "ep_damage_ratio", 0.2);
                int32_t area[SH_MAX_ALLIES];
                int32_t na = collect_area_allies(b, e, e->x, e->y, SH_EF_LUCIEN_AOE_RADIUS, false, area, SH_MAX_ALLIES);
                for (int32_t i = 0; i < na; i++) {
                    hurt_ally(b, eslot, area[i], es->atk * as, SH_DMG_PHYS, false);
                    elem_ally(ctx, b, eslot, area[i], SH_ELEM_NEURAL, es->atk * er);
                }
            } else {
                /* Lucien blink leaving 不祥幻影 on its pre-blink remaining route */
                ShRouteSpec rspec;
                copy_remaining_route(b, e, &rspec, false);
                double fx = e->x, fy = e->y;
                if (sh_enemies_full_blink_forward(b, eslot, enemy_bb(ctx, e, "dist", 1.5), &fx, &fy)) {
                    spawn_child_enemy_route(ctx, b, e, "enemy_2017_csphts", fx, fy, false, false,
                                            1.0, 0.0, 0, -1, 0, 0.0, 0.0, &rspec);
                }
            }
            break;
        }
        case SH_EK_BOSS_LION: {
            if (sk->sub_id == 0) {
                /* 王权号令: plus-shaped 200% strike + random equipment spawn */
                int32_t n = collect_targets_near(b, e, e->x, e->y, rr > 0.0 ? rr : 3.4, true, tmp, SH_MAX_ALLIES);
                if (n <= 0) break;
                ext->sp = 0.0;
                int32_t pick = tmp[sh_rng_int(&b->rng, n)];
                int32_t r0 = b->units[pick].tile_r, c0 = b->units[pick].tile_c;
                int32_t area[SH_MAX_ALLIES];
                int32_t na = collect_area_allies_tiles(b, e, r0, c0, false, 1, false, area, SH_MAX_ALLIES);
                for (int32_t i = 0; i < na; i++) hurt_ally(b, eslot, area[i], es->atk * 2.0, SH_DMG_PHYS, false);
                const ShGrid *g = sh_battle_grid_ro(b);
                int32_t cand_r[5] = { r0, r0 + 1, r0 - 1, r0, r0 };
                int32_t cand_c[5] = { c0, c0, c0, c0 + 1, c0 - 1 };
                int32_t free_r[5], free_c[5];
                int32_t nfree = 0;
                for (int32_t k = 0; k < 5; k++) {
                    int32_t tr = cand_r[k], tc = cand_c[k];
                    if (!g || !sh_grid_in_rect(g, tr, tc)) continue;
                    if (g->tiles[tr * SH_COLS + tc].height != SH_HEIGHT_LOW) continue;
                    if (!sh_grid_ground_passable(g, tr, tc, false)) continue;
                    if (b->occ[tr * SH_COLS + tc] >= 0) continue;
                    bool taken = false;
                    for (int32_t j = 0; j < b->enemy_count; j++) {
                        int32_t os = b->enemy_slots[j];
                        ShEnemyExtState *ox = sh_enemies_full_get_ext(ctx, b, os);
                        if (ox && ox->kind == SH_EK_BOSS_EQUIP && b->units[os].alive &&
                            iround_coord(b->units[os].y) == tr && iround_coord(b->units[os].x) == tc) {
                            taken = true;
                            break;
                        }
                    }
                    if (!taken) {
                        free_r[nfree] = tr;
                        free_c[nfree] = tc;
                        nfree++;
                    }
                }
                if (nfree > 0) {
                    int32_t sp_i = sh_rng_int(&b->rng, nfree);
                    static const char *EQ_KEYS[3] = { "enemy_10028_vtswd", "enemy_10029_vtshld", "enemy_10030_vtwand" };
                    const char *ekey = EQ_KEYS[sh_rng_int(&b->rng, 3)];
                    spawn_child_enemy(ctx, b, e, ekey, (double)free_c[sp_i], (double)free_r[sp_i], true, true,
                                      1.0, 0.0, 0, eslot, 0, 0.0, 0.0);
                }
            } else {
                /* 斥退: global arts + LP -100 */
                int32_t n = collect_field_allies(b, e, false, tmp, SH_MAX_ALLIES);
                for (int32_t i = 0; i < n; i++) hurt_ally(b, eslot, tmp[i], es->atk, SH_DMG_ARTS, false);
                sh_enemies_full_lp_loss(ctx, b, 100.0, eslot);
            }
            break;
        }
        case SH_EK_BOSS_DEER: {
            if (sk->sub_id == 0) {
                /* 自然涌动: stun + arts DoT on 1 (or 2 <50%) fair-ordered targets */
                int32_t n = collect_all_targets(b, e, tmp, SH_MAX_ALLIES);
                sort_fair_order(ctx, b, e, tmp, n);
                int32_t want = (ext->phase >= 2) ? 2 : 1;
                double dur = enemy_bb(ctx, e, "projectile_life_time", 10.0);
                double as = enemy_bb(ctx, e, "atk_scale", 0.2);
                for (int32_t i = 0; i < n && i < want; i++) {
                    ShUnit *u = &b->units[tmp[i]];
                    sh_unit_apply_status(b, u, SH_STATUS_STUN, dur, 0.0, eslot);
                    add_simple_buff(b, u, sh_key_hash("boss:surge"), dur, false, true, 0,
                                    0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
                    ShEnemyAllyDot *d = find_or_alloc_dot(ctx, tmp[i], u->deploy_seq,
                                                          SH_EDOT_SURGE, sh_key_hash("boss:surge"));
                    if (d) {
                        d->src_slot = eslot; d->src_id = e->id;
                        d->dmg_type = SH_DMG_ARTS; d->time_left = dur;
                        d->interval = 1.0; d->acc = 0.0; d->amount = es->atk * as;
                    }
                }
            } else {
                /* Doom: global arts 1.5x + LP -30 */
                int32_t n = collect_field_allies(b, e, false, tmp, SH_MAX_ALLIES);
                for (int32_t i = 0; i < n; i++) hurt_ally(b, eslot, tmp[i], es->atk * 1.5, SH_DMG_ARTS, false);
                sh_enemies_full_lp_loss(ctx, b, 30.0, eslot);
            }
            break;
        }
        case SH_EK_REG_BDGUAD: {
            double r = enemy_bb(ctx, e, "projectile_range", 1.1);
            double scale = enemy_bb(ctx, e, "atk_scale", 0.5);
            int32_t best = -1;
            double bd = INFINITY;
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t as = b->ally_slots[i];
                ShUnit *u = &b->units[as];
                if (!u->alive) continue;
                if (!(fabs(u->y - e->y) < 0.5 || fabs(u->x - e->x) < 0.5)) continue;
                double d = dist_pts(u->x, u->y, e->x, e->y);
                if (d <= r + 1e-9 && d < bd) { bd = d; best = as; }
            }
            if (best >= 0) {
                hurt_ally(b, eslot, best, es->atk * scale, SH_DMG_PHYS, false);
                ShEnemyDelayed *d = alloc_delayed(ctx);
                if (d) {
                    d->kind = SH_EDELAY_BDGUAD_SHOT;
                    d->src_slot = eslot; d->src_id = e->id;
                    d->target_slot = best; d->target_deploy_seq = b->units[best].deploy_seq;
                    d->amount = scale; d->due = b->time + 0.3;
                }
            }
            break;
        }
        case SH_EK_REG_LRWZRD: {
            int32_t stacks = ext->i[0];
            if (stacks <= 0) break;
            int32_t n = collect_targets_near(b, e, e->x, e->y, rr > 0.0 ? rr : 1.7, true, tmp, SH_MAX_ALLIES);
            if (n <= 0) break;
            int32_t target = tmp[0];
            double bd = dist_pts(b->units[target].x, b->units[target].y, e->x, e->y);
            for (int32_t i = 1; i < n; i++) {
                double d = dist_pts(b->units[tmp[i]].x, b->units[tmp[i]].y, e->x, e->y);
                if (d < bd) { bd = d; target = tmp[i]; }
            }
            ext->i[0] = 0;
            const ShEnemyRegEntry *reg = ext_reg(ext);
            double ladder = reg ? reg->p[1] : 0.25;
            double scale = reg ? reg->p[2] : 0.4;
            double step = reg ? reg->p[3] : 0.4;
            double cap = fabs(ladder * (double)stacks);
            double ramp = (step < cap) ? step : cap;
            bool horiz = fabs(b->units[target].x - e->x) >= fabs(b->units[target].y - e->y);
            double line_coord = horiz ? b->units[target].y : b->units[target].x;
            int32_t fa[SH_MAX_ALLIES];
            int32_t nf = collect_field_allies(b, e, false, fa, SH_MAX_ALLIES);
            double dmg = es->atk * scale * (1.0 + ramp);
            for (int32_t i = 0; i < nf; i++) {
                ShUnit *u = &b->units[fa[i]];
                if (horiz ? (fabs(u->y - line_coord) < 0.5) : (fabs(u->x - line_coord) < 0.5)) {
                    hurt_ally(b, eslot, fa[i], dmg, SH_DMG_ARTS, false);
                }
            }
            if (ramp + 1e-9 < cap) {
                ext->i[1] = 1; /* channeling laser */
                ext->i[2] = horiz ? 1 : 0;
                ext->f[0] = 0.0; ext->f[1] = ramp; ext->f[2] = cap;
                ext->f[3] = step; ext->f[4] = scale; ext->f[5] = line_coord;
            }
            break;
        }
        case SH_EK_REG_LRMZRD: {
            int32_t max_n = 3;
            if (ext->i[0] < max_n) ext->i[0]++;
            break;
        }
        case SH_EK_REG_GUNSHO: {
            int32_t best = -1;
            double bd = INFINITY;
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t as = b->ally_slots[i];
                ShUnit *u = &b->units[as];
                if (!can_target_ally(b, e, u, true)) continue;
                if (!(fabs(u->y - e->y) < 0.5 || fabs(u->x - e->x) < 0.5)) continue;
                double d = dist_pts(u->x, u->y, e->x, e->y);
                if (d <= 6.0 + 1e-9 && d < bd) { bd = d; best = as; }
            }
            if (best < 0) break;
            double ddx = b->units[best].x - e->x, ddy = b->units[best].y - e->y;
            double dx = (fabs(ddx) >= fabs(ddy)) ? (ddx < 0.0 ? -1.0 : 1.0) : 0.0;
            double dy = (fabs(ddx) >= fabs(ddy)) ? 0.0 : (ddy < 0.0 ? -1.0 : 1.0);
            add_simple_buff(b, e, sh_key_hash("reg:gunshoAim"), 1.567, false, false, SH_FLAG_NO_MOVE,
                            0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            hurt_ally(b, eslot, best, es->atk, SH_DMG_PHYS, false);
            for (int32_t k = 1; k < 3; k++) {
                ShEnemyDelayed *d = alloc_delayed(ctx);
                if (d) {
                    d->kind = SH_EDELAY_GUNSHO_BOLT;
                    d->src_slot = eslot; d->src_id = e->id;
                    d->dx = dx; d->dy = dy; d->radius = 6.0;
                    d->amount = 1.0; d->dmg_type = SH_DMG_PHYS;
                    d->due = b->time + 0.1 * (double)k;
                }
            }
            break;
        }
        case SH_EK_REG_MNCTUR: {
            int32_t n = collect_all_targets(b, e, tmp, SH_MAX_ALLIES);
            int32_t best = -1;
            double bd = INFINITY;
            for (int32_t i = 0; i < n; i++) {
                ShUnit *u = &b->units[tmp[i]];
                if (u->motion == SH_MOTION_FLY) continue;
                if (!(fabs(u->y - e->y) < 0.5 || fabs(u->x - e->x) < 0.5)) continue;
                double d = dist_pts(u->x, u->y, e->x, e->y);
                if (d < bd) { bd = d; best = tmp[i]; }
            }
            if (best < 0) break;
            ext->i[0] = 1; /* mark mode */
            ext->f[0] = (double)b->units[best].tile_c;
            ext->f[1] = (double)b->units[best].tile_r;
            add_simple_buff(b, e, sh_key_hash("reg:mncturMark"), 1.0, false, false, SH_FLAG_NO_MOVE,
                            0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            ShEnemyDelayed *d = alloc_delayed(ctx);
            if (d) {
                d->kind = SH_EDELAY_MNCTUR_RUN;
                d->src_slot = eslot; d->src_id = e->id;
                d->due = b->time + 1.0;
            }
            break;
        }
        case SH_EK_REG_LFKGHT: {
            int32_t best = -1;
            double batk = -1.0;
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t as = b->ally_slots[i];
                ShUnit *u = &b->units[as];
                if (!u->alive || !u->deployed) continue;
                double a = sh_unit_stats_fast(b, u)->atk;
                if (a > batk) { batk = a; best = as; }
            }
            if (best >= 0) {
                double add_v[SH_ADD_COUNT] = {0};
                add_v[SH_ADD_ATK_PCT] = -0.5;
                add_simple_buff(b, &b->units[best], sh_key_hash("reg:weaken"), 25.0, false, true, 0,
                                (1u << SH_ADD_ATK_PCT), add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
            }
            break;
        }
        case SH_EK_REG_HARCHN: {
            const ShEnemyRegEntry *reg = ext_reg(ext);
            if (reg && reg->child_key) {
                spawn_children(ctx, b, e, reg->child_key, 1, false, 0.0);
            }
            break;
        }
        case SH_EK_REGBOSS_MECH: {
            if (sk->sub_id == 0) {
                /* LaunchArmor */
                for (int32_t i = 0; i < b->enemy_count; i++) {
                    int32_t os = b->enemy_slots[i];
                    ShEnemyExtState *ox = sh_enemies_full_get_ext(ctx, b, os);
                    if (ox && ox->kind == SH_EK_REGBOSS_ARMOR && ox->link_id == e->id) {
                        ox->flags |= SH_EEXT_FLAG_ARMOR_LAUNCHED;
                    }
                }
            } else if (sk->sub_id == 1) {
                /* SkSummonArmor */
                reg_mech_kill_armors(ctx, b, e->id);
                reg_mech_spawn_armors(ctx, b, eslot);
            } else {
                /* SommonSquad: 4 orthogonal walkable tiles around highest-block ally */
                int32_t best = -1;
                int32_t bblk = -1;
                for (int32_t i = 0; i < b->ally_count; i++) {
                    int32_t as = b->ally_slots[i];
                    ShUnit *u = &b->units[as];
                    if (!u->alive || !u->deployed) continue;
                    int32_t blk = sh_unit_stats_fast(b, u)->block_cnt;
                    if (blk > bblk) { bblk = blk; best = as; }
                }
                if (best >= 0) {
                    static const int32_t SIDES[4][2] = { {1, 0}, {0, 1}, {-1, 0}, {0, -1} };
                    const ShGrid *g = sh_battle_grid_ro(b);
                    int32_t r0 = b->units[best].tile_r, c0 = b->units[best].tile_c;
                    for (int32_t s = 0; s < 4; s++) {
                        int32_t r = r0 + SIDES[s][0], c = c0 + SIDES[s][1];
                        if (g && !sh_grid_ground_passable(g, r, c, false)) continue;
                        spawn_child_enemy(ctx, b, e, "enemy_9028_acfncb", (double)c, (double)r,
                                          false, false, 1.0, 0.0, 0, -1, 0, 0.0, 0.0);
                    }
                }
            }
            break;
        }
        case SH_EK_REGBOSS_ARMOR: {
            ext->flags |= SH_EEXT_FLAG_ARMOR_LAUNCHED;
            break;
        }
        case SH_EK_REGBOSS_SPIDER: {
            if (sk->sub_id == 0) {
                /* Net: spawn Web on top 2 (or 3) highest-HP targets */
                int32_t n = collect_all_targets(b, e, tmp, SH_MAX_ALLIES);
                for (int32_t i = 1; i < n; i++) {
                    int32_t k = tmp[i], j = i - 1;
                    while (j >= 0 && b->units[tmp[j]].hp < b->units[k].hp) { tmp[j + 1] = tmp[j]; j--; }
                    tmp[j + 1] = k;
                }
                int32_t cap = (ext->flags & SH_EEXT_FLAG_HIDDEN_VARIANT) ? 3 : 2;
                for (int32_t i = 0; i < n && i < cap; i++) {
                    spawn_child_enemy(ctx, b, e, "enemy_9036_acweb", b->units[tmp[i]].x, b->units[tmp[i]].y,
                                      true, false, 1.0, 0.0, 0, -1, 0, 0.0, 0.0);
                }
            } else {
                /* AcidRain on player with most deployed operators */
                int32_t counts[SH_MAX_PLAYERS] = {0};
                for (int32_t i = 0; i < b->ally_count; i++) {
                    ShUnit *u = &b->units[b->ally_slots[i]];
                    if (u->alive && u->kind == SH_KIND_OP && u->player_idx >= 0 && u->player_idx < SH_MAX_PLAYERS) {
                        counts[u->player_idx]++;
                    }
                }
                int32_t best_p = -1, bn = 0;
                for (int32_t p = 0; p < b->player_count; p++) {
                    if (counts[p] > bn) { bn = counts[p]; best_p = p; }
                }
                if (best_p >= 0) {
                    ShEnemyZone *z = alloc_zone(ctx);
                    if (z) {
                        z->kind = SH_EZONE_ACID_RAIN;
                        z->src_slot = eslot; z->src_id = e->id;
                        z->target_player_idx = best_p;
                        z->life_left = 25.0; z->interval = 0.5;
                        z->dmg_low = 75.0; z->buff_aspd = -50.0;
                    }
                }
            }
            break;
        }
        case SH_EK_REGBOSS_EEL: {
            /* Discharge AoE r=1.5 */
            int32_t area[SH_MAX_ALLIES];
            int32_t na = collect_area_allies(b, e, e->x, e->y, 1.5, false, area, SH_MAX_ALLIES);
            for (int32_t i = 0; i < na; i++) {
                hurt_ally(b, eslot, area[i], es->atk * 1.25, SH_DMG_ARTS, false);
                elem_ally(ctx, b, eslot, area[i], SH_ELEM_NEURAL, es->atk * 0.4);
            }
            break;
        }
        case SH_EK_REGBOSS_BEAST: {
            /* CombatAoe r=1.6 200% phys */
            int32_t area[SH_MAX_ALLIES];
            int32_t na = collect_area_allies(b, e, e->x, e->y, 1.6, false, area, SH_MAX_ALLIES);
            for (int32_t i = 0; i < na; i++) hurt_ally(b, eslot, area[i], es->atk * 2.0, SH_DMG_PHYS, false);
            break;
        }
        case SH_EK_REGBOSS_TAIL: {
            if (sk->sub_id == 0) {
                /* Blink forward 2 + facing ASPD-50 allies / moveMul 2 enemies */
                double fx = e->x;
                if (!sh_enemies_full_blink_forward(b, eslot, 2.0, &fx, NULL)) break;
                int32_t dx = (e->x > fx + 1e-6) ? 1 : ((e->x < fx - 1e-6) ? -1 : 0);
                if (dx == 0) break;
                double add_v[SH_ADD_COUNT] = {0};
                add_v[SH_ADD_ASPD] = -50.0;
                for (int32_t i = 0; i < b->ally_count; i++) {
                    ShUnit *u = &b->units[b->ally_slots[i]];
                    int32_t hv = (u->dir == SH_DIR_RIGHT) ? 1 : ((u->dir == SH_DIR_LEFT) ? -1 : 0);
                    if (hv != 0 && hv == -dx) {
                        add_simple_buff(b, u, sh_key_hash("enemy_dyjsww_blink_buff[ally]"), 30.0, false, true, 0,
                                        (1u << SH_ADD_ASPD), add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
                    }
                }
                double mul_v[SH_MUL_COUNT] = {0};
                mul_v[SH_MUL_MOVE] = 2.0;
                for (int32_t i = 0; i < b->enemy_count; i++) {
                    int32_t os = b->enemy_slots[i];
                    if (os == eslot) continue;
                    ShEnemyExtState *ox = sh_enemies_full_get_ext(ctx, b, os);
                    if (ox && ox->kind == SH_EK_REGBOSS_BEAST) continue;
                    add_simple_buff(b, &b->units[os], sh_key_hash("enemy_dyjsww_blink_buff[enemy]"), 30.0, false, false, 0,
                                    0, NULL, (1u << SH_MUL_MOVE), mul_v, SH_REFRESH_REPLACE, 1);
                }
            } else if (sk->sub_id == 1) {
                /* Punishment: nearest ally on same row + 1.5 splash arts */
                int32_t best = -1;
                double bd = INFINITY;
                for (int32_t i = 0; i < b->ally_count; i++) {
                    int32_t as = b->ally_slots[i];
                    ShUnit *u = &b->units[as];
                    if (!u->alive || fabs(u->y - e->y) >= 0.5) continue;
                    double d = fabs(u->x - e->x);
                    if (d < bd) { bd = d; best = as; }
                }
                if (best >= 0) {
                    hurt_ally(b, eslot, best, es->atk, SH_DMG_ARTS, true);
                    int32_t area[SH_MAX_ALLIES];
                    int32_t na = collect_area_allies(b, e, b->units[best].x, b->units[best].y, 1.5, false, area, SH_MAX_ALLIES);
                    for (int32_t i = 0; i < na; i++) {
                        if (area[i] != best) hurt_ally(b, eslot, area[i], es->atk, SH_DMG_ARTS, false);
                    }
                }
            } else {
                /* GlobalDoom: LP -50 + self kill */
                sh_enemies_full_lp_loss(ctx, b, 50.0, eslot);
                e->counted = false; e->in_total = false;
                sh_battle_kill_unit(b, eslot, -1);
            }
            break;
        }
        default:
            break;
    }
}

static ShEnemySkillSlot *attack_turn_skill_try(ShEnemyFullCtx *ctx, ShBattle *b, int32_t eslot,
                                               ShEnemyExtState *ext, bool own_only) {
    ShUnit *e = &b->units[eslot];
    int32_t ready[SH_ENEMY_FULL_MAX_SKILLS];
    int32_t rn = 0;
    int32_t top_pr = -2147483647;
    for (int32_t i = 0; i < ext->skill_count; i++) {
        ShEnemySkillSlot *sk = &ext->skills[i];
        if (!sk->enabled || !(sk->flags & SH_ESK_FLAG_ATK_TURN)) continue;
        if (own_only && !(sk->flags & SH_ESK_FLAG_OWN_TURN)) continue;
        if (sk->left > 1e-9) continue;
        if (!can_cast_enemy(b, e, (sk->flags & SH_ESK_FLAG_SILENCEABLE) != 0u)) continue;
        if (!enemy_skill_cond(ctx, b, eslot, ext, sk)) continue;
        if (sk->priority > top_pr) {
            top_pr = sk->priority;
            ready[0] = i;
            rn = 1;
        } else if (sk->priority == top_pr) {
            ready[rn++] = i;
        }
    }
    if (rn <= 0) return NULL;
    int32_t pick = (rn > 1) ? ready[sh_rng_int(&b->rng, rn)] : ready[0];
    ShEnemySkillSlot *sk = &ext->skills[pick];
    fire_enemy_skill(ctx, b, eslot, ext, sk);
    return sk;
}

/* =========================================================================
 * Per-Unit Spawn Initialization (All 322 Registered Handlers)
 * ========================================================================= */

static void apply_initial_stealth(ShBattle *b, ShUnit *e, ShEnemyExtState *ext, double restore) {
    ext->stealth_active = true;
    ext->stealth_restore = (restore >= 0.0) ? restore : SH_STEALTH_RESTORE;
    ext->stealth_off_until = -INFINITY;
    ext->has_tick = true;
    ShBuff bf;
    memset(&bf, 0, sizeof(bf));
    bf.key_hash = sh_key_hash("ab:stealth");
    bf.source_uid = e->slot;
    bf.duration = INFINITY;
    bf.stacks = 1; bf.max_stacks = 1;
    bf.refresh = SH_REFRESH_REPLACE;
    bf.persist = true;
    bf.flags = SH_FLAG_STEALTH;
    bf.stealth_restore = ext->stealth_restore;
    sh_unit_add_buff(b, e, &bf);
}

static void tick_enemy_refraction(ShEnemyFullCtx *ctx, ShBattle *b, int32_t eslot, ShEnemyExtState *ext);

static void on_spawn_setup(ShEnemyFullCtx *ctx, ShBattle *b, int32_t eslot, ShEnemyExtState *ext) {
    ShUnit *e = &b->units[eslot];
    const ShEnemyRegEntry *reg = ext_reg(ext);
    if (!reg) return;

    const ShUnitBase *ub = sh_unit_base_ro(b, e);
    ext->orig_max_hp = ub ? ub->max_hp : e->s.max_hp;
    ext->last_hp = e->hp;
    ext->prev_x = e->x;
    ext->prev_y = e->y;
    ext->prev_hidden = e->hidden;
    ext->has_prev_pos = true;
    ext->prev_blocked_by = e->blocked_by;
    ext->facing = -1;
    ext->atk_dmg_type_override = -1;

    if (strstr(reg->id, "_2") != NULL) {
        ext->flags |= SH_EEXT_FLAG_HIDDEN_VARIANT;
    }

    /* Self-bound legacy huge bosses (SELF_BOUND in bosses.js) */
    if (sh_enemies_full_is_self_bound(reg->id)) {
        add_simple_buff(b, e, sh_key_hash("boss:selfBound"), INFINITY, true, false,
                        SH_FLAG_NO_MOVE | SH_FLAG_SELF_BOUND | SH_FLAG_UNBLOCKABLE,
                        0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
    }

    switch (reg->kind) {
        case SH_EK_STATS_ONLY:
            break;

        /* ---- INVISIBLE ---- */
        case SH_EK_STEALTH:
        case SH_EK_STEALTH_STUN:
            apply_initial_stealth(b, e, ext, reg->stealth_restore);
            break;
        case SH_EK_SHADOW_KILLER:
            apply_initial_stealth(b, e, ext, reg->stealth_restore);
            ext->flags |= SH_EEXT_FLAG_POWER_READY;
            ext->i[0] = 1; /* was stealthed */
            break;
        case SH_EK_CROSSBOW:
            apply_initial_stealth(b, e, ext, reg->stealth_restore);
            add_skill_slot(ext, 0, reg->p[0], reg->p[1], 0.0, 0,
                           SH_ESK_FLAG_ATK_TURN | SH_ESK_FLAG_OWN_TURN | SH_ESK_FLAG_SILENCEABLE, 0.0);
            break;
        case SH_EK_JAZZ:
            apply_initial_stealth(b, e, ext, reg->stealth_restore);
            if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                b->spawns[e->spawn_idx].profile.no_attack = true;
                b->spawns[e->spawn_idx].profile.ranged = false;
                b->spawns[e->spawn_idx].base.melee_apply = true;
            }
            e->is_ranged_enemy = false;
            add_skill_slot(ext, 0, reg->p[0], reg->p[1], 0.0, 0,
                           SH_ESK_FLAG_ATK_TURN | SH_ESK_FLAG_OWN_TURN | SH_ESK_FLAG_SILENCEABLE, 0.0);
            break;
        case SH_EK_SHADOW_BLADE:
            apply_initial_stealth(b, e, ext, reg->stealth_restore);
            ext->has_tick = true;
            break;
        case SH_EK_BONE_SPIKE:
            apply_initial_stealth(b, e, ext, reg->stealth_restore);
            if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                b->spawns[e->spawn_idx].profile.block_free = true;
            }
            break;

        /* ---- TIMES ---- */
        case SH_EK_TIMES:
        case SH_EK_TIMES_ARTS:
            set_hits_hp(b, e, ext->orig_max_hp > 0.0 ? ext->orig_max_hp : reg->p[0]);
            set_hit_count_flag(b, e, true, reg->kind == SH_EK_TIMES_ARTS);
            add_simple_buff(b, e, sh_key_hash("ab:unblockable"), INFINITY, true, false,
                            SH_FLAG_UNBLOCKABLE, 0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            break;
        case SH_EK_BLADES: {
            int32_t cnt = (int32_t)enemy_bb(ctx, e, "DeadSpawn.cnt", reg->p[0]);
            double atk = enemy_bb(ctx, e, "Atkup.atk", enemy_bb(ctx, e, "AtkUp.atk", reg->p[2]));
            ext->i[0] = 0; /* used blades */
            ext->i[1] = cnt;
            if (cnt > 0 && atk != 0.0) {
                double add_v[SH_ADD_COUNT] = {0};
                add_v[SH_ADD_ATK_PCT] = atk;
                add_simple_buff(b, e, sh_key_hash("ab:blade"), INFINITY, true, true, 0,
                                (1u << SH_ADD_ATK_PCT), add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
            }
            ext->has_tick = true;
            break;
        }
        case SH_EK_INVIS_SHIELD:
            add_skill_slot(ext, 0, reg->p[1], reg->p[2], 0.0, 0, 0, 0.0);
            break;
        case SH_EK_EMBER:
        case SH_EK_REGEN:
            ext->has_tick = true;
            break;

        /* ---- ELEMENT ---- */
        case SH_EK_DEEPSEA_SWIM:
        case SH_EK_DEEPSEA_DROWN_STUN3:
            ext->has_tick = true;
            break;
        case SH_EK_SYUFO:
            set_float_flag(b, e, true);
            sh_enemies_full_set_form(ctx, b, eslot, SH_EFORM_HOVER);
            break;
        case SH_EK_DEATH_EYE:
            add_skill_slot(ext, 0, reg->p[1], reg->p[2], 0.0, 0,
                           SH_ESK_FLAG_ATK_TURN | SH_ESK_FLAG_OWN_TURN | SH_ESK_FLAG_SILENCEABLE, 0.0);
            ext->has_tick = true;
            break;
        case SH_EK_NUCLEUS:
            ext->has_tick = true;
            break;
        case SH_EK_PARASITE: {
            double add_v[SH_ADD_COUNT] = {0};
            add_v[SH_ADD_TAUNT] = -1.0;
            add_simple_buff(b, e, sh_key_hash("ab:taunt"), INFINITY, true, false, 0,
                            (1u << SH_ADD_TAUNT), add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
            ext->has_tick = true;
            break;
        }
        case SH_EK_FLAME_VINE:
            ext->f[0] = b->time; /* spawn time for ATK ramp */
            ext->i[0] = 1;       /* first attack pending */
            ext->has_tick = true;
            break;

        /* ---- DOT ---- */
        case SH_EK_DSUBRL:
            sh_unit_apply_status(b, e, SH_STATUS_RESIST, INFINITY, 0.5, eslot);
            ext->immune_mask |= SH_ESTAT_IMM_SLUGGISH;
            if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                b->spawns[e->spawn_idx].profile.no_attack = true;
            }
            ext->has_tick = true;
            break;
        case SH_EK_TANK:
            ext->i[0] = (int32_t)enemy_bb(ctx, e, "Empty.sp", 2.0); /* initSp = maxSp */
            ext->i[1] = ext->i[0];
            ext->has_tick = true;
            break;
        case SH_EK_CJHOT:
            ext->immune_mask |= SH_ESTAT_IMM_SLUGGISH;
            ext->has_tick = true;
            break;

        /* ---- REFLECTION ---- */
        case SH_EK_REFRACTION:
        case SH_EK_PHALANX:
        case SH_EK_STATUE:
        case SH_EK_HOLY_GUARD:
        case SH_EK_ACREFR:
        case SH_EK_REG_ACREFM:
        case SH_EK_REG_ACREFD:
            ext->has_tick = true;
            tick_enemy_refraction(ctx, b, eslot, ext);
            if (reg->kind == SH_EK_STATUE) {
                /* Ground phase: melee only while blocked (keeps is_ranged_enemy=true for SH_PRIO_RANGED
                 * since data applyWay is RANGED, while range_radius=-1 ensures only blocker is attackable). */
                if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                    ext->f[4] = b->spawns[e->spawn_idx].base.range_radius;
                    b->spawns[e->spawn_idx].base.range_radius = -1.0;
                    b->spawns[e->spawn_idx].profile.ranged = false;
                    b->spawns[e->spawn_idx].base.melee_apply = true;
                }
            }
            if (reg->kind == SH_EK_ACREFR) {
                e->hp = sh_unit_stats(b, e)->max_hp;
                ext->last_hp = e->hp;
            }
            break;

        /* ---- FLY ---- */
        case SH_EK_ENEMY_DEF_AURA:
        case SH_EK_ENEMY_RES_AURA:
        case SH_EK_FROST_AURA:
            ext->has_tick = true;
            break;
        case SH_EK_BOMBD:
            if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                b->spawns[e->spawn_idx].profile.no_attack = true;
            }
            add_skill_slot(ext, 0, reg->p[0], reg->p[1], 0.0, 0, 0, 0.0);
            break;
        case SH_EK_ROAR:
            add_skill_slot(ext, 0, reg->p[3], reg->p[4], 0.0, 0, SH_ESK_FLAG_SILENCEABLE, 0.0);
            break;
        case SH_EK_BLACK_CLOUD:
            ext->i[0] = 0; /* ammo */
            ext->i[1] = 3; /* maxAmmo */
            add_skill_slot(ext, 0, reg->p[0], reg->p[1], 0.0, 0, SH_ESK_FLAG_SILENCEABLE, 0.0);
            add_skill_slot(ext, 1, reg->p[0], reg->p[1], 2.0, 0,
                           SH_ESK_FLAG_ATK_TURN | SH_ESK_FLAG_OWN_TURN | SH_ESK_FLAG_SILENCEABLE, 1.0);
            break;
        case SH_EK_BORN_BUGS:
            add_skill_slot(ext, 0, reg->p[0], reg->p[1], 0.0, 0, 0, 0.0);
            break;
        case SH_EK_SEED_DIVE:
            if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                b->spawns[e->spawn_idx].profile.no_attack = true;
            }
            ext->has_tick = true;
            break;

        /* ---- SPECIAL ---- */
        case SH_EK_PRISONER:
        case SH_EK_PRISONER_FREE_ALL: {
            double aspd = enemy_bb(ctx, e, "confinement.attack_speed", reg->p[1]);
            double def_f = enemy_bb(ctx, e, "confinement.def", reg->p[2]);
            double add_v[SH_ADD_COUNT] = {0};
            uint32_t mask = 0;
            if (aspd != 0.0) { mask |= (1u << SH_ADD_ASPD); add_v[SH_ADD_ASPD] = aspd; }
            if (def_f != 0.0) { mask |= (1u << SH_ADD_DEF_FLAT); add_v[SH_ADD_DEF_FLAT] = def_f; }
            add_simple_buff(b, e, sh_key_hash("ab:confined"), INFINITY, true, true, 0,
                            mask, add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
            break;
        }
        case SH_EK_RUSH_LANCER:
            ext->i[0] = (e->blocked_by < 0) ? 1 : 0; /* accelerating */
            ext->has_tick = true;
            break;
        case SH_EK_FIRST_AOE:
            e->block_weight = 3;
            break;
        case SH_EK_PASSENGER_BUS:
            e->block_weight = 4;
            ext->passenger_max = (int32_t)enemy_bb(ctx, e, "Bus.max_cnt", reg->p[0]);
            ext->has_tick = true;
            break;
        case SH_EK_PASSENGER_CAMEL:
            ext->flags |= SH_EEXT_FLAG_CAMEL_BUS;
            ext->passenger_max = (int32_t)enemy_bb(ctx, e, "bus.max_cnt", reg->p[0]);
            e->move_speed_floor = SH_EF_CAMEL_SPEED_FLOOR;
            sh_unit_mark_dirty(e);
            add_simple_buff(b, e, sh_key_hash("ab:unblockable"), INFINITY, true, false,
                            SH_FLAG_UNBLOCKABLE, 0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            ext->has_tick = true;
            break;
        case SH_EK_HIT_SHIELD:
            grant_hit_shield(b, e, (int32_t)enemy_bb(ctx, e, "Shield.max_block_damage_cnt", reg->p[0]));
            break;
        case SH_EK_TAUNT: {
            double add_v[SH_ADD_COUNT] = {0};
            add_v[SH_ADD_TAUNT] = enemy_bb(ctx, e, "taunt.taunt_level", reg->p[0]);
            add_simple_buff(b, e, sh_key_hash("ab:taunt"), INFINITY, true, false, 0,
                            (1u << SH_ADD_TAUNT), add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
            break;
        }
        case SH_EK_CHIMERA:
            ext->has_tick = true;
            break;
        case SH_EK_CHALICE:
            ext->f[0] = enemy_bb(ctx, e, "takeDmg.range_radius", reg->p[0]);
            ext->f[1] = enemy_bb(ctx, e, "takeDmg.damage_scale", reg->p[1]);
            ext->flags |= SH_EEXT_FLAG_CHALICE_REG;
            ctx->chalice_count++;
            break;
        case SH_EK_UNBLOCKABLE:
        case SH_EK_DUCK_RUN:
            add_simple_buff(b, e, sh_key_hash("ab:unblockable"), INFINITY, true, false,
                            SH_FLAG_UNBLOCKABLE, 0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            break;
        case SH_EK_RAGER:
            ext->has_tick = true;
            break;
        case SH_EK_STMGUN:
            add_skill_slot(ext, 0, reg->p[0], reg->p[1], 10.0, 0,
                           SH_ESK_FLAG_ATK_TURN | SH_ESK_FLAG_OWN_TURN, 0.0);
            break;
        case SH_EK_SPNAXE:
            ext->watch_deaths = true;
            break;
        case SH_EK_DSEED:
            if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                b->spawns[e->spawn_idx].profile.no_attack = true;
            }
            add_simple_buff(b, e, sh_key_hash("ab:dseed"), INFINITY, true, false,
                            SH_FLAG_SELF_BOUND | SH_FLAG_NO_MOVE | SH_FLAG_UNBLOCKABLE | SH_FLAG_NO_DISPLACE,
                            0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            ext->has_tick = true;
            break;
        case SH_EK_MAX_TARGETS_2:
            if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                b->spawns[e->spawn_idx].profile.max_targets = 2;
            }
            break;
        case SH_EK_TRSLIM:
            add_skill_slot(ext, 0, reg->p[0], reg->p[1], 0.0, 0, SH_ESK_FLAG_SILENCEABLE, 0.0);
            break;
        case SH_EK_VTSK: {
            add_skill_slot(ext, 0, reg->p[2], reg->p[3], 0.0, 0, 0, 0.0);
            ShEnemyDelayed *d = alloc_delayed(ctx);
            if (d) {
                d->kind = SH_EDELAY_VTSK_BARRAGE;
                d->src_slot = eslot; d->src_id = e->id;
                d->count = (int32_t)reg->p[0];
                d->due = b->time + 0.5;
            }
            break;
        }
        case SH_EK_WINTUN: {
            double mul_v[SH_MUL_COUNT] = {0};
            mul_v[SH_MUL_MOVE] = enemy_bb(ctx, e, "1.move_speed", reg->p[0]);
            add_simple_buff(b, e, sh_key_hash("ab:barrel"), INFINITY, true, false, 0,
                            0, NULL, (1u << SH_MUL_MOVE), mul_v, SH_REFRESH_REPLACE, 1);
            break;
        }
        case SH_EK_PARROT:
            set_float_flag(b, e, true);
            sh_enemies_full_set_form(ctx, b, eslot, SH_EFORM_HOVER);
            ext->has_tick = true;
            break;
        case SH_EK_HLCHGR:
        case SH_EK_CRSHD:
            ext->has_tick = true;
            break;
        case SH_EK_YMGTOP:
            add_skill_slot(ext, 0, reg->p[0], reg->p[1], 0.0, 0, SH_ESK_FLAG_SILENCEABLE, 0.0);
            ext->has_tick = true;
            break;
        case SH_EK_RKMBST: {
            double add_v[SH_ADD_COUNT] = {0};
            double mul_v[SH_MUL_COUNT] = {0};
            add_v[SH_ADD_TAUNT] = 1.0;
            add_simple_buff(b, e, sh_key_hash("ab:taunt"), INFINITY, true, false, 0,
                            (1u << SH_ADD_TAUNT), add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
            double dr = enemy_bb(ctx, e, "M0Shield.damage_resistance", reg->p[0]);
            double aspd = enemy_bb(ctx, e, "M0Shield.attack_speed", reg->p[1]);
            double shr = enemy_bb(ctx, e, "M0Shield.init_shield_hp_ratio", reg->p[2]);
            memset(add_v, 0, sizeof(add_v));
            add_v[SH_ADD_ASPD] = aspd;
            mul_v[SH_MUL_DMG_TAKEN] = 1.0 - dr;
            add_simple_buff(b, e, sh_key_hash("ab:m0"), INFINITY, true, true, 0,
                            (1u << SH_ADD_ASPD), add_v, (1u << SH_MUL_DMG_TAKEN), mul_v, SH_REFRESH_REPLACE, 1);
            double sh = sh_unit_stats(b, e)->max_hp * shr;
            if (sh > 0.0) {
                ShBuff bf;
                memset(&bf, 0, sizeof(bf));
                bf.key_hash = sh_key_hash("ab:m0barrier");
                bf.source_uid = eslot;
                bf.duration = INFINITY;
                bf.stacks = 1; bf.max_stacks = 1;
                bf.refresh = SH_REFRESH_REPLACE;
                bf.persist = true; bf.shield = sh;
                sh_unit_add_buff(b, e, &bf);
            }
            break;
        }
        case SH_EK_MNCTPT:
            if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                b->spawns[e->spawn_idx].profile.block_free = true;
            }
            break;

        /* ---- BOUNTY LEADERS ---- */
        case SH_EK_POMPEII:
            if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                b->spawns[e->spawn_idx].profile.max_targets = 4;
            }
            ext->has_tick = true;
            break;
        case SH_EK_CROWNS:
            add_skill_slot(ext, 0, reg->p[0], reg->p[1], 0.0, 0, SH_ESK_FLAG_SILENCEABLE, 0.0);
            break;
        case SH_EK_CQBW:
            add_skill_slot(ext, 0, reg->p[0], reg->p[1], 4.8, 0,
                           SH_ESK_FLAG_ATK_TURN | SH_ESK_FLAG_OWN_TURN, 0.0);
            break;
        case SH_EK_MOUSEK: {
            ext->arts_barrier_max = enemy_bb(ctx, e, "shield.dynamic", reg->p[0]);
            ext->arts_barrier = ext->arts_barrier_max;
            double add_v[SH_ADD_COUNT] = {0};
            add_v[SH_ADD_DEF_FLAT] = enemy_bb(ctx, e, "defup.def", reg->p[1]);
            add_simple_buff(b, e, sh_key_hash("ab:sandDef"), INFINITY, true, true, 0,
                            (1u << SH_ADD_DEF_FLAT), add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
            add_skill_slot(ext, 0, 15.0, 20.0, 2.333, 0, SH_ESK_FLAG_ATK_TURN | SH_ESK_FLAG_OWN_TURN, 0.0);
            add_skill_slot(ext, 1, 25.0, 60.0, 1.333, 0, SH_ESK_FLAG_ATK_TURN | SH_ESK_FLAG_OWN_TURN, 0.0);
            break;
        }
        case SH_EK_MDROCK: {
            ext->arts_barrier_max = enemy_bb(ctx, e, "shield.dynamic", reg->p[0]);
            ext->arts_barrier = ext->arts_barrier_max;
            double add_v[SH_ADD_COUNT] = {0};
            add_v[SH_ADD_HP_PCT] = enemy_bb(ctx, e, "shield.max_hp", reg->p[1]);
            add_v[SH_ADD_ASPD] = enemy_bb(ctx, e, "shield.attack_speed", reg->p[2]);
            add_simple_buff(b, e, sh_key_hash("ab:rockPower"), INFINITY, true, true, 0,
                            (1u << SH_ADD_HP_PCT) | (1u << SH_ADD_ASPD), add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
            add_skill_slot(ext, 0, reg->p[4], reg->p[5], 0.0, 0, 0, 0.0);
            break;
        }
        case SH_EK_DEKGHT:
            ext->watch_deaths = true;
            add_skill_slot(ext, 0, reg->p[0], reg->p[1], 0.0, 0, SH_ESK_FLAG_ATK_TURN, 0.0);
            break;
        case SH_EK_DEKGHT_2:
            ext->watch_deaths = true;
            if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                b->spawns[e->spawn_idx].profile.max_targets = 2;
            }
            add_skill_slot(ext, 0, reg->p[0], reg->p[1], 1.667, 0,
                           SH_ESK_FLAG_ATK_TURN | SH_ESK_FLAG_OWN_TURN, 0.0);
            break;
        case SH_EK_REID:
            add_skill_slot(ext, 0, reg->p[3], 0.0, 0.0, 0, 0, 0.0);
            break;
        case SH_EK_ROCKMAN:
            add_skill_slot(ext, 0, reg->p[0], reg->p[1], 2.333, 0,
                           SH_ESK_FLAG_ATK_TURN | SH_ESK_FLAG_OWN_TURN, 0.0);
            break;
        case SH_EK_BALLOON:
            add_skill_slot(ext, 0, reg->p[0], reg->p[1], 0.0, 0, 0, 0.0);
            ext->has_tick = true;
            break;
        case SH_EK_AXETRO:
            ext->f[0] = -INFINITY;
            ext->has_tick = true;
            break;
        case SH_EK_FLKING:
            add_skill_slot(ext, 0, reg->p[1], reg->p[2], 0.0, 0, 0, 0.0);
            ext->has_tick = true;
            break;
        case SH_EK_SMGRD:
            ext->has_tick = true;
            break;
        case SH_EK_SMSHA:
            add_skill_slot(ext, 0, reg->p[4], reg->p[5], 1.667, 0,
                           SH_ESK_FLAG_ATK_TURN | SH_ESK_FLAG_OWN_TURN | SH_ESK_FLAG_SILENCEABLE, 0.0);
            break;
        case SH_EK_MCMSTR:
            if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                if (b->spawns[e->spawn_idx].base.range_radius < 2.5)
                    b->spawns[e->spawn_idx].base.range_radius = 2.5;
                b->spawns[e->spawn_idx].base.melee_apply = false;
                b->spawns[e->spawn_idx].profile.ranged = true;
                e->is_ranged_enemy = true;
            }
            break;
        case SH_EK_JAKILL: {
            ext->atk_dmg_type_override = SH_DMG_ARTS;
            if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                b->spawns[e->spawn_idx].base.melee_apply = false;
                b->spawns[e->spawn_idx].profile.ranged = true;
                b->spawns[e->spawn_idx].profile.dmg_type = SH_DMG_ARTS;
                e->is_ranged_enemy = true;
            }
            double add_v[SH_ADD_COUNT] = {0};
            add_v[SH_ADD_RES_FLAT] = enemy_bb(ctx, e, "enhance.magic_resistance", reg->p[1]);
            add_simple_buff(b, e, sh_key_hash("ab:warden"), INFINITY, true, true, 0,
                            (1u << SH_ADD_RES_FLAT), add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
            break;
        }
        case SH_EK_XI:
            add_skill_slot(ext, 0, 70.0, 30.0, 0.0, 0, SH_ESK_FLAG_ATK_TURN, 0.0);
            add_skill_slot(ext, 1, 70.0, 40.0, 0.0, 0, SH_ESK_FLAG_ATK_TURN, 0.0);
            add_skill_slot(ext, 2, 30.0, 15.0, 1.333, 0, SH_ESK_FLAG_ATK_TURN | SH_ESK_FLAG_OWN_TURN, 0.0);
            ext->has_tick = true;
            break;
        case SH_EK_BLKSWB:
            sh_unit_apply_status(b, e, SH_STATUS_RESIST, INFINITY, 0.5, eslot);
            add_skill_slot(ext, 0, 30.0, 0.0, 0.0, 0, 0, 0.0);
            add_skill_slot(ext, 1, 30.0, 0.0, 0.0, 0, 0, 0.0);
            add_skill_slot(ext, 2, 15.0, 15.0, 2.067, 0, SH_ESK_FLAG_ATK_TURN | SH_ESK_FLAG_OWN_TURN, 0.0);
            add_skill_slot(ext, 3, 15.0, 15.0, 2.067, 0, SH_ESK_FLAG_ATK_TURN | SH_ESK_FLAG_OWN_TURN, 0.0);
            break;
        case SH_EK_WLFMSTER: {
            ext->immune_mask |= SH_ESTAT_IMM_STUN;
            double dr = enemy_bb(ctx, e, "Passive.damage_resistance", reg->p[0]);
            double mul_v[SH_MUL_COUNT] = {0};
            mul_v[SH_MUL_DMG_TAKEN] = 1.0 - dr;
            add_simple_buff(b, e, sh_key_hash("ab:wolfGuard"), INFINITY, true, true, 0,
                            0, NULL, (1u << SH_MUL_DMG_TAKEN), mul_v, SH_REFRESH_REPLACE, 1);
            ext->f[3] = -INFINITY; /* waitUntil */
            add_skill_slot(ext, 0, 55.0, 55.0, 0.0, 0, SH_ESK_FLAG_ATK_TURN | SH_ESK_FLAG_OWN_TURN, 0.0);
            ext->has_tick = true;
            break;
        }
        case SH_EK_MPPLAI:
            add_simple_buff(b, e, sh_key_hash("ab:origin"), INFINITY, true, false, SH_FLAG_NO_DISPLACE,
                            0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            ext->immune_mask |= SH_ESTAT_IMM_STUN | SH_ESTAT_IMM_SLEEP | SH_ESTAT_IMM_COLD |
                                SH_ESTAT_IMM_FREEZE | SH_ESTAT_IMM_LEVITATE | SH_ESTAT_IMM_FEAR;
            ext->has_tick = true;
            break;
        case SH_EK_XDELK:
            add_skill_slot(ext, 0, reg->p[0], reg->p[1], 0.0, 0, 0, 0.0);
            ext->has_tick = true;
            break;
        case SH_EK_YUANZAI:
            add_simple_buff(b, e, sh_key_hash("ab:unblockable"), INFINITY, true, false,
                            SH_FLAG_UNBLOCKABLE, 0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            ext->has_tick = true;
            break;
        case SH_EK_CBJEDI:
        case SH_EK_YMGDS:
        case SH_EK_XDSNOW:
        case SH_EK_XDPENG:
            ext->has_tick = true;
            break;

        /* ---- OFFICIAL BOSSES & PARTS ---- */
        case SH_EK_BOSS_HELM:
            ext->atk_dmg_type_override = SH_DMG_ARTS;
            add_skill_slot(ext, 0, reg->p[2], reg->p[3], 2.333, 1,
                           SH_ESK_FLAG_ATK_TURN, 0.0);
            add_skill_slot(ext, 1, reg->p[4], reg->p[5], 0.0, 0, 0, 0.0);
            ext->has_tick = true;
            break;
        case SH_EK_BOSS_BLADE:
            e->motion = SH_MOTION_FLY;
            ext->f[0] = (strcmp(reg->id, "enemy_9014_acstma") == 0) ? 12.0 : 8.0; /* origin x */
            ext->f[1] = 3.0; /* origin y */
            add_simple_buff(b, e, sh_key_hash("boss:hover"), INFINITY, true, true,
                            SH_FLAG_INVULNERABLE | SH_FLAG_UNTARGETABLE, 0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            add_simple_buff(b, e, sh_key_hash("boss:anchor"), INFINITY, true, false,
                            SH_FLAG_NO_MOVE | SH_FLAG_SELF_BOUND | SH_FLAG_UNBLOCKABLE | SH_FLAG_NO_DISPLACE,
                            0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            sh_enemies_full_set_form(ctx, b, eslot, SH_EFORM_HOVER);
            add_skill_slot(ext, 0, reg->p[1], reg->p[2], 0.0, 0, 0, 0.0);
            ext->has_tick = true;
            break;
        case SH_EK_BOSS_SHELL:
            set_hits_hp(b, e, ext->orig_max_hp > 0.0 ? ext->orig_max_hp : 8.0);
            set_hit_count_flag(b, e, true, false);
            add_simple_buff(b, e, sh_key_hash("boss:shellGuard"), INFINITY, true, false,
                            SH_FLAG_NO_DISPLACE, 0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            ext->has_tick = true;
            break;
        case SH_EK_BOSS_GUN:
            add_simple_buff(b, e, sh_key_hash("boss:unblockable"), INFINITY, true, false,
                            SH_FLAG_UNBLOCKABLE, 0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            boss_aspd_floor(b, e, 0.0);
            ext->i[0] = -1; /* last target slot */
            ext->i[1] = 0;  /* ASPD stacks */
            add_skill_slot(ext, 0, 30.0, 10.0, 0.0, 0, 0, 0.0);
            if (ext->flags & SH_EEXT_FLAG_HIDDEN_VARIANT) {
                add_skill_slot(ext, 1, 45.0, 20.0, 0.0, 0, 0, 0.0);
            }
            boss_try_mirror(ctx, b, e, reg->id, (ext->flags & SH_EEXT_FLAG_HIDDEN_VARIANT) ? 0.1 : 0.0);
            ext->has_tick = true;
            break;
        case SH_EK_BOSS_SPRING_ARTS:
        case SH_EK_BOSS_SPRING_ELEM:
        case SH_EK_BOSS_SPRING_HITS:
            add_simple_buff(b, e, sh_key_hash("boss:springUnblockable"), INFINITY, true, false,
                            SH_FLAG_UNBLOCKABLE, 0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            boss_spring_raise(ctx, b, eslot, ext);
            ext->has_tick = true;
            break;
        case SH_EK_BOSS_PIPE:
            if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                b->spawns[e->spawn_idx].profile.no_attack = true;
            }
            boss_aspd_floor(b, e, 0.0);
            ext->f[0] = 0.0;      /* summon acc */
            ext->f[1] = INFINITY; /* custom atk acc */
            add_skill_slot(ext, 0, reg->p[4], reg->p[5], 4.167, 0, SH_ESK_FLAG_ATK_TURN, 0.0);
            ext->has_tick = true;
            break;
        case SH_EK_BOSS_STRING:
            if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                b->spawns[e->spawn_idx].profile.no_attack = true;
            }
            boss_aspd_floor(b, e, 0.0);
            add_simple_buff(b, e, sh_key_hash("boss:eternal"), INFINITY, true, false,
                            SH_FLAG_INVULNERABLE | SH_FLAG_UNTARGETABLE, 0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            ext->f[0] = 0.0;
            ext->f[1] = INFINITY;
            add_skill_slot(ext, 0, reg->p[3], reg->p[4], 3.333, 0, SH_ESK_FLAG_ATK_TURN, 0.0);
            ext->has_tick = true;
            break;
        case SH_EK_BOSS_ECHO:
            set_hits_hp(b, e, ext->orig_max_hp > 0.0 ? ext->orig_max_hp : 10.0);
            set_hit_count_flag(b, e, true, false);
            e->block_weight = SH_EF_ECHO_BLOCK_WEIGHT;
            set_echo_form(ctx, b, eslot, false); /* dark by default */
            add_skill_slot(ext, 0, 5.0, 2.0, 0.0, 0, 0, 0.0);
            break;
        case SH_EK_BOSS_QUINTUS:
            ext->f[0] = b->time; /* t0 */
            ext->f[1] = b->time; /* stageAt */
            if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                b->spawns[e->spawn_idx].profile.max_targets = 2;
            }
            add_skill_slot(ext, 0, 40.0, 45.0, 1.667, 0, SH_ESK_FLAG_ATK_TURN, 0.0);
            add_skill_slot(ext, 1, 40.0, 37.0, 3.0,   0, SH_ESK_FLAG_ATK_TURN, 0.0);
            add_skill_slot(ext, 2, 40.0, 50.0, 2.0,   0, SH_ESK_FLAG_ATK_TURN | SH_ESK_FLAG_OWN_TURN, 0.0);
            add_skill_slot(ext, 3, 100.0, 200.0, 4.467, 0, SH_ESK_FLAG_ATK_TURN | SH_ESK_FLAG_OWN_TURN, 0.0);
            ext->has_tick = true;
            break;
        case SH_EK_BOSS_LUCIEN:
        case SH_EK_BOSS_PHANTOM: {
            double pen = (b->cfg.has_shared_boss && ctx->ds != NULL) ? 0.2 : enemy_bb(ctx, e, "penetrate.def_penetrate", reg->p[0]);
            if (pen > 0.0) {
                double add_v[SH_ADD_COUNT] = {0};
                add_v[SH_ADD_DEF_IGNORE_PCT] = pen;
                add_simple_buff(b, e, sh_key_hash("boss:pierce"), INFINITY, true, false, 0,
                                (1u << SH_ADD_DEF_IGNORE_PCT), add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
            }
            add_skill_slot(ext, 0, reg->p[3], reg->p[4], 1.8, 0, SH_ESK_FLAG_ATK_TURN | SH_ESK_FLAG_OWN_TURN, 0.0);
            if (reg->kind == SH_EK_BOSS_LUCIEN) {
                add_skill_slot(ext, 1, reg->p[5], 10.0, 0.0, 1, 0, 0.0);
                boss_try_mirror(ctx, b, e, reg->id, 0.0);
            }
            ext->has_tick = true;
            break;
        }
        case SH_EK_BOSS_LION:
            ext->sp = 0.0;
            ext->f[0] = -1.0; /* nextAnim */
            ext->f[1] = reg->p[3]; /* equip SP cost 25 */
            add_skill_slot(ext, 0, 0.0, 0.0, 3.667, 1, SH_ESK_FLAG_ATK_TURN, 0.0);
            add_skill_slot(ext, 1, 999.0, 999.0, 5.667, 5, SH_ESK_FLAG_ATK_TURN, 0.0);
            ext->has_tick = true;
            break;
        case SH_EK_BOSS_EQUIP:
            add_simple_buff(b, e, sh_key_hash("boss:equip"), INFINITY, true, false,
                            SH_FLAG_INVULNERABLE | SH_FLAG_UNTARGETABLE | SH_FLAG_NO_MOVE,
                            0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            break;
        case SH_EK_BOSS_DEER:
            if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                b->spawns[e->spawn_idx].profile.no_attack = true;
            }
            ext->f[0] = INFINITY; /* attack acc */
            add_skill_slot(ext, 0, reg->p[2], reg->p[3], 0.0,   0, SH_ESK_FLAG_ATK_TURN, 0.0);
            add_skill_slot(ext, 1, reg->p[4], reg->p[4], 2.667, 0, SH_ESK_FLAG_ATK_TURN, 0.0);
            ext->has_tick = true;
            break;

        /* ---- REGULATION ENEMIES ---- */
        case SH_EK_REG_LTNCLR:
        case SH_EK_REG_KRGRG:
        case SH_EK_REG_DSUPLY:
        case SH_EK_REG_DKLORD:
            ext->has_tick = true;
            break;
        case SH_EK_REG_WINGNT:
            if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                b->spawns[e->spawn_idx].base.range_radius = reg->p[1];
                b->spawns[e->spawn_idx].base.melee_apply = false;
                b->spawns[e->spawn_idx].profile.ranged = true;
                e->is_ranged_enemy = true;
            }
            break;
        case SH_EK_REG_BDGUAD:
            add_skill_slot(ext, 0, reg->p[1], reg->p[2], 0.0, 0, SH_ESK_FLAG_SILENCEABLE, 0.0);
            break;
        case SH_EK_REG_LRWZRD:
            add_skill_slot(ext, 0, reg->p[0], 0.0, 0.0, 0, 0, 0.0);
            ext->has_tick = true;
            break;
        case SH_EK_REG_LRMZRD:
            add_skill_slot(ext, 0, reg->p[0], 0.0, 0.0, 0, 0, 0.0);
            ext->has_tick = true;
            break;
        case SH_EK_REG_REBORN_CREATION: {
            ext->flags |= SH_EEXT_FLAG_REBORN_CREATION;
            ext->i[0] = (int32_t)enemy_bb(ctx, e, "buff_to_blocker.block_cnt", reg->p[1]);
            ext->i[1] = (int32_t)enemy_bb(ctx, e, "buff_to_blocker.max_valid_stack_cnt", reg->p[2]);
            double dr = enemy_bb(ctx, e, "dmg_res.damage_resistance", reg->p[0]);
            double mul = (1.0 - dr > 0.0) ? (1.0 - dr) : 0.0;
            double mul_v[SH_MUL_COUNT] = {0};
            mul_v[SH_MUL_PHYS_TAKEN] = mul;
            mul_v[SH_MUL_ARTS_TAKEN] = mul;
            add_simple_buff(b, e, sh_key_hash("reg:rebornCreation"), INFINITY, true, false, 0,
                            0, NULL, (1u << SH_MUL_PHYS_TAKEN) | (1u << SH_MUL_ARTS_TAKEN), mul_v, SH_REFRESH_REPLACE, 1);
            ext->has_tick = true;
            break;
        }
        case SH_EK_REG_GUNSHO:
            add_skill_slot(ext, 0, reg->p[0], reg->p[1], 1.567, 0,
                           SH_ESK_FLAG_ATK_TURN | SH_ESK_FLAG_OWN_TURN | SH_ESK_FLAG_SILENCEABLE, 0.0);
            break;
        case SH_EK_REG_MHBOAR:
            e->block_weight = 2;
            ext->i[0] = (e->blocked_by < 0) ? 1 : 0;
            ext->has_tick = true;
            break;
        case SH_EK_REG_MNCTUR:
            add_skill_slot(ext, 0, reg->p[0], reg->p[1], 1.0, 0, 0, 0.0);
            ext->has_tick = true;
            break;
        case SH_EK_REG_LFKGHT:
            add_skill_slot(ext, 0, reg->p[1], reg->p[2], 0.0, 0, SH_ESK_FLAG_SILENCEABLE, 0.0);
            break;
        case SH_EK_REG_WDKGHT:
        case SH_EK_REG_ACPARA:
            ext->watch_deaths = true;
            break;
        case SH_EK_REG_HARCHN:
            if (reg->p[2] > 0.0) {
                add_skill_slot(ext, 0, reg->p[2], reg->p[3], 0.0, 0, SH_ESK_FLAG_SILENCEABLE, 0.0);
            }
            break;
        case SH_EK_REG_ACBLK:
            apply_initial_stealth(b, e, ext, reg->stealth_restore);
            ext->has_tick = true;
            break;
        case SH_EK_REG_ACHEST:
            if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                b->spawns[e->spawn_idx].profile.no_attack = true;
            }
            add_simple_buff(b, e, sh_key_hash("reg:hostage"), INFINITY, true, false, SH_FLAG_NO_MOVE,
                            0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            break;

        /* ---- REGULATION BOSSES & PARTS ---- */
        case SH_EK_REGBOSS_MECH:
            if (ext->flags & SH_EEXT_FLAG_HIDDEN_VARIANT) {
                reg_mech_spawn_armors(ctx, b, eslot);
                add_skill_slot(ext, 0, 10.0, 10.0, 0.0, 0, 0, 0.0); /* LaunchArmor */
                add_skill_slot(ext, 1, 0.0, 0.0, 0.0, 0, SH_ESK_FLAG_SP_DRIVEN, 45.0); /* SkSummonArmor */
                add_skill_slot(ext, 2, 45.0, 0.0, 0.0, 0, 0, 0.0); /* SommonSquad */
            } else {
                add_skill_slot(ext, 2, 0.0, 0.0, 0.0, 0, SH_ESK_FLAG_SP_DRIVEN, 25.0);
            }
            ext->has_tick = true;
            break;
        case SH_EK_REGBOSS_ARMOR:
            add_simple_buff(b, e, sh_key_hash("reg:hold"), INFINITY, true, false,
                            SH_FLAG_UNTARGETABLE | SH_FLAG_NO_MOVE, 0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            add_skill_slot(ext, 0, 0.0, 0.0, 0.0, 0, SH_ESK_FLAG_SP_DRIVEN, 45.0);
            ext->has_tick = true;
            break;
        case SH_EK_REGBOSS_SPIDER:
            if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                b->spawns[e->spawn_idx].profile.no_attack = true;
            }
            ext->f[0] = INFINITY; /* attack acc */
            add_skill_slot(ext, 0, 25.0, 15.0, 0.0, 0, 0, 0.0); /* Net */
            if (ext->flags & SH_EEXT_FLAG_HIDDEN_VARIANT) {
                add_skill_slot(ext, 1, 30.0, 25.0, 0.0, 99, 0, 0.0); /* AcidRain */
            }
            ext->has_tick = true;
            break;
        case SH_EK_REGBOSS_WEB: {
            if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                b->spawns[e->spawn_idx].profile.no_attack = true;
            }
            double add_v[SH_ADD_COUNT] = {0};
            add_v[SH_ADD_TAUNT] = 1.0;
            add_simple_buff(b, e, sh_key_hash("reg:web"), INFINITY, true, false,
                            SH_FLAG_NO_MOVE | SH_FLAG_NO_DISPLACE, (1u << SH_ADD_TAUNT), add_v,
                            0, NULL, SH_REFRESH_REPLACE, 1);
            ext->has_tick = true;
            break;
        }
        case SH_EK_REGBOSS_EEL:
            add_skill_slot(ext, 0, 24.0, 24.0, 0.0, 80, SH_ESK_FLAG_SILENCEABLE, 0.0);
            ext->has_tick = true;
            break;
        case SH_EK_REGBOSS_BEAST: {
            if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                b->spawns[e->spawn_idx].profile.no_attack = true;
            }
            sh_unit_apply_status(b, e, SH_STATUS_RESIST, INFINITY, 0.8, eslot);
            /* Spawn Tail if not already present */
            bool has_tail = false;
            for (int32_t i = 0; i < b->enemy_count; i++) {
                ShEnemyExtState *ox = sh_enemies_full_get_ext(ctx, b, b->enemy_slots[i]);
                if (ox && ox->kind == SH_EK_REGBOSS_TAIL && b->units[b->enemy_slots[i]].alive) {
                    has_tail = true; break;
                }
            }
            if (!has_tail) {
                spawn_child_enemy(ctx, b, e, "enemy_2123_dyjsww", e->x + 1.0, e->y,
                                  false, false, 1.0, 0.0, 0, eslot, 0, 0.0, 0.0);
            }
            add_skill_slot(ext, 0, 2.0, 0.0, 0.0, 0, 0, 0.0); /* CombatAoe */
            ext->has_tick = true;
            break;
        }
        case SH_EK_REGBOSS_TAIL:
            if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                b->spawns[e->spawn_idx].profile.no_attack = true;
            }
            add_simple_buff(b, e, sh_key_hash("reg:untarget"), INFINITY, true, false,
                            SH_FLAG_UNTARGETABLE, 0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            ext->watch_deaths = true;
            add_skill_slot(ext, 0, 30.0, 30.0, 0.0, 0, 0, 0.0); /* Blink */
            add_skill_slot(ext, 1, 30.0, 30.0, 0.0, 0, 0, 0.0); /* Punishment */
            add_skill_slot(ext, 2, 999.0, 999.0, 0.0, 0, 0, 0.0); /* GlobalDoom */
            ext->has_tick = true;
            break;

        default:
            break;
    }
}

/* =========================================================================
 * Hook Handlers: HitOut (200), Chalice (-400), HitIn (-500), Damaged (50)
 * ========================================================================= */

static void hook_hit_out(ShBattle *b, ShHookCtx *hc, void *user_ctx) {
    ShEnemyFullCtx *ctx = (ShEnemyFullCtx *)user_ctx;
    if (!ctx || !b || !hc || hc->cancel || tls_ability_dmg_depth > 0) return;
    int32_t sslot = hc->source_slot;
    int32_t tslot = hc->target_slot;
    if (!valid_slot(b, sslot) || b->units[sslot].side != SH_SIDE_ENEMY) return;
    ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, sslot);
    if (!ext) return;
    ShUnit *e = &b->units[sslot];
    ShUnit *t = valid_slot(b, tslot) ? &b->units[tslot] : NULL;
    const ShEnemyRegEntry *reg = ext_reg(ext);

    if (ext->atk_dmg_type_override >= 0 && hc->dmg_type != SH_DMG_ELEMENTAL) {
        hc->dmg_type = (ShDmgType)ext->atk_dmg_type_override;
    }

    switch ((ShEnemyHandlerKind)ext->kind) {
        case SH_EK_SHADOW_KILLER:
            if (ext->flags & SH_EEXT_FLAG_POWER_READY) {
                hc->amount *= enemy_bb(ctx, e, "atk_scale", reg ? reg->p[0] : 2.0);
            }
            break;
        case SH_EK_TANK:
            if (ext->i[2] == 0 && t && tslot == e->blocked_by) {
                hc->amount *= enemy_bb(ctx, e, "Empty.attack@chuang_atk_scale", 2.0);
            }
            break;
        case SH_EK_TEAPOT:
        case SH_EK_UACANN:
        case SH_EK_SKULSR:
        case SH_EK_FLKING:
        case SH_EK_MCMSTR: {
            if (!t) break;
            bool unblocked_only = (ext->kind == SH_EK_SKULSR || ext->kind == SH_EK_FLKING || ext->kind == SH_EK_MCMSTR);
            bool do_splash = !unblocked_only || (e->blocked_by < 0);
            double scale = 1.0;
            if (ext->kind == SH_EK_SKULSR) scale = do_splash ? 0.26 : 1.0;
            else if (ext->kind == SH_EK_FLKING) scale = do_splash ? enemy_bb(ctx, e, "atkdown.atk_scale", 0.4) : 1.0;
            else if (ext->kind == SH_EK_MCMSTR) scale = do_splash ? 1.0 : enemy_bb(ctx, e, "combat.attack@mcmstr_rage_attack.atk_scale", 3.0);
            hc->amount *= scale;
            if (do_splash) {
                int32_t area[SH_MAX_ALLIES];
                int32_t na = 0;
                bool no_air = (ext->kind == SH_EK_TEAPOT || ext->kind == SH_EK_UACANN);
                if (ext->kind == SH_EK_SKULSR || ext->kind == SH_EK_FLKING || ext->kind == SH_EK_MCMSTR) {
                    na = collect_area_allies_tiles(b, e, t->tile_r, t->tile_c, true, 1, false, area, SH_MAX_ALLIES);
                } else {
                    na = collect_area_allies(b, e, t->x, t->y, 1.0, no_air, area, SH_MAX_ALLIES);
                }
                double sp_dmg = sh_unit_stats_fast(b, e)->atk * scale;
                for (int32_t i = 0; i < na; i++) {
                    if (area[i] == tslot) continue;
                    hurt_ally(b, sslot, area[i], sp_dmg, hc->dmg_type, false);
                    if (ext->kind == SH_EK_SKULSR && b->units[area[i]].alive) {
                        sh_unit_apply_status(b, &b->units[area[i]], SH_STATUS_DEF_DOWN, 5.0, 0.5, sslot);
                    }
                }
            }
            break;
        }
        case SH_EK_STEAL_AMMO:
            /* Ammo steal only applies to true ammo-kind skills/traits; do not drain SP from non-ammo skills. */
            break;
        case SH_EK_INFECTION_ARTS:
            if (is_on_terrain(b, e, SH_TERRAIN_INFECTION)) hc->dmg_type = SH_DMG_ARTS;
            break;
        case SH_EK_CHIMERA:
            if (!(ext->flags & SH_EEXT_FLAG_COMBAT_ON) && is_on_terrain(b, e, SH_TERRAIN_INFECTION)) {
                ext->flags |= SH_EEXT_FLAG_COMBAT_ON;
                ext->atk_dmg_type_override = SH_DMG_ARTS;
                hc->dmg_type = SH_DMG_ARTS;
            }
            break;
        case SH_EK_ICEBRK:
        case SH_EK_REG_SNSBR:
            if (t && (sh_unit_stats_fast(b, t)->flags & SH_FLAG_FREEZE)) {
                hc->amount *= enemy_bb(ctx, e, "atkup.atk_scale", reg ? reg->p[0] : 1.5);
            }
            break;
        case SH_EK_MLASRT:
        case SH_EK_YMGPRC:
            if (ext->flags & SH_EEXT_FLAG_POWER_READY) {
                hc->amount *= (reg && reg->p[1] > 0.0) ? reg->p[ext->kind == SH_EK_MLASRT ? 2 : 1] : 1.5;
            }
            break;
        case SH_EK_SPNAXE:
            if (t && tslot != e->blocked_by) {
                hc->amount *= enemy_bb(ctx, e, "Attack.attack@ranged_atk_scale", 0.5);
            }
            break;
        case SH_EK_VTSK:
            if (t && tslot != e->blocked_by) {
                hc->amount *= enemy_bb(ctx, e, "range.attack@atk_scale_range", 0.8);
            }
            break;
        case SH_EK_WINTUN:
            if (!(ext->flags & SH_EEXT_FLAG_FIRST_DONE) && !is_silenced(b, e)) {
                hc->amount *= enemy_bb(ctx, e, "blockee_atk_scale", 2.8);
            }
            break;
        case SH_EK_SMGRD:
            if (t && t->side == SH_SIDE_ALLY) {
                int32_t dr = abs((int)t->tile_r - (int)iround_coord(e->y));
                int32_t dc = abs((int)t->tile_c - (int)iround_coord(e->x));
                if (dr <= 1 && dc <= 1) hc->amount *= enemy_bb(ctx, e, "DamageUp.atk_scale", 2.5);
            }
            break;
        case SH_EK_JAKILL:
            if (ext->phase >= 2 && (ext->flags & SH_EEXT_FLAG_POWER_READY)) {
                hc->def_ign_pct = clamp01(hc->def_ign_pct + 0.6);
            }
            break;
        case SH_EK_BLKSWB:
            if (t && tslot == e->blocked_by) {
                double pen = (ext->phase >= 2) ? 0.4 : 0.2;
                hc->def_ign_pct = clamp01(hc->def_ign_pct + pen);
            }
            break;
        case SH_EK_BOSS_BLADE:
            if (reg && reg->p[0] > 1.0) hc->amount *= reg->p[0];
            break;
        case SH_EK_BOSS_LION:
            if (ext->flags & SH_EEXT_FLAG_WAND_ARMED) hc->dmg_type = SH_DMG_ARTS;
            break;
        case SH_EK_REG_CHGHMR:
            if ((ext->flags & SH_EEXT_FLAG_POWER_READY) && !is_silenced(b, e)) {
                ext->flags &= ~SH_EEXT_FLAG_POWER_READY;
                hc->amount *= 2.5 * (1.0 + 0.8);
            }
            break;
        case SH_EK_REG_MTRBTY:
            if (!(ext->flags & SH_EEXT_FLAG_FIRST_DONE)) {
                ext->flags |= SH_EEXT_FLAG_FIRST_DONE;
                hc->mul *= enemy_bb(ctx, e, "shotbuff.attack@headshot_atk_scale", 1.5);
            }
            break;
        case SH_EK_REG_ACCRIT:
            if (t && tslot >= 0 && tslot < 64) {
                uint64_t bit = UINT64_C(1) << (unsigned int)tslot;
                /* Use i[0]/i[1] as 64-bit seen mask so ext->flags stays clean */
                uint64_t seen = ((uint64_t)(uint32_t)ext->i[0]) | (((uint64_t)(uint32_t)ext->i[1]) << 32);
                if (!(seen & bit)) {
                    seen |= bit;
                    ext->i[0] = (int32_t)(uint32_t)(seen & 0xFFFFFFFFu);
                    ext->i[1] = (int32_t)(uint32_t)(seen >> 32);
                    hc->mul *= enemy_bb(ctx, e, "CriticalHit.damage_scale", 2.0);
                    double dur = enemy_bb(ctx, e, "CriticalHit.duration", 5.0);
                    if (dur > 0.0) {
                        add_simple_buff(b, t, sh_key_hash("reg:crit"), dur, false, true,
                                        SH_FLAG_HEAL_FREE | SH_FLAG_NO_HEAL, 0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
                    }
                }
            }
            break;
        case SH_EK_REG_DFELLO:
            if (t) {
                int32_t blk_n = t->blocking_count;
                double ratio = enemy_bb(ctx, e, "DamageUp.scale_ratio", 0.2);
                double add = enemy_bb(ctx, e, "DamageUp.add_on", 1.0);
                hc->amount *= fabs((double)blk_n * ratio + add);
            }
            break;
        case SH_EK_REGBOSS_GEAR:
            if (!(ext->flags & SH_EEXT_FLAG_FIRST_DONE)) {
                ext->flags |= SH_EEXT_FLAG_FIRST_DONE;
                hc->mul *= enemy_bb(ctx, e, "FirstAtkDouble.damage_scale", 2.0);
            }
            break;
        case SH_EK_REGBOSS_EEL:
            if (ext->i[0] != 0) {
                ext->i[0] = 0;
                hc->mul *= (ext->flags & SH_EEXT_FLAG_HIDDEN_VARIANT) ? 1.75 : 1.5;
            }
            if ((ext->flags & SH_EEXT_FLAG_HIDDEN_VARIANT) && t) {
                /* Stacking ATK bonus on same target up to 5 stacks */
                if (ext->i[1] == tslot) {
                    if (ext->i[2] < 5) ext->i[2]++;
                } else {
                    ext->i[1] = tslot;
                    ext->i[2] = 1;
                }
                hc->mul *= 1.0 + 0.2 * (double)ext->i[2];
                ext->i[3] = ext->i[2]; /* pending chain stacks */
            }
            break;
        default:
            break;
    }
}

/* SH_HOOK_HIT prio -400: Chalice damage sharing */
static _Thread_local bool tls_in_chalice_share = false;
static void hook_chalice_share(ShBattle *b, ShHookCtx *hc, void *user_ctx) {
    ShEnemyFullCtx *ctx = (ShEnemyFullCtx *)user_ctx;
    if (!ctx || !b || !hc || hc->cancel || ctx->chalice_count <= 0) return;
    if (tls_in_chalice_share) return;
    if (hc->dmg_type == SH_DMG_ELEMENTAL) return;
    int32_t tslot = hc->target_slot;
    if (!valid_slot(b, tslot)) return;
    ShUnit *t = &b->units[tslot];
    if (t->side != SH_SIDE_ENEMY || sh_unit_is_flying_fast(b, t)) return;

    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t os = b->enemy_slots[i];
        if (os == tslot) continue;
        ShUnit *o = &b->units[os];
        if (!o->alive) continue;
        ShEnemyExtState *ox = sh_enemies_full_get_ext(ctx, b, os);
        if (!ox || ox->kind != SH_EK_CHALICE) continue;
        double r = (ox->f[0] > 0.0) ? ox->f[0] : 1.7;
        double share = (ox->f[1] > 0.0) ? ox->f[1] : 0.05;
        if (dist_pts(o->x, o->y, t->x, t->y) > r + 1e-9) continue;
        double kept = hc->amount * share;
        double part = hc->amount - kept;
        hc->amount = kept;
        ctx->chalice_shares++;
        /* Prevent recursive chalice-to-chalice ping-pong without mutating chalice_count */
        tls_in_chalice_share = true;
        sh_deal_damage(b, hc->source_slot, os, part, SH_DMG_TRUE, 1.0, 0.0, 0.0, 0.0, 0.0, true);
        tls_in_chalice_share = false;
        break;
    }
}

/* SH_HOOK_HIT prio -500: Incoming enemy defenses, barriers, reflection, frontGuard, DR */
static void hook_hit_in(ShBattle *b, ShHookCtx *hc, void *user_ctx) {
    ShEnemyFullCtx *ctx = (ShEnemyFullCtx *)user_ctx;
    if (!ctx || !b || !hc || hc->cancel) return;
    int32_t tslot = hc->target_slot;
    if (!valid_slot(b, tslot) || b->units[tslot].side != SH_SIDE_ENEMY) return;
    ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, tslot);
    if (!ext) return;
    ShUnit *e = &b->units[tslot];
    int32_t sslot = (hc->source_slot >= 0) ? hc->source_slot : hc->credit_slot;
    ShUnit *src = valid_slot(b, sslot) ? &b->units[sslot] : NULL;
    const ShEnemyRegEntry *reg = ext_reg(ext);

    /* Arts barrier absorption (Mousek / Mdrock / Spring Arts) */
    if (ext->arts_barrier > 1e-6 && hc->dmg_type == SH_DMG_ARTS) {
        double take = (ext->arts_barrier < hc->amount) ? ext->arts_barrier : hc->amount;
        ext->arts_barrier -= take;
        hc->amount -= take;
        if (ext->arts_barrier <= 1e-6) {
            ext->arts_barrier = 0.0;
            if (ext->kind == SH_EK_MOUSEK) remove_buff_by_key(b, e, sh_key_hash("ab:sandDef"));
            else if (ext->kind == SH_EK_MDROCK) remove_buff_by_key(b, e, sh_key_hash("ab:rockPower"));
            else if (ext->kind == SH_EK_BOSS_SPRING_ARTS && ext->spring_up) {
                boss_spring_drop(ctx, b, tslot, ext);
            }
        }
    }

    switch ((ShEnemyHandlerKind)ext->kind) {
        case SH_EK_CRSHD:
        case SH_EK_YUANZAI: {
            if (src && src->side == SH_SIDE_ALLY && (hc->dmg_type == SH_DMG_PHYS || hc->dmg_type == SH_DMG_ARTS)) {
                double cut = enemy_bb(ctx, e, ext->kind == SH_EK_CRSHD ? "weakness.damage_resistance" : "Weakness.damage_resistance", 0.8);
                if ((src->x - e->x) * (double)ext->facing > 1e-6) {
                    hc->mul *= (1.0 - cut > 0.0) ? (1.0 - cut) : 0.0;
                }
            }
            break;
        }
        case SH_EK_MPPLAI: {
            if (ext->phase >= 2) break;
            if (ext->phase == 0 && src && src->side == SH_SIDE_ALLY) {
                if (hc->dmg_type == SH_DMG_PHYS) {
                    ext->phys_hits++;
                    int32_t need = (int32_t)enemy_bb(ctx, e, "Passive.phy_max_count", 4.0);
                    if (ext->phys_hits >= need) {
                        ext->phase = 1; ext->i[0] = 1; /* fuchou */
                        add_simple_buff(b, e, sh_key_hash("ab:change"), SH_EF_TRANSLATOR_CHANGE, true, false,
                                        SH_FLAG_NO_MOVE, 0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
                        sh_enemies_full_set_form(ctx, b, tslot, SH_EFORM_TRANSLATOR_FUCHOU);
                        ShEnemyDelayed *d = alloc_delayed(ctx);
                        if (d) { d->kind = SH_EDELAY_TRANSLATOR_FINISH; d->src_slot = tslot; d->src_id = e->id; d->due = b->time + SH_EF_TRANSLATOR_CHANGE; }
                    }
                } else if (hc->dmg_type == SH_DMG_ARTS) {
                    ext->arts_hits++;
                    int32_t need = (int32_t)enemy_bb(ctx, e, "Passive.magic_max_count", 4.0);
                    if (ext->arts_hits >= need) {
                        ext->phase = 1; ext->i[0] = 2; /* shushi */
                        add_simple_buff(b, e, sh_key_hash("ab:change"), SH_EF_TRANSLATOR_CHANGE, true, false,
                                        SH_FLAG_NO_MOVE, 0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
                        sh_enemies_full_set_form(ctx, b, tslot, SH_EFORM_TRANSLATOR_SHUSHI);
                        ShEnemyDelayed *d = alloc_delayed(ctx);
                        if (d) { d->kind = SH_EDELAY_TRANSLATOR_FINISH; d->src_slot = tslot; d->src_id = e->id; d->due = b->time + SH_EF_TRANSLATOR_CHANGE; }
                    }
                }
            }
            hc->cancel = true;
            break;
        }
        case SH_EK_BOSS_GUN:
            if (ext->flags & SH_EEXT_FLAG_HIDDEN_VARIANT) {
                bool comp = false;
                for (int32_t i = 0; i < b->enemy_count; i++) {
                    int32_t os = b->enemy_slots[i];
                    if (os == tslot || !b->units[os].alive) continue;
                    ShEnemyExtState *ox = sh_enemies_full_get_ext(ctx, b, os);
                    if (ox && (ox->kind == SH_EK_BOSS_GUN || is_spring_kind(ox->kind))) { comp = true; break; }
                }
                if (comp && (hc->dmg_type == SH_DMG_PHYS || hc->dmg_type == SH_DMG_ARTS)) {
                    hc->mul *= enemy_bb(ctx, e, "4.damage_scale", 0.2);
                }
            }
            break;
        case SH_EK_BOSS_SPRING_ARTS:
            if (ext->spring_up && hc->dmg_type == SH_DMG_PHYS) {
                hc->mul *= enemy_bb(ctx, e, "1.damage_scale", 0.1);
                if (src && src->alive && src->side == SH_SIDE_ALLY) {
                    ctx->reflection_counters++;
                    double atk = sh_unit_stats_fast(b, e)->atk;
                    double c_dmg = atk * enemy_bb(ctx, e, "1.atk_scale", 0.2);
                    double dealt = hurt_ally(b, -1, sslot, c_dmg, SH_DMG_PHYS, true);
                    if (dealt > 0.0 && src->alive) {
                        elem_ally(ctx, b, tslot, sslot, SH_ELEM_EROSION,
                                  atk * enemy_bb(ctx, e, "1.ep_damage_ratio", 0.05));
                    }
                }
            }
            break;
        case SH_EK_BOSS_SPRING_ELEM:
            if (ext->spring_up && (hc->dmg_type == SH_DMG_PHYS || hc->dmg_type == SH_DMG_ARTS)) {
                hc->mul *= enemy_bb(ctx, e, "1.damage_scale", 0.1);
            }
            break;
        case SH_EK_BOSS_SPRING_HITS:
            if (ext->spring_up && ext->shield_hits > 0 && hc->dmg_type != SH_DMG_ELEMENTAL) {
                ext->shield_hits--;
                hc->amount = 0.0;
                hc->cancel = true;
                if (ext->shield_hits <= 0) boss_spring_drop(ctx, b, tslot, ext);
            }
            break;
        case SH_EK_BOSS_LION:
            if (ext->vest_cut > 0.0 && src) {
                int32_t idx = sh_unit_find_buff(b, e, sh_key_hash("boss:vest"));
                if (idx >= 0 && b->buff_pool && b->buff_pool[e->buff_ids[idx]].shield > 0.0) {
                    double side = (src->x > e->x + 1e-6) ? 1.0 : ((src->x < e->x - 1e-6) ? -1.0 : 0.0);
                    if (side == ext->vest_side) hc->mul *= (1.0 - ext->vest_cut);
                }
            }
            break;
        case SH_EK_REG_BDGUAD:
            if (e->blocked_by < 0 && (hc->dmg_type == SH_DMG_PHYS || hc->dmg_type == SH_DMG_ARTS)) {
                hc->mul *= (1.0 - enemy_bb(ctx, e, "DmgResist.damage_resistance", 0.4));
            }
            break;
        case SH_EK_REGBOSS_MECH:
            if (src) {
                double side = (src->x > e->x + 1e-6) ? 1.0 : ((src->x < e->x - 1e-6) ? -1.0 : 0.0);
                if (side != 0.0) {
                    for (int32_t i = 0; i < b->enemy_count; i++) {
                        int32_t os = b->enemy_slots[i];
                        ShEnemyExtState *ox = sh_enemies_full_get_ext(ctx, b, os);
                        if (ox && ox->kind == SH_EK_REGBOSS_ARMOR && ox->link_id == e->id && b->units[os].alive) {
                            double aside = (b->units[os].x > e->x) ? 1.0 : -1.0;
                            if (aside == side) { hc->mul *= 0.5; break; }
                        }
                    }
                }
            }
            break;
        case SH_EK_REGBOSS_BEAST: {
            const ShUnitStats *es = sh_unit_stats_fast(b, e);
            bool stopped = (e->blocked_by >= 0) || ((es->flags & SH_FLAG_NO_MOVE) != 0u);
            double dr = stopped ? (reg ? reg->p[0] : 0.35) : (reg ? reg->p[1] : 0.9);
            hc->mul *= (1.0 - dr);
            break;
        }
        default:
            break;
    }

    /* Hit-count HP clamping (SH_FLAG_HIT_COUNT / SH_FLAG_HIT_COUNT_ARTS):
     * set pre-mitigation hit to 1.0 (and cancel non-arts/true on HIT_COUNT_ARTS);
     * sh_deal_damage() also clamps post-mitigation dmg to 1.0 so DEF/RES cannot reduce it to 0.05. */
    {
        const ShUnitStats *es = sh_unit_stats_fast(b, e);
        if (es->flags & SH_FLAG_HIT_COUNT_ARTS) {
            if (hc->dmg_type != SH_DMG_ARTS && hc->dmg_type != SH_DMG_TRUE) {
                hc->cancel = true;
                hc->amount = 0.0;
                return;
            }
            hc->amount = 1.0;
            hc->mul = 1.0;
        } else if (es->flags & SH_FLAG_HIT_COUNT) {
            hc->amount = 1.0;
            hc->mul = 1.0;
        }
    }

    /* Official single-hit boss damage cap (300,000) */
    if (e->is_boss && hc->amount * hc->mul >= SH_EF_BOSS_HIT_LIMIT) {
        hc->cancel = true;
        hc->amount = 0.0;
    }
}

static void handle_enemy_taken(ShEnemyFullCtx *ctx, ShBattle *b, int32_t tslot,
                               ShEnemyExtState *ext, int32_t sslot, double amount, ShDmgType dtype) {
    ShUnit *e = &b->units[tslot];
    ShUnit *src = valid_slot(b, sslot) ? &b->units[sslot] : NULL;
    const ShEnemyRegEntry *reg = ext_reg(ext);

    switch ((ShEnemyHandlerKind)ext->kind) {
        case SH_EK_DUCK_RUN: {
            if (!(ext->flags & SH_EEXT_FLAG_FIRST_DONE) && amount > 0.0) {
                ext->flags |= SH_EEXT_FLAG_FIRST_DONE;
                double v = enemy_bb(ctx, e, "run.attack@move_speed", reg ? reg->p[0] : 4.0);
                double mul_v[SH_MUL_COUNT] = {0};
                mul_v[SH_MUL_MOVE] = 1.0 + v;
                add_simple_buff(b, e, sh_key_hash("ab:duckRun"), INFINITY, true, false, 0,
                                0, NULL, (1u << SH_MUL_MOVE), mul_v, SH_REFRESH_REPLACE, 1);
            }
            break;
        }
        case SH_EK_NUCLEUS: {
            if (!(ext->flags & SH_EEXT_FLAG_COMBAT_ON) && amount > 0.0) {
                ext->flags |= SH_EEXT_FLAG_COMBAT_ON;
                double mul_v[SH_MUL_COUNT] = {0};
                mul_v[SH_MUL_MOVE] = enemy_bb(ctx, e, "0.move_speed", 4.0);
                add_simple_buff(b, e, sh_key_hash("ab:combat"), INFINITY, true, true, 0,
                                0, NULL, (1u << SH_MUL_MOVE), mul_v, SH_REFRESH_REPLACE, 1);
            }
            break;
        }
        case SH_EK_SELF_FEAR:
        case SH_EK_STEAL_AMMO:
        case SH_EK_ROAR: {
            if (!(ext->flags & SH_EEXT_FLAG_LOW_HP_DONE) && unit_hp_ratio(b, e) < 0.5) {
                ext->flags |= SH_EEXT_FLAG_LOW_HP_DONE;
                double fdur = enemy_bb(ctx, e, "SelfFear.fear", 5.0);
                double ms = enemy_bb(ctx, e, "SelfFear.move_speed", 1.5);
                double sd = enemy_bb(ctx, e, "SelfFear.speed_duration", 5.0);
                if (fdur > 0.0) sh_unit_apply_status(b, e, SH_STATUS_FEAR, fdur, 0.0, tslot);
                if (ms > 0.0 && sd > 0.0) {
                    double mul_v[SH_MUL_COUNT] = {0};
                    mul_v[SH_MUL_MOVE] = ms;
                    add_simple_buff(b, e, sh_key_hash("ab:fearRun"), sd, false, false, SH_FLAG_UNBLOCKABLE,
                                    0, NULL, (1u << SH_MUL_MOVE), mul_v, SH_REFRESH_REPLACE, 1);
                }
            }
            break;
        }
        case SH_EK_DEF_DECAY: {
            int32_t max_s = (int32_t)enemy_bb(ctx, e, "def_reduce.max_stack_cnt", reg ? reg->p[0] : 80.0);
            double d_tot = enemy_bb(ctx, e, "def_reduce.def", reg ? reg->p[1] : -4000.0);
            double r_tot = enemy_bb(ctx, e, "def_reduce.magic_resistance", reg ? reg->p[2] : -160.0);
            if (max_s > 0) {
                double add_v[SH_ADD_COUNT] = {0};
                add_v[SH_ADD_DEF_FLAT] = d_tot / (double)max_s;
                add_v[SH_ADD_RES_FLAT] = r_tot / (double)max_s;
                add_simple_buff(b, e, sh_key_hash("ab:defDecay"), INFINITY, true, false, 0,
                                (1u << SH_ADD_DEF_FLAT) | (1u << SH_ADD_RES_FLAT), add_v,
                                0, NULL, SH_REFRESH_STACK, max_s);
            }
            break;
        }
        case SH_EK_EXPOSE_ON_HIT:
            if (!is_silenced(b, e) && src && src->side == SH_SIDE_ALLY && src->kind != SH_KIND_DEVICE) {
                sh_enemies_full_expose(b, sslot, enemy_bb(ctx, e, "Expose.weak[limit]", 5.0),
                                       enemy_bb(ctx, e, "Expose.damage_scale", 1.2));
            }
            break;
        case SH_EK_REVENG:
        case SH_EK_SKULSR:
        case SH_EK_REID:
        case SH_EK_POMPEII:
        case SH_EK_MOUSEK: {
            if (ext->flags & SH_EEXT_FLAG_LOW_HP_DONE) break;
            if (unit_hp_ratio(b, e) >= 0.5) break;
            ext->flags |= SH_EEXT_FLAG_LOW_HP_DONE;
            double add_v[SH_ADD_COUNT] = {0};
            double mul_v[SH_MUL_COUNT] = {0};
            uint32_t am = 0, mm = 0;
            if (ext->kind == SH_EK_POMPEII) { am = (1u << SH_ADD_ASPD); add_v[SH_ADD_ASPD] = 40.0; }
            else if (ext->kind == SH_EK_MOUSEK) { mm = (1u << SH_MUL_DMG_DEALT); mul_v[SH_MUL_DMG_DEALT] = 1.5; }
            else {
                am = (1u << SH_ADD_ATK_PCT);
                add_v[SH_ADD_ATK_PCT] = (ext->kind == SH_EK_REID) ? 1.8 : ((ext->kind == SH_EK_SKULSR) ? 0.5 : 1.0);
            }
            add_simple_buff(b, e, sh_key_hash("ab:lowhp"), INFINITY, true, true, 0,
                            am, add_v, mm, mul_v, SH_REFRESH_REPLACE, 1);
            break;
        }
        case SH_EK_CSDCR: {
            ext->hit_count++;
            int32_t need = (int32_t)enemy_bb(ctx, e, "AttackSpeedUp.stack_cnt", 20.0);
            if (ext->hit_count >= need && need > 0) {
                ext->hit_count = 0;
                double dur = enemy_bb(ctx, e, "AttackSpeedUp.duration", 10.0);
                double aspd = enemy_bb(ctx, e, "AttackSpeedUp.attack_speed", 100.0);
                double add_v[SH_ADD_COUNT] = {0};
                add_v[SH_ADD_ASPD] = aspd;
                for (int32_t i = 0; i < b->enemy_count; i++) {
                    ShUnit *o = &b->units[b->enemy_slots[i]];
                    if (o->alive) {
                        add_simple_buff(b, o, sh_key_hash("ab:songOfWar"), dur, false, true, 0,
                                        (1u << SH_ADD_ASPD), add_v, 0, NULL, SH_REFRESH_EXTEND, 1);
                    }
                }
            }
            break;
        }
        case SH_EK_PARROT: {
            if (!(ext->flags & SH_EEXT_FLAG_FIRST_DONE) && !(ext->flags & SH_EEXT_FLAG_GROUNDED)) {
                ext->flags |= SH_EEXT_FLAG_FIRST_DONE;
                double dur = enemy_bb(ctx, e, "M0SpeedUp.duration", 5.0);
                double ms = enemy_bb(ctx, e, "M0SpeedUp.move_speed", 3.0);
                double mul_v[SH_MUL_COUNT] = {0};
                mul_v[SH_MUL_MOVE] = ms;
                add_simple_buff(b, e, sh_key_hash("ab:parrotRun"), dur, false, false, 0,
                                0, NULL, (1u << SH_MUL_MOVE), mul_v, SH_REFRESH_REPLACE, 1);
            }
            break;
        }
        case SH_EK_BLKSWB: {
            if (ext->phase < 2) break;
            double ratio = 0.25;
            double hr = unit_hp_ratio(b, e);
            if (ext->f[4] <= 0.0) ext->f[4] = 1.0;
            int32_t guard = 0;
            while (e->alive && hr <= ext->f[4] - ratio + 1e-9 && ext->f[4] - ratio > 1e-9 && guard++ < 4) {
                ext->f[4] -= ratio;
                int32_t area[SH_MAX_ALLIES];
                int32_t na = collect_area_allies(b, e, e->x, e->y, 2.8, false, area, SH_MAX_ALLIES);
                for (int32_t i = 0; i < na; i++) {
                    ShUnit *u = &b->units[area[i]];
                    if (u->ally_idx >= 0 && b->ally_ranges) {
                        ShSkill *sk = &b->ally_ranges[u->ally_idx].skill;
                        if (sk->enabled && !sk->active && sk->sp_cost > 0.0) sk->sp = 0.0;
                    }
                    sh_unit_apply_status(b, u, SH_STATUS_DISARM, 10.0, 0.0, tslot);
                }
            }
            break;
        }
        case SH_EK_BOSS_BLADE: {
            if (amount > 0.0) {
                int32_t leader = find_nearest_enemy_kind(b, tslot, ctx, SH_EK_BOSS_HELM);
                if (leader >= 0) {
                    sh_deal_hp_lose(b, sslot, leader, amount * SH_EF_PART_TRANSFER);
                    ctx->boss_part_transfers++;
                    ctx->boss_part_transfer_total += amount * SH_EF_PART_TRANSFER;
                }
            }
            if (ext->phase == 1 && e->alive) {
                ext->hit_count++;
                int32_t need = (int32_t)enemy_bb(ctx, e, "max_hit_cnt", 15.0);
                if (ext->hit_count >= need) {
                    /* Shot down (瘫痪) */
                    ext->phase = 2;
                    e->motion = SH_MOTION_GROUND;
                    double stun = enemy_bb(ctx, e, "stun", 10.0);
                    sh_unit_apply_status_ex(b, e, SH_STATUS_STUN, stun, 0.0, -1, true, false);
                    double mul_v[SH_MUL_COUNT] = {0};
                    mul_v[SH_MUL_DMG_TAKEN] = enemy_bb(ctx, e, "damage_scale", 1.3);
                    add_simple_buff(b, e, sh_key_hash("boss:downed"), stun, false, true, 0,
                                    0, NULL, (1u << SH_MUL_DMG_TAKEN), mul_v, SH_REFRESH_REPLACE, 1);
                    sh_enemies_full_set_form(ctx, b, tslot, SH_EFORM_SHOT_DOWN);
                    ShEnemyDelayed *d = alloc_delayed(ctx);
                    if (d) { d->kind = SH_EDELAY_BLADE_REPLACE; d->src_slot = tslot; d->src_id = e->id; d->due = b->time + stun; }
                }
            }
            break;
        }
        case SH_EK_BOSS_SPRING_ARTS:
        case SH_EK_BOSS_SPRING_ELEM:
        case SH_EK_BOSS_SPRING_HITS: {
            if (ext->kind == SH_EK_BOSS_SPRING_ARTS && ext->spring_up) {
                int32_t sidx = sh_unit_find_buff(b, e, sh_key_hash("boss:springShield"));
                if (sidx < 0 || !b->buff_pool || b->buff_pool[e->buff_ids[sidx]].shield <= 1e-6) {
                    boss_spring_drop(ctx, b, tslot, ext);
                }
            }
            if (amount > 0.0) {
                int32_t gun_slot = find_nearest_enemy_kind(b, tslot, ctx, SH_EK_BOSS_GUN);
                if (gun_slot >= 0) {
                    sh_deal_hp_lose(b, sslot, gun_slot, amount * SH_EF_PART_TRANSFER);
                    ctx->boss_part_transfers++;
                    ctx->boss_part_transfer_total += amount * SH_EF_PART_TRANSFER;
                }
                int32_t others[8];
                int32_t on = 0;
                for (int32_t i = 0; i < b->enemy_count && on < 8; i++) {
                    int32_t os = b->enemy_slots[i];
                    if (os == tslot || !b->units[os].alive) continue;
                    ShEnemyExtState *ox = sh_enemies_full_get_ext(ctx, b, os);
                    if (ox && is_spring_kind(ox->kind)) others[on++] = os;
                }
                for (int32_t i = 0; i < on; i++) {
                    sh_deal_hp_lose(b, sslot, others[i], (amount * SH_EF_PART_TRANSFER) / (double)on);
                    ShEnemyExtState *ox = sh_enemies_full_get_ext(ctx, b, others[i]);
                    if (ox) ox->last_hp = b->units[others[i]].hp;
                }
            }
            break;
        }
        case SH_EK_BOSS_ECHO:
            if (src && src->side == SH_SIDE_ALLY) echo_on_hit(ctx, b, tslot);
            break;
        case SH_EK_REG_SPNSHD:
            if (src && src->side == SH_SIDE_ALLY && area_selectable(b, e, src)) {
                double add_v[SH_ADD_COUNT] = {0};
                add_v[SH_ADD_ASPD] = -40.0;
                add_simple_buff(b, src, sh_key_hash("reg:spnshdSlow"), 5.0, false, true, 0,
                                (1u << SH_ADD_ASPD), add_v, 0, NULL, SH_REFRESH_KEEP, 1);
            }
            break;
        case SH_EK_REG_BOOMER:
            if (ext->phase == 0 && e->alive && e->hp > 0.0 && !is_silenced(b, e) && e->blocked_by < 0) {
                ext->phase = 1;
                add_simple_buff(b, e, sh_key_hash("reg:boomerBomb"), 1.467, false, false,
                                SH_FLAG_UNBLOCKABLE | SH_FLAG_DISARM | SH_FLAG_NO_MOVE,
                                0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
                static const double DIRS[4][2] = { {0, 1}, {1, 0}, {0, -1}, {-1, 0} };
                double dmg = sh_unit_stats_fast(b, e)->atk * 2.0;
                for (int32_t d = 0; d < 4; d++) {
                    int32_t best = -1;
                    double bd = INFINITY;
                    for (int32_t i = 0; i < b->ally_count; i++) {
                        int32_t as = b->ally_slots[i];
                        ShUnit *u = &b->units[as];
                        if (!can_target_ally(b, e, u, true)) continue;
                        double along = (DIRS[d][0] != 0.0) ? (u->x - e->x) * DIRS[d][0] : (u->y - e->y) * DIRS[d][1];
                        double off = (DIRS[d][0] != 0.0) ? fabs(u->y - e->y) : fabs(u->x - e->x);
                        if (off < 0.5 && along >= -SH_ALLY_COLLIDER_RADIUS && along < bd) { bd = along; best = as; }
                    }
                    if (best >= 0) {
                        int32_t area[SH_MAX_ALLIES];
                        int32_t na = collect_area_allies(b, e, b->units[best].x, b->units[best].y, 1.1, false, area, SH_MAX_ALLIES);
                        for (int32_t j = 0; j < na; j++) hurt_ally(b, tslot, area[j], dmg, SH_DMG_PHYS, false);
                    }
                }
                ShEnemyDelayed *dl = alloc_delayed(ctx);
                if (dl) { dl->kind = SH_EDELAY_BOOMER_LIGHT; dl->src_slot = tslot; dl->src_id = e->id; dl->due = b->time + 1.467; }
            }
            break;
        case SH_EK_REG_DSDIVI:
            if (!(ext->flags & SH_EEXT_FLAG_FIRST_DONE) && !(ext->flags & SH_EEXT_FLAG_SPLIT_CHILD) &&
                e->alive && e->hp > 0.0 && !is_silenced(b, e) && unit_hp_ratio(b, e) < 0.5) {
                ext->flags |= SH_EEXT_FLAG_FIRST_DONE;
                double ox = sh_rng_range(&b->rng, -0.3, 0.3);
                double oy = sh_rng_range(&b->rng, -0.3, 0.3);
                double hr = unit_hp_ratio(b, e);
                spawn_child_enemy(ctx, b, e, ext->enemy_key, (double)iround_coord(e->x) + ox,
                                  (double)iround_coord(e->y) + oy, false, false, 1.0, 0.0,
                                  SH_EEXT_FLAG_SPLIT_CHILD, -1, 0, hr, 0.0);
            }
            break;
        case SH_EK_REG_ACREFM:
            if (!is_silenced(b, e) && dtype == SH_DMG_ARTS && src && src->alive) {
                double add_v[SH_ADD_COUNT] = {0};
                add_v[SH_ADD_ASPD] = -50.0;
                add_simple_buff(b, src, sh_key_hash("reg:refslow"), 3.0, false, true, 0,
                                (1u << SH_ADD_ASPD), add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
            }
            break;
        case SH_EK_REGBOSS_ARMOR:
            if ((ext->flags & SH_EEXT_FLAG_ARMOR_LAUNCHED) && amount > 0.0) {
                ext->f[2] += amount; /* dmgAcc */
                int32_t room = 5 - ext->i[2];
                double dir = (ext->i[0] == -1) ? -1.0 : 1.0;
                while (room > 0 && ext->f[2] + 1e-9 >= 500.0) {
                    ext->f[2] -= 500.0;
                    ext->i[2]++;
                    room--;
                    ext->f[3] -= dir * 0.05; /* pending drift */
                }
            }
            break;
        case SH_EK_REGBOSS_SPIDER: {
            double prob = (ext->flags & SH_EEXT_FLAG_HIDDEN_VARIANT) ? 0.8 : 0.5;
            int32_t steps = (int32_t)floor((1.0 - unit_hp_ratio(b, e)) / 0.25 + 1e-9);
            if (steps > 0) {
                double add_v[SH_ADD_COUNT] = {0};
                add_v[SH_ADD_DODGE_PHYS] = prob;
                add_v[SH_ADD_DODGE_ARTS] = prob;
                add_simple_buff(b, e, sh_key_hash("reg:evade"), 15.0, false, true, 0,
                                (1u << SH_ADD_DODGE_PHYS) | (1u << SH_ADD_DODGE_ARTS), add_v,
                                0, NULL, SH_REFRESH_REPLACE, 1);
            }
            break;
        }
        default:
            break;
    }
}

static void handle_enemy_dealt(ShEnemyFullCtx *ctx, ShBattle *b, int32_t sslot,
                               ShEnemyExtState *ext, int32_t tslot, double amount, ShDmgType dtype) {
    if (!valid_slot(b, tslot)) return;
    ShUnit *e = &b->units[sslot];
    ShUnit *t = &b->units[tslot];
    const ShUnitStats *es = sh_unit_stats_fast(b, e);
    const ShEnemyRegEntry *reg = ext_reg(ext);

    switch ((ShEnemyHandlerKind)ext->kind) {
        case SH_EK_STEALTH_STUN:
            if (t->alive) sh_unit_apply_status(b, t, SH_STATUS_STUN, reg ? reg->p[0] : 4.0, 0.0, sslot);
            break;
        case SH_EK_EP_NEURAL:
            elem_ally(ctx, b, sslot, tslot, SH_ELEM_NEURAL, es->atk * (reg ? reg->p[0] : 0.25));
            break;
        case SH_EK_EP_BURN:
            elem_ally(ctx, b, sslot, tslot, SH_ELEM_BURN, es->atk * (reg ? reg->p[0] : 0.3));
            break;
        case SH_EK_EP_EROSION:
        case SH_EK_TIDMAG:
        case SH_EK_MAGMOT:
        case SH_EK_SYUFO:
        case SH_EK_MLASRT:
            elem_ally(ctx, b, sslot, tslot, SH_ELEM_EROSION, es->atk * (reg ? reg->p[0] : 0.35));
            break;
        case SH_EK_EP_APOPTOSIS:
        case SH_EK_DEATH_EYE:
            elem_ally(ctx, b, sslot, tslot, SH_ELEM_APOPTOSIS, es->atk * (reg ? reg->p[0] : 0.25));
            break;
        case SH_EK_FLAME_VINE:
            if (ext->i[0] == 1) {
                ext->i[0] = 0;
                int32_t area[SH_MAX_ALLIES];
                int32_t na = collect_area_allies_tiles(b, e, t->tile_r, t->tile_c, true, 1, false, area, SH_MAX_ALLIES);
                elem_ally(ctx, b, sslot, tslot, SH_ELEM_BURN, es->atk * 0.25);
                for (int32_t i = 0; i < na; i++) {
                    if (area[i] != tslot) {
                        hurt_ally(b, sslot, area[i], es->atk, SH_DMG_ARTS, false);
                        elem_ally(ctx, b, sslot, area[i], SH_ELEM_BURN, es->atk * 0.25);
                    }
                }
                remove_buff_by_key(b, e, sh_key_hash("ab:pow"));
            } else {
                elem_ally(ctx, b, sslot, tslot, SH_ELEM_BURN, es->atk * 0.2);
            }
            break;
        case SH_EK_BLEED: {
            double dmg = enemy_bb(ctx, e, "Bleeding.attack@bleeding_damage", reg ? reg->p[0] : 100.0);
            double dur = enemy_bb(ctx, e, "Bleeding.attack@duration", reg ? reg->p[1] : 10.0);
            if (dmg > 0.0 && dur > 0.0 && t->alive) {
                add_simple_buff(b, t, sh_key_hash("ab:bleed"), dur, false, true, 0, 0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
                ShEnemyAllyDot *d = find_or_alloc_dot(ctx, tslot, t->deploy_seq,
                                                      SH_EDOT_BLEED, sh_key_hash("ab:bleed"));
                if (d) {
                    d->src_slot = sslot; d->src_id = e->id;
                    d->dmg_type = SH_DMG_ARTS; d->time_left = dur;
                    d->interval = 1.0; d->acc = 0.0; d->amount = dmg;
                }
            }
            break;
        }
        case SH_EK_UACANN:
            add_damage_zone(ctx, sslot, e->id, t->x, t->y, 1.5, 3.0, 1.0, 150.0, SH_DMG_ARTS, -1, 0.0, true);
            break;
        case SH_EK_RUSH_LANCER:
            if (ext->i[0] != 0) {
                double rush_dmg = es->move_speed * enemy_bb(ctx, e, "firstattack.atk_scale", 600.0);
                ext->i[0] = 0; ext->i[1] = 0;
                remove_buff_by_key(b, e, sh_key_hash("ab:rush"));
                if (t->alive && rush_dmg > 0.0) hurt_ally(b, sslot, tslot, rush_dmg, SH_DMG_PHYS, false);
            }
            break;
        case SH_EK_FIRST_AOE:
            if (!(ext->flags & SH_EEXT_FLAG_FIRST_DONE)) {
                ext->flags |= SH_EEXT_FLAG_FIRST_DONE;
                double dmg = es->atk * enemy_bb(ctx, e, "AOEAttack.atk_scale", 1.5);
                for (int32_t i = 0; i < b->ally_count; i++) {
                    int32_t as = b->ally_slots[i];
                    if (as != tslot && b->units[as].alive && dist_pts(b->units[as].x, b->units[as].y, t->x, t->y) <= 1.0 + 1e-9) {
                        hurt_ally(b, sslot, as, dmg, SH_DMG_PHYS, true);
                    }
                }
            }
            break;
        case SH_EK_CSDCR:
        case SH_EK_CRHRO:
        case SH_EK_BOSS_QUINTUS:
            elem_ally(ctx, b, sslot, tslot, SH_ELEM_NEURAL, es->atk * (reg ? reg->p[0] : 0.2));
            break;
        case SH_EK_BOSS_LUCIEN:
        case SH_EK_BOSS_PHANTOM:
            elem_ally(ctx, b, sslot, tslot, SH_ELEM_NEURAL,
                      es->atk * ((b->cfg.has_shared_boss && ctx->ds != NULL) ? 0.12 : enemy_bb(ctx, e, "combat.attack@ep_damage_ratio", reg ? reg->p[2] : 0.2)));
            break;
        case SH_EK_BOSS_GUN:
            elem_ally(ctx, b, sslot, tslot, SH_ELEM_EROSION, es->atk * 0.4);
            break;
        case SH_EK_VTSK:
            if (ext->i[0] > 1) {
                int32_t m = ext->i[0];
                ext->i[0] = 0;
                for (int32_t k = 1; k < m && t->alive; k++) hurt_ally(b, sslot, tslot, es->atk, SH_DMG_PHYS, false);
            }
            break;
        case SH_EK_YMGPRC: {
            double sc = (ext->flags & SH_EEXT_FLAG_POWER_READY) ? 1.5 : 1.0;
            if (t->alive) hurt_ally(b, sslot, tslot, es->atk * sc, SH_DMG_PHYS, false);
            break;
        }
        case SH_EK_POMPEII:
            if (t->alive) {
                ShEnemyAllyDot *d = find_or_alloc_dot(ctx, tslot, t->deploy_seq,
                                                      SH_EDOT_BURN_DOT, sh_key_hash("ab:burnDot"));
                if (d) {
                    d->src_slot = sslot; d->src_id = e->id;
                    d->dmg_type = SH_DMG_ARTS; d->time_left = 10.0;
                    d->interval = 0.33; d->acc = 0.0; d->amount = 20.0;
                }
            }
            break;
        case SH_EK_SKULSR:
            if (e->blocked_by < 0 && t->alive) {
                sh_unit_apply_status(b, t, SH_STATUS_DEF_DOWN, 5.0, 0.5, sslot);
            }
            break;
        case SH_EK_SMSHA: {
            if (t->alive) sh_unit_apply_status(b, t, SH_STATUS_COLD, 4.5, 0.0, sslot);
            /* Chain up to 2 jumps (3 total) */
            int32_t seen[4] = { tslot, -1, -1, -1 };
            int32_t sn = 1;
            int32_t prev = tslot;
            for (int32_t k = 1; k < 3; k++) {
                int32_t area[SH_MAX_ALLIES];
                int32_t na = collect_area_allies(b, e, b->units[prev].x, b->units[prev].y, 1.6, false, area, SH_MAX_ALLIES);
                int32_t nx = -1;
                for (int32_t i = 0; i < na; i++) {
                    bool dup = false;
                    for (int32_t s = 0; s < sn; s++) if (seen[s] == area[i]) { dup = true; break; }
                    if (!dup) { nx = area[i]; break; }
                }
                if (nx < 0) break;
                seen[sn++] = nx;
                hurt_ally(b, sslot, nx, es->atk * sh_powi(0.85, k), SH_DMG_ARTS, false);
                if (b->units[nx].alive) sh_unit_apply_status(b, &b->units[nx], SH_STATUS_COLD, 4.5, 0.0, sslot);
                prev = nx;
            }
            break;
        }
        case SH_EK_JAKILL:
            if (ext->phase >= 2 && (ext->flags & SH_EEXT_FLAG_POWER_READY) && t->alive) {
                hurt_ally_ex(b, sslot, tslot, es->atk, SH_DMG_PHYS, 0.6, false, true);
            }
            break;
        case SH_EK_XI:
        case SH_EK_WLFMSTER:
            if (ext->phase >= 2 && t->alive) hurt_ally(b, sslot, tslot, es->atk, dtype, false);
            break;
        case SH_EK_BLKSWB:
            if (ext->phase >= 2 && t->alive) {
                double pen = (tslot == e->blocked_by) ? 0.4 : 0.0;
                hurt_ally_ex(b, sslot, tslot, es->atk, dtype, pen, false, true);
            }
            break;
        case SH_EK_BOSS_LION:
            if (ext->flags & SH_EEXT_FLAG_WAND_ARMED) {
                ext->flags &= ~SH_EEXT_FLAG_WAND_ARMED;
                if (t->alive) sh_unit_apply_status(b, t, SH_STATUS_DISARM, 3.0, 0.0, sslot);
            }
            break;
        case SH_EK_REG_LTNCLR:
            if (ext->i[0] > 0) {
                if (t->alive) sh_unit_apply_status(b, t, SH_STATUS_STUN, 10.0, 0.0, sslot);
                ext->i[0] = 0;
                remove_buff_by_key(b, e, sh_key_hash("reg:boost"));
            }
            break;
        case SH_EK_REG_MTRBTY:
            if (!(ext->flags & SH_EEXT_FLAG_COMBAT_ON)) {
                ext->flags |= SH_EEXT_FLAG_COMBAT_ON;
                if (t->alive) sh_unit_apply_status(b, t, SH_STATUS_DISARM, 15.0, 0.0, sslot);
                if (t->ally_idx >= 0 && b->ally_ranges) {
                    ShSkill *sk = &b->ally_ranges[t->ally_idx].skill;
                    if (sk->sp > 0.0) { sk->sp -= 1.0; if (sk->sp < 0.0) sk->sp = 0.0; }
                }
                if (t->kind == SH_KIND_DEVICE && t->alive) hurt_ally(b, sslot, tslot, 5000.0, SH_DMG_ARTS, false);
            }
            break;
        case SH_EK_REG_DFELLO:
            if (amount > 0.0 && e->alive) sh_heal_unit(b, sslot, sslot, amount * 2.2, true);
            break;
        case SH_EK_REG_DKMAGE: {
            elem_ally(ctx, b, sslot, tslot, SH_ELEM_APOPTOSIS, es->atk * 0.3);
            int32_t seen[8] = { tslot };
            int32_t sn = 1, prev = tslot;
            double mul = 0.85;
            for (int32_t k = 0; k < 3; k++) {
                int32_t area[SH_MAX_ALLIES];
                int32_t na = collect_area_allies(b, e, b->units[prev].x, b->units[prev].y, 1.6, false, area, SH_MAX_ALLIES);
                int32_t best = -1;
                double bd = INFINITY;
                for (int32_t i = 0; i < na; i++) {
                    bool dup = false;
                    for (int32_t s = 0; s < sn; s++) if (seen[s] == area[i]) { dup = true; break; }
                    if (dup) continue;
                    double d = dist_pts(b->units[area[i]].x, b->units[area[i]].y, b->units[prev].x, b->units[prev].y);
                    if (d < bd) { bd = d; best = area[i]; }
                }
                if (best < 0) break;
                seen[sn++] = best;
                hurt_ally(b, sslot, best, es->atk * mul, SH_DMG_ARTS, false);
                elem_ally(ctx, b, sslot, best, SH_ELEM_APOPTOSIS, es->atk * 0.3 * mul);
                mul *= 0.85;
                prev = best;
            }
            break;
        }
        case SH_EK_REG_MHBOAR:
            if (ext->i[0] != 0 && t->alive) {
                double rush_dmg = es->move_speed * 600.0;
                ext->i[0] = 0; ext->i[2] = 0;
                remove_buff_by_key(b, e, sh_key_hash("reg:boarRush"));
                hurt_ally(b, sslot, tslot, rush_dmg, SH_DMG_PHYS, false);
            }
            break;
        case SH_EK_REG_REBORN_CREATION: {
            /* Carry 补给车 apoptosis rider if buff present */
            if (sh_unit_find_buff(b, e, sh_key_hash("reg:dsuply:1")) >= 0) {
                elem_ally(ctx, b, sslot, tslot, SH_ELEM_APOPTOSIS, es->atk * ext->f[2]);
            }
            break;
        }
        case SH_EK_REGBOSS_MECH: {
            spawn_child_enemy(ctx, b, e, "enemy_9028_acfncb", t->x, t->y, false, false,
                              1.0, 0.0, 0, -1, 0, 0.0, 0.0);
            if (ext->flags & SH_EEXT_FLAG_HIDDEN_VARIANT) {
                int32_t seen[8] = { tslot };
                int32_t sn = 1, prev = tslot;
                double mul = 0.8;
                for (int32_t k = 0; k < 2; k++) {
                    int32_t area[SH_MAX_ALLIES];
                    int32_t na = collect_area_allies(b, e, b->units[prev].x, b->units[prev].y, 2.5, false, area, SH_MAX_ALLIES);
                    int32_t best = -1;
                    double bd = INFINITY;
                    for (int32_t i = 0; i < na; i++) {
                        bool dup = false;
                        for (int32_t s = 0; s < sn; s++) if (seen[s] == area[i]) { dup = true; break; }
                        if (dup) continue;
                        double d = dist_pts(b->units[area[i]].x, b->units[area[i]].y, b->units[prev].x, b->units[prev].y);
                        if (d < bd) { bd = d; best = area[i]; }
                    }
                    if (best < 0) break;
                    seen[sn++] = best;
                    hurt_ally(b, sslot, best, es->atk * mul, dtype, false);
                    mul *= 0.8;
                    prev = best;
                }
            }
            break;
        }
        case SH_EK_REGBOSS_EEL: {
            elem_ally(ctx, b, sslot, tslot, SH_ELEM_NEURAL, es->atk * 0.4);
            if ((ext->flags & SH_EEXT_FLAG_HIDDEN_VARIANT) && ext->i[3] > 0) {
                int32_t st = ext->i[3];
                ext->i[3] = 0;
                int32_t jumps = 1 + st;
                if (jumps > 8) jumps = 8;
                double charge = 1.0 + 0.2 * (double)st;
                int32_t seen[10] = { tslot };
                int32_t sn = 1, prev = tslot;
                for (int32_t k = 0; k < jumps; k++) {
                    int32_t area[SH_MAX_ALLIES];
                    int32_t na = collect_area_allies(b, e, b->units[prev].x, b->units[prev].y, 1.5, false, area, SH_MAX_ALLIES);
                    int32_t best = -1;
                    double bd = INFINITY;
                    for (int32_t i = 0; i < na; i++) {
                        bool dup = false;
                        for (int32_t s = 0; s < sn; s++) if (seen[s] == area[i]) { dup = true; break; }
                        if (dup) continue;
                        double d = dist_pts(b->units[area[i]].x, b->units[area[i]].y, b->units[prev].x, b->units[prev].y);
                        if (d < bd) { bd = d; best = area[i]; }
                    }
                    if (best < 0) break;
                    seen[sn++] = best;
                    hurt_ally(b, sslot, best, es->atk * 0.75 * charge, SH_DMG_ARTS, false);
                    elem_ally(ctx, b, sslot, best, SH_ELEM_NEURAL, es->atk * 0.4 * 0.75);
                    prev = best;
                }
            }
            break;
        }
        default:
            break;
    }
}

static void hook_damaged(ShBattle *b, ShHookCtx *hc, void *user_ctx) {
    ShEnemyFullCtx *ctx = (ShEnemyFullCtx *)user_ctx;
    if (!ctx || !b || !hc) return;
    if (hc->dmg_type == SH_DMG_ELEMENTAL) {
        if (valid_slot(b, hc->target_slot) && b->units[hc->target_slot].side == SH_SIDE_ENEMY) {
            ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, hc->target_slot);
            if (ext) ext->last_hp = b->units[hc->target_slot].hp;
        }
        return;
    }
    if (valid_slot(b, hc->target_slot) && b->units[hc->target_slot].side == SH_SIDE_ENEMY) {
        ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, hc->target_slot);
        if (ext) {
            ext->last_hp = b->units[hc->target_slot].hp;
            handle_enemy_taken(ctx, b, hc->target_slot, ext,
                               (hc->source_slot >= 0) ? hc->source_slot : hc->credit_slot,
                               hc->amount, hc->dmg_type);
        }
    }
    if (tls_ability_dmg_depth == 0 &&
        valid_slot(b, hc->source_slot) && b->units[hc->source_slot].side == SH_SIDE_ENEMY &&
        valid_slot(b, hc->target_slot) && b->units[hc->target_slot].side == SH_SIDE_ALLY) {
        ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, hc->source_slot);
        if (ext) handle_enemy_dealt(ctx, b, hc->source_slot, ext, hc->target_slot, hc->amount, hc->dmg_type);
    }
}

static void hook_before_attack(ShBattle *b, ShHookCtx *hc, void *user_ctx) {
    ShEnemyFullCtx *ctx = (ShEnemyFullCtx *)user_ctx;
    if (!ctx || !b || !hc) return;
    int32_t aslot = (hc->source_slot >= 0) ? hc->source_slot : hc->unit_slot;
    if (!valid_slot(b, aslot) || b->units[aslot].side != SH_SIDE_ENEMY) return;
    ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, aslot);
    if (!ext) return;
    ShUnit *e = &b->units[aslot];

    /* Attack-turn skill takes the normal attack's turn */
    ShEnemySkillSlot *cast = attack_turn_skill_try(ctx, b, aslot, ext, false);
    if (cast) {
        hc->cancel = true;
        double iv = sh_unit_stats_fast(b, e)->interval;
        e->atk_cd = (cast->clip > iv) ? cast->clip : iv;
        return;
    }

    switch ((ShEnemyHandlerKind)ext->kind) {
        case SH_EK_PRISONER:
        case SH_EK_PRISONER_FREE_ALL:
            if (!(ext->flags & SH_EEXT_FLAG_FREED)) {
                ext->atk_count++;
                int32_t times = 4;
                if (ext->atk_count >= times) {
                    liberate_prisoner(ctx, b, aslot, ext->kind == SH_EK_PRISONER_FREE_ALL);
                } else if (ext->atk_count == times - 1) {
                    sh_enemies_full_set_form(ctx, b, aslot, SH_EFORM_WARNING);
                }
            }
            break;
        case SH_EK_TANK: {
            /* Tank only targets low-ground non-flying allies (ground && !isFlying) */
            const ShUnitBase *eb = sh_unit_base_ro(b, e);
            double r = (eb && eb->range_radius > 0.0) ? (eb->range_radius + SH_ALLY_COLLIDER_RADIUS) : 0.0;
            int32_t cands[SH_MAX_ALLIES];
            int32_t nc = (r > 0.0) ? collect_targets_near(b, e, e->x, e->y, r, true, cands, SH_MAX_ALLIES) : 0;
            if (e->blocked_by >= 0 && valid_slot(b, e->blocked_by) && b->units[e->blocked_by].alive) {
                bool dup = false;
                for (int32_t i = 0; i < nc; i++) if (cands[i] == e->blocked_by) { dup = true; break; }
                if (!dup && nc < SH_MAX_ALLIES) cands[nc++] = e->blocked_by;
            }
            int32_t best = -1;
            for (int32_t i = 0; i < nc; i++) {
                const ShUnit *a = &b->units[cands[i]];
                if (!a->ground || a->motion == SH_MOTION_FLY) continue;
                if (best < 0) {
                    best = cands[i];
                } else {
                    int32_t ba = (cands[i] == e->blocked_by) ? 0 : 1;
                    int32_t bb = (best == e->blocked_by) ? 0 : 1;
                    if (ba < bb || (ba == bb && aggro_cmp_slots(b, cands[i], best) < 0)) {
                        best = cands[i];
                    }
                }
            }
            if (best < 0) {
                e->swing_target_count = 0;
                hc->cancel = true;
                e->atk_cd = 0.0;
                e->atk_stand_until = 0.0;
                e->move_hold_until = fmax(e->unbalance_until, e->pause_until);
            } else {
                e->swing_target_count = 1;
                e->swing_targets[0] = (int16_t)best;
                hc->target_slot = best;
                ext->i[2] = (ext->i[0] >= ext->i[1]) ? 1 : 0; /* skill attack armed */
            }
            break;
        }
        case SH_EK_MLASRT:
        case SH_EK_YMGPRC:
        case SH_EK_JAKILL: {
            int32_t n = 4;
            if ((ext->atk_count + 1) % n == 0) ext->flags |= SH_EEXT_FLAG_POWER_READY;
            else ext->flags &= ~SH_EEXT_FLAG_POWER_READY;
            break;
        }
        case SH_EK_BOSS_QUINTUS: {
            /* Simultaneously attack the 2 highest-DEF targetable allies in range */
            const ShUnitBase *ub = sh_unit_base_ro(b, e);
            double r = (ub && ub->range_radius > 0.0) ? ub->range_radius : 99.0;
            int32_t cands[SH_MAX_ALLIES];
            int32_t nc = collect_targets_near(b, e, e->x, e->y, r, true, cands, SH_MAX_ALLIES);
            if (nc > 0) {
                for (int32_t i = 1; i < nc; i++) {
                    int32_t k = cands[i], j = i - 1;
                    double kd = sh_unit_stats_fast(b, &b->units[k])->def;
                    while (j >= 0) {
                        double jd = sh_unit_stats_fast(b, &b->units[cands[j]])->def;
                        if (jd > kd + 1e-9 ||
                            (fabs(jd - kd) <= 1e-9 && aggro_cmp_slots(b, cands[j], k) <= 0)) break;
                        cands[j + 1] = cands[j]; j--;
                    }
                    cands[j + 1] = k;
                }
                int32_t cnt = (nc < 2) ? nc : 2;
                e->swing_target_count = (int8_t)cnt;
                for (int32_t i = 0; i < cnt; i++) e->swing_targets[i] = (int16_t)cands[i];
                hc->target_slot = cands[0];
            }
            break;
        }
        case SH_EK_BOSS_GUN: {
            /* Attack the highest-DEF targetable ally in range */
            const ShUnitBase *ub = sh_unit_base_ro(b, e);
            double r = (ub && ub->range_radius > 0.0) ? ub->range_radius : 2.0;
            int32_t cands[SH_MAX_ALLIES];
            int32_t nc = collect_targets_near(b, e, e->x, e->y, r, true, cands, SH_MAX_ALLIES);
            if (nc > 0) {
                int32_t best = cands[0];
                double bd = sh_unit_stats_fast(b, &b->units[best])->def;
                for (int32_t i = 1; i < nc; i++) {
                    double d = sh_unit_stats_fast(b, &b->units[cands[i]])->def;
                    if (d > bd + 1e-9 ||
                        (fabs(d - bd) <= 1e-9 && aggro_cmp_slots(b, cands[i], best) < 0)) {
                        bd = d; best = cands[i];
                    }
                }
                e->swing_target_count = 1;
                e->swing_targets[0] = (int16_t)best;
                hc->target_slot = best;
            }
            break;
        }
        case SH_EK_BOSS_HELM: {
            /* Random targetable ally in range */
            const ShUnitBase *ub = sh_unit_base_ro(b, e);
            double r = (ub && ub->range_radius > 0.0) ? ub->range_radius : 8.0;
            int32_t cands[SH_MAX_ALLIES];
            int32_t nc = collect_targets_near(b, e, e->x, e->y, r, true, cands, SH_MAX_ALLIES);
            if (nc > 0) {
                int32_t pick = cands[sh_rng_int(&b->rng, nc)];
                e->swing_target_count = 1;
                e->swing_targets[0] = (int16_t)pick;
                hc->target_slot = pick;
            }
            break;
        }
        case SH_EK_BOSS_BLADE: {
            /* AoE physical attack on all non-flying targetable allies in 1.6 range */
            const ShUnitBase *ub = sh_unit_base_ro(b, e);
            double r = (ub && ub->range_radius > 0.0) ? ub->range_radius : 1.6;
            int32_t cands[SH_MAX_ALLIES];
            int32_t nc = collect_targets_near(b, e, e->x, e->y, r, true, cands, SH_MAX_ALLIES);
            int32_t cnt = 0;
            for (int32_t i = 0; i < nc && cnt < SH_MAX_BLOCKING; i++) {
                if (b->units[cands[i]].motion == SH_MOTION_FLY) continue;
                e->swing_targets[cnt++] = (int16_t)cands[i];
            }
            if (cnt > 0) {
                e->swing_target_count = (int8_t)cnt;
                hc->target_slot = e->swing_targets[0];
            }
            break;
        }
        case SH_EK_BONE_SPIKE: {
            /* While stealthed: hit up to 3 non-flying allies within rangeRadius + 0.25 by priority */
            if (enemy_is_stealthed(b, e)) {
                const ShUnitBase *ub = sh_unit_base_ro(b, e);
                double r = (ub ? ub->range_radius : 0.0) + SH_ALLY_COLLIDER_RADIUS;
                int32_t cands[SH_MAX_ALLIES];
                int32_t nc = collect_targets_near(b, e, e->x, e->y, r, true, cands, SH_MAX_ALLIES);
                int32_t filt[SH_MAX_ALLIES];
                int32_t fn = 0;
                for (int32_t i = 0; i < nc; i++) {
                    if (b->units[cands[i]].motion != SH_MOTION_FLY) filt[fn++] = cands[i];
                }
                sort_by_priority(b, e, filt, fn);
                int32_t cnt = (fn < 3) ? fn : 3;
                if (cnt > 0) {
                    e->swing_target_count = (int8_t)cnt;
                    for (int32_t i = 0; i < cnt; i++) e->swing_targets[i] = (int16_t)filt[i];
                    hc->target_slot = filt[0];
                }
            }
            break;
        }
        case SH_EK_TIDMAG:
        case SH_EK_MAGMOT:
        case SH_EK_DEKGHT: {
            /* Hit main target + 4-tile plus neighbors */
            if (e->swing_target_count > 0 && valid_slot(b, e->swing_targets[0])) {
                ShUnit *t0 = &b->units[e->swing_targets[0]];
                int32_t area[SH_MAX_ALLIES];
                int32_t na = collect_area_allies_tiles(b, e, t0->tile_r, t0->tile_c, false, 1, false, area, SH_MAX_ALLIES);
                for (int32_t i = 0; i < na && e->swing_target_count < SH_MAX_BLOCKING; i++) {
                    bool dup = false;
                    for (int32_t j = 0; j < e->swing_target_count; j++) {
                        if (e->swing_targets[j] == area[i]) { dup = true; break; }
                    }
                    if (!dup) e->swing_targets[e->swing_target_count++] = (int16_t)area[i];
                }
            }
            break;
        }
        case SH_EK_NAZG: {
            /* Hit every targetable ally in range (+ infection tiles if on infection) */
            const ShUnitBase *ub = sh_unit_base_ro(b, e);
            double r = (ub && ub->range_radius > 0.0) ? ub->range_radius : 1.3;
            int32_t cands[SH_MAX_ALLIES];
            int32_t nc = collect_targets_near(b, e, e->x, e->y, r, true, cands, SH_MAX_ALLIES);
            if (is_on_terrain(b, e, SH_TERRAIN_INFECTION)) {
                for (int32_t i = 0; i < b->ally_count && nc < SH_MAX_ALLIES; i++) {
                    int32_t as = b->ally_slots[i];
                    if (!can_target_ally(b, e, &b->units[as], true)) continue;
                    if (!is_on_terrain(b, &b->units[as], SH_TERRAIN_INFECTION)) continue;
                    bool dup = false;
                    for (int32_t j = 0; j < nc; j++) if (cands[j] == as) { dup = true; break; }
                    if (!dup) cands[nc++] = as;
                }
            }
            if (nc > 0) {
                sort_by_priority(b, e, cands, nc);
                int32_t cnt = (nc < SH_MAX_BLOCKING) ? nc : SH_MAX_BLOCKING;
                e->swing_target_count = (int8_t)cnt;
                for (int32_t i = 0; i < cnt; i++) e->swing_targets[i] = (int16_t)cands[i];
                hc->target_slot = cands[0];
            }
            break;
        }
        default:
            break;
    }
}

static void hook_attack(ShBattle *b, ShHookCtx *hc, void *user_ctx) {
    ShEnemyFullCtx *ctx = (ShEnemyFullCtx *)user_ctx;
    if (!ctx || !b || !hc) return;
    int32_t aslot = (hc->source_slot >= 0) ? hc->source_slot : hc->unit_slot;
    if (!valid_slot(b, aslot) || b->units[aslot].side != SH_SIDE_ENEMY) return;
    ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, aslot);
    if (!ext) return;
    ShUnit *e = &b->units[aslot];
    int32_t tslot = hc->target_slot;
    ShUnit *t = valid_slot(b, tslot) ? &b->units[tslot] : NULL;
    const ShUnitStats *es = sh_unit_stats_fast(b, e);
    const ShEnemyRegEntry *reg = ext_reg(ext);

    switch ((ShEnemyHandlerKind)ext->kind) {
        case SH_EK_SHADOW_KILLER:
            ext->flags &= ~SH_EEXT_FLAG_POWER_READY;
            break;
        case SH_EK_BLADES:
            if (ext->i[0] < ext->i[1]) {
                ext->i[0]++;
                if (ext->i[0] >= ext->i[1]) {
                    remove_buff_by_key(b, e, sh_key_hash("ab:blade"));
                    ext->i[2] = 1; /* clear atk_cd on next tick */
                }
            }
            break;
        case SH_EK_DEEPSEA_DROWN_STUN3:
        case SH_EK_STUN3:
        case SH_EK_SMGIA:
        case SH_EK_REG_DFAT: {
            if (ext->kind != SH_EK_SMGIA && is_silenced(b, e)) break;
            ext->atk_count++;
            int32_t n = (ext->kind == SH_EK_REG_DFAT || ext->kind == SH_EK_DEEPSEA_DROWN_STUN3) ? 4 : 3;
            double dur = (ext->kind == SH_EK_SMGIA) ? 15.0 : ((ext->kind == SH_EK_REG_DFAT) ? 4.0 : 7.0);
            if (ext->atk_count % n == 0) {
                if (ext->kind == SH_EK_REG_DFAT) {
                    int32_t area[SH_MAX_ALLIES];
                    int32_t na = collect_area_allies(b, e, e->x, e->y, SH_EF_BOOM_RADIUS, false, area, SH_MAX_ALLIES);
                    for (int32_t i = 0; i < na; i++) sh_unit_apply_status(b, &b->units[area[i]], SH_STATUS_STUN, dur, 0.0, aslot);
                } else if (t && t->alive) {
                    sh_unit_apply_status(b, t, SH_STATUS_STUN, dur, 0.0, aslot);
                }
            }
            break;
        }
        case SH_EK_TANK:
            if (ext->i[2] == 0) {
                if (ext->i[0] < ext->i[1]) ext->i[0]++;
            } else {
                ext->i[2] = 0;
                ext->i[0] = 0;
                if (t) {
                    add_pollution_zone(ctx, aslot, e->id, t->x, t->y, 1.7, 10.0, 50.0, 25.0);
                }
            }
            break;
        case SH_EK_FLAME_VINE: {
            /* Ignite nearby 卷心籽 within 1.5 */
            for (int32_t i = 0; i < b->enemy_count; i++) {
                int32_t os = b->enemy_slots[i];
                ShEnemyExtState *ox = sh_enemies_full_get_ext(ctx, b, os);
                if (ox && ox->kind == SH_EK_IGNITABLE && b->units[os].alive &&
                    dist_pts(b->units[os].x, b->units[os].y, e->x, e->y) <= 1.5 + 1e-9) {
                    ox->flags |= SH_EEXT_FLAG_IGNITED;
                }
            }
            break;
        }
        case SH_EK_SHELL_MORTAR:
            if (t) {
                ShEnemyDelayed *d = alloc_delayed(ctx);
                if (d) {
                    d->kind = SH_EDELAY_SHELL_BLAST;
                    d->src_slot = aslot; d->src_id = e->id;
                    d->x = t->x; d->y = t->y;
                    d->radius = SH_EF_SHELL_REACH;
                    d->amount = es->atk;
                    d->due = b->time + SH_EF_SHELL_FLIGHT;
                }
            }
            break;
        case SH_EK_MLASRT:
        case SH_EK_YMGPRC:
            ext->atk_count++;
            break;
        case SH_EK_WINTUN:
            if (!(ext->flags & SH_EEXT_FLAG_FIRST_DONE) && !is_silenced(b, e)) {
                ext->flags |= SH_EEXT_FLAG_FIRST_DONE;
                remove_buff_by_key(b, e, sh_key_hash("ab:barrel"));
                ShEnemyZone *z = alloc_zone(ctx);
                if (z) {
                    z->kind = SH_EZONE_BARREL_BUFF;
                    z->src_slot = aslot; z->src_id = e->id;
                    z->x = e->x; z->y = e->y;
                    z->radius = 1.5; z->life_left = 30.0; z->interval = 0.5;
                    z->buff_aspd = 100.0; z->buff_dodge = 0.8;
                }
            }
            break;
        case SH_EK_MNCTPT:
            if (t) {
                /* Stone 0 splash around primary target (radius 1.5), then stones 1..2 delayed by 0.3s each */
                int32_t area[SH_MAX_ALLIES];
                int32_t na = collect_area_allies(b, e, t->x, t->y, 1.5, false, area, SH_MAX_ALLIES);
                for (int32_t j = 0; j < na; j++) {
                    if (area[j] != tslot) {
                        hurt_ally(b, aslot, area[j], es->atk, SH_DMG_PHYS, false);
                    }
                }
                for (int32_t k = 1; k < 3; k++) {
                    ShEnemyDelayed *d = alloc_delayed(ctx);
                    if (d) {
                        d->kind = SH_EDELAY_CATAPULT_STONE;
                        d->src_slot = aslot; d->src_id = e->id;
                        d->target_slot = tslot; d->target_deploy_seq = t->deploy_seq;
                        d->x = t->x; d->y = t->y;
                        d->radius = 1.5; d->amount = es->atk;
                        d->due = b->time + 0.3 * (double)k;
                    }
                }
            }
            break;
        case SH_EK_MDROCK: {
            double add_v[SH_ADD_COUNT] = {0};
            add_v[SH_ADD_ATK_PCT] = 0.1;
            add_simple_buff(b, e, sh_key_hash("ab:rockCharge"), INFINITY, true, false, 0,
                            (1u << SH_ADD_ATK_PCT), add_v, 0, NULL, SH_REFRESH_STACK, 6);
            break;
        }
        case SH_EK_AXETRO: {
            ext->f[0] = b->time;
            double add_v[SH_ADD_COUNT] = {0};
            add_v[SH_ADD_ATK_PCT] = reg ? reg->p[0] : 0.07;
            add_v[SH_ADD_ASPD] = reg ? reg->p[1] : 5.0;
            add_simple_buff(b, e, sh_key_hash("ab:axeStack"), INFINITY, true, false, 0,
                            (1u << SH_ADD_ATK_PCT) | (1u << SH_ADD_ASPD), add_v,
                            0, NULL, SH_REFRESH_STACK, 28);
            break;
        }
        case SH_EK_JAKILL:
            ext->atk_count++;
            if (ext->phase < 2 && (ext->flags & SH_EEXT_FLAG_POWER_READY)) {
                int32_t cands[SH_MAX_ALLIES];
                int32_t nc = collect_targets_near(b, e, e->x, e->y, 2.0, true, cands, SH_MAX_ALLIES);
                sort_by_priority(b, e, cands, nc);
                for (int32_t i = 0; i < nc && i < 2; i++) {
                    if (b->units[cands[i]].alive) sh_unit_apply_status(b, &b->units[cands[i]], SH_STATUS_STUN, 3.0, 0.0, aslot);
                }
            }
            break;
        case SH_EK_BOSS_GUN:
            if (tslot == ext->i[0]) {
                if (ext->i[1] < 5) ext->i[1]++;
            } else {
                ext->i[0] = tslot;
                ext->i[1] = 0;
            }
            boss_aspd_floor(b, e, 80.0 * (double)ext->i[1]);
            break;
        case SH_EK_BOSS_SPRING_ELEM:
            if (ext->spring_up && t && t->alive) {
                ext->atk_count++;
                if (ext->atk_count % 5 == 0) {
                    int32_t seen[6] = {0};
                    int32_t sn = 0;
                    int32_t cur = tslot;
                    for (int32_t k = 0; k < 4 && cur >= 0; k++) {
                        seen[sn++] = cur;
                        elem_ally(ctx, b, aslot, cur, SH_ELEM_EROSION, es->atk * 0.1 * sh_powi(0.85, k));
                        int32_t area[SH_MAX_ALLIES];
                        int32_t na = collect_area_allies(b, e, b->units[cur].x, b->units[cur].y, 2.0, false, area, SH_MAX_ALLIES);
                        int32_t nxt = -1;
                        double bd = INFINITY;
                        for (int32_t i = 0; i < na; i++) {
                            bool dup = false;
                            for (int32_t s = 0; s < sn; s++) if (seen[s] == area[i]) { dup = true; break; }
                            if (dup) continue;
                            double d = dist_pts(b->units[area[i]].x, b->units[area[i]].y, b->units[cur].x, b->units[cur].y);
                            if (d < bd) { bd = d; nxt = area[i]; }
                        }
                        cur = nxt;
                    }
                }
            }
            break;
        case SH_EK_BOSS_SPRING_HITS:
            if (ext->spring_up && t && t->alive) {
                ext->atk_count++;
                if (ext->atk_count % 3 == 0) {
                    for (int32_t i = 0; i < 10 && t->alive; i++) {
                        hurt_ally(b, aslot, tslot, es->atk * 0.5, SH_DMG_PHYS, false);
                    }
                }
            }
            break;
        case SH_EK_REG_WINGNT:
            if (!(ext->flags & SH_EEXT_FLAG_FIRST_DONE) && t) {
                ext->flags |= SH_EEXT_FLAG_FIRST_DONE;
                int32_t area[SH_MAX_ALLIES];
                int32_t na = collect_area_allies_tiles(b, e, t->tile_r, t->tile_c, false, 1, false, area, SH_MAX_ALLIES);
                for (int32_t i = 0; i < na; i++) hurt_ally(b, aslot, area[i], es->atk * 1.5, SH_DMG_PHYS, false);
                if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                    b->spawns[e->spawn_idx].base.range_radius = 0.0;
                    b->spawns[e->spawn_idx].base.melee_apply = true;
                    b->spawns[e->spawn_idx].profile.ranged = false;
                    e->is_ranged_enemy = false;
                }
            }
            break;
        case SH_EK_REG_DTHROW:
            if (t) {
                ShEnemyDelayed *d = alloc_delayed(ctx);
                if (d) {
                    d->kind = SH_EDELAY_DTHROW_BLAST;
                    d->src_slot = aslot; d->src_id = e->id;
                    d->x = t->x; d->y = t->y;
                    d->radius = 1.1; d->amount = es->atk;
                    d->due = b->time + 4.0;
                }
            }
            break;
        case SH_EK_REG_WINBOM:
            if (t && t->alive) {
                /* 2 additional spray hits */
                for (int32_t k = 0; k < 2 && t->alive; k++) hurt_ally(b, aslot, tslot, es->atk, SH_DMG_ARTS, false);
            }
            break;
        default:
            break;
    }
}

static void hook_blocked(ShBattle *b, ShHookCtx *hc, void *user_ctx) {
    ShEnemyFullCtx *ctx = (ShEnemyFullCtx *)user_ctx;
    if (!ctx || !b || !hc) return;
    int32_t eslot = (hc->target_slot >= 0) ? hc->target_slot : hc->unit_slot;
    if (!valid_slot(b, eslot) || b->units[eslot].side != SH_SIDE_ENEMY) return;
    ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, eslot);
    if (!ext) return;
    ShUnit *e = &b->units[eslot];

    if (ext->kind == SH_EK_MPPLAI && ext->phase == 0) {
        ext->phase = 1; ext->i[0] = 3; /* youling */
        add_simple_buff(b, e, sh_key_hash("ab:change"), SH_EF_TRANSLATOR_CHANGE, true, false,
                        SH_FLAG_NO_MOVE, 0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
        sh_enemies_full_set_form(ctx, b, eslot, SH_EFORM_TRANSLATOR_YOULING);
        ShEnemyDelayed *d = alloc_delayed(ctx);
        if (d) { d->kind = SH_EDELAY_TRANSLATOR_FINISH; d->src_slot = eslot; d->src_id = e->id; d->due = b->time + SH_EF_TRANSLATOR_CHANGE; }
    } else if (ext->kind == SH_EK_REG_CHGHMR && !is_silenced(b, e)) {
        ext->flags |= SH_EEXT_FLAG_POWER_READY;
    } else if (ext->kind == SH_EK_REG_REBORN_CREATION && e->blocked_by >= 0) {
        sync_reborn_blocker(ctx, b, e->blocked_by);
    }
}

/* SH_HOOK_KILL prio 1000: Reborn, Husk, Statue, Translator intercept! */
static void hook_kill(ShBattle *b, ShHookCtx *hc, void *user_ctx) {
    ShEnemyFullCtx *ctx = (ShEnemyFullCtx *)user_ctx;
    if (!ctx || !b || !hc) return;
    int32_t vslot = (hc->target_slot >= 0) ? hc->target_slot : hc->unit_slot;
    if (!valid_slot(b, vslot) || b->units[vslot].side != SH_SIDE_ENEMY) return;
    ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, vslot);
    if (!ext) return;
    ShUnit *e = &b->units[vslot];
    const ShEnemyRegEntry *reg = ext_reg(ext);

    bool revived = false;
    switch ((ShEnemyHandlerKind)ext->kind) {
        case SH_EK_CRHRO:
            revived = start_reborn(ctx, b, vslot, enemy_bb(ctx, e, "reborn.duration", 3.0), 1.0, 0.0);
            break;
        case SH_EK_REID:
            revived = start_reborn(ctx, b, vslot, enemy_bb(ctx, e, "Reborn.duration", 5.0),
                                   enemy_bb(ctx, e, "Reborn.hp_ratio", 0.5), 0.0);
            break;
        case SH_EK_MCMSTR:
            revived = start_reborn(ctx, b, vslot, enemy_bb(ctx, e, "reborn.duration", 10.0), 1.0, 0.0);
            break;
        case SH_EK_JAKILL:
            revived = start_reborn(ctx, b, vslot, enemy_bb(ctx, e, "reborn.duration", 4.0), 1.0, 0.0);
            break;
        case SH_EK_XI:
            revived = start_reborn(ctx, b, vslot, enemy_bb(ctx, e, "reborn.duration", 5.0),
                                   1.0, enemy_bb(ctx, e, "reborn.invincible", 10.0));
            break;
        case SH_EK_BLKSWB:
            revived = start_reborn(ctx, b, vslot, enemy_bb(ctx, e, "Reborn.duration", 5.0),
                                   1.0, enemy_bb(ctx, e, "Reborn.invincible", 10.0));
            break;
        case SH_EK_WLFMSTER:
            revived = start_reborn(ctx, b, vslot, enemy_bb(ctx, e, "Reborn.duration", 40.0),
                                   1.0, enemy_bb(ctx, e, "Passive2.invincible_time", 10.0));
            break;
        case SH_EK_REG_LFKGHT:
            revived = start_reborn(ctx, b, vslot, enemy_bb(ctx, e, "reborn.duration", 5.0), 1.0, 0.0);
            break;
        case SH_EK_EMBER:
            revived = start_husk(ctx, b, vslot,
                                 enemy_bb(ctx, e, "Revive[Trigger].prop_max_hp", reg ? reg->p[0] : 5.0),
                                 enemy_bb(ctx, e, "Revive[Trigger].interval", reg ? reg->p[1] : 10.0),
                                 true, false);
            break;
        case SH_EK_REGEN:
            revived = start_husk(ctx, b, vslot,
                                 enemy_bb(ctx, e, "Revive[Trigger].prop_max_hp", 15.0),
                                 enemy_bb(ctx, e, "Revive[Trigger].interval", 15.0),
                                 false, true);
            break;
        case SH_EK_STATUE:
            revived = start_statue(ctx, b, vslot, enemy_bb(ctx, e, "stone.duration", 10.0));
            break;
        case SH_EK_MPPLAI:
            if (ext->phase < 2) {
                e->hp = (e->hp < 1.0) ? 1.0 : e->hp;
                e->alive = true;
                revived = true;
            }
            break;
        default:
            break;
    }

    if (revived && e->hp > 0.0) {
        hc->prevented = true;
        hc->stop_propagation = true;
    }
}

static void handle_other_death(ShEnemyFullCtx *ctx, ShBattle *b, int32_t wslot,
                               ShEnemyExtState *wext, int32_t dead_slot) {
    if (wslot == dead_slot || !valid_slot(b, dead_slot)) return;
    ShUnit *w = &b->units[wslot];
    ShUnit *v = &b->units[dead_slot];
    if (!w->alive) return;
    ShEnemyExtState *vext = &ctx->ext[dead_slot];

    switch ((ShEnemyHandlerKind)wext->kind) {
        case SH_EK_DEKGHT:
        case SH_EK_DEKGHT_2:
            if (!(wext->flags & SH_EEXT_FLAG_RAGING) &&
                (vext->kind == SH_EK_DEKGHT || vext->kind == SH_EK_DEKGHT_2)) {
                wext->flags |= SH_EEXT_FLAG_RAGING;
                double add_v[SH_ADD_COUNT] = {0};
                double mul_v[SH_MUL_COUNT] = {0};
                add_v[SH_ADD_ATK_PCT] = 0.8;
                add_v[SH_ADD_ASPD] = 100.0;
                mul_v[SH_MUL_MOVE] = 2.5;
                add_simple_buff(b, w, sh_key_hash("ab:rage"), INFINITY, true, true, 0,
                                (1u << SH_ADD_ATK_PCT) | (1u << SH_ADD_ASPD), add_v,
                                (1u << SH_MUL_MOVE), mul_v, SH_REFRESH_REPLACE, 1);
            }
            break;
        case SH_EK_SPNAXE:
            if (dist_pts(v->x, v->y, w->x, w->y) <= 1.0 + 1e-9) {
                sh_heal_unit(b, wslot, wslot, sh_unit_stats_fast(b, w)->max_hp * 0.15, true);
                double add_v[SH_ADD_COUNT] = {0};
                add_v[SH_ADD_ATK_PCT] = 0.1;
                add_simple_buff(b, w, sh_key_hash("ab:torture"), INFINITY, true, false, 0,
                                (1u << SH_ADD_ATK_PCT), add_v, 0, NULL, SH_REFRESH_STACK, 15);
            }
            break;
        case SH_EK_REG_WDKGHT:
            if (v->side == SH_SIDE_ENEMY) {
                double add_v[SH_ADD_COUNT] = {0};
                add_v[SH_ADD_ATK_PCT] = 0.1;
                add_v[SH_ADD_ASPD] = 5.0;
                add_simple_buff(b, w, sh_key_hash("reg:wdkght"), INFINITY, true, false, 0,
                                (1u << SH_ADD_ATK_PCT) | (1u << SH_ADD_ASPD), add_v,
                                0, NULL, SH_REFRESH_STACK, 10);
            }
            break;
        case SH_EK_REG_ACPARA:
            if (!is_silenced(b, w) && v->side == SH_SIDE_ENEMY &&
                strcmp(vext->enemy_key, "enemy_1221_dzomg") != 0 &&
                dist_pts(v->x, v->y, w->x, w->y) <= 1.5 + 1e-9) {
                spawn_child_enemy(ctx, b, w, "enemy_1221_dzomg", v->x, v->y, false, false,
                                  1.0, 0.0, 0, -1, 0, 0.0, 0.0);
            }
            break;
        case SH_EK_REGBOSS_TAIL:
            if (vext->kind == SH_EK_REGBOSS_BEAST) {
                reg_tail_enter_form2(ctx, b, wslot, wext);
            }
            break;
        default:
            break;
    }
}

static void handle_enemy_death(ShEnemyFullCtx *ctx, ShBattle *b, int32_t uslot,
                               ShEnemyExtState *ext, int32_t killer_slot) {
    if (ext->death_fired) return;
    ext->death_fired = true;
    ShUnit *e = &b->units[uslot];
    const ShUnitStats *es = sh_unit_stats_fast(b, e);
    const ShEnemyRegEntry *reg = ext_reg(ext);

    /* Linked 死亡集群 drone -> Helm loses 2% of shared boss pool HP */
    if (ext->flags & SH_EEXT_FLAG_DRONE_LINKED) {
        int32_t boss = (ext->link_slot >= 0 && unit_alive_at(b, ext->link_slot, ext->link_id))
                           ? ext->link_slot
                           : find_nearest_enemy_kind(b, uslot, ctx, SH_EK_BOSS_HELM);
        if (boss >= 0) {
            double ratio = (ext->f[0] > 0.0) ? ext->f[0] : 0.02;
            double base_hp = unit_max_hp_eff(b, &b->units[boss]);
            sh_deal_hp_lose(b, killer_slot, boss, base_hp * ratio);
            ctx->boss_part_transfers++;
            ctx->boss_part_transfer_total += base_hp * ratio;
        }
    }

    switch ((ShEnemyHandlerKind)ext->kind) {
        case SH_EK_DEATH_SPAWN:
        case SH_EK_INVIS_SHIELD:
            if (reg && reg->child_key) {
                spawn_children(ctx, b, e, reg->child_key, (int32_t)reg->p[0], false, 0.0);
            }
            break;
        case SH_EK_BLADES:
            if (reg && reg->child_key) {
                int32_t left = ext->i[1] - ext->i[0];
                if (left < 1) left = 1;
                spawn_children(ctx, b, e, reg->child_key, left, false, 0.0);
            }
            break;
        case SH_EK_TEAPOT:
            if (reg && reg->child_key) {
                spawn_children(ctx, b, e, reg->child_key, (int32_t)reg->p[0], false, 0.0);
            }
            if (!is_silenced(b, e)) {
                ctx->death_booms++;
                double aspd = reg ? reg->p[1] : -40.0;
                double dur = reg ? reg->p[2] : 15.0;
                int32_t area[SH_MAX_ALLIES];
                int32_t na = collect_area_allies(b, e, e->x, e->y, SH_EF_TEA_BOOM_RADIUS, true, area, SH_MAX_ALLIES);
                double add_v[SH_ADD_COUNT] = {0};
                add_v[SH_ADD_ASPD] = aspd;
                for (int32_t i = 0; i < na; i++) {
                    hurt_ally(b, -1, area[i], es->atk, SH_DMG_ARTS, false);
                    if (b->units[area[i]].alive) {
                        add_simple_buff(b, &b->units[area[i]], sh_key_hash("ab:teaBoom") ^ (uint32_t)e->id,
                                        dur, false, true, 0, (1u << SH_ADD_ASPD), add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
                    }
                }
            }
            break;
        case SH_EK_MAGMOT:
            spawn_children(ctx, b, e, "enemy_1161_tidmag", 1, false, 0.0);
            break;
        case SH_EK_PARASITE:
            if (ext->link_slot >= 0 && valid_slot(b, ext->link_slot)) {
                remove_buff_by_key(b, &b->units[ext->link_slot], sh_key_hash("ab:parasite"));
            }
            break;
        case SH_EK_IGNITABLE:
            if ((ext->flags & SH_EEXT_FLAG_IGNITED) && !is_silenced(b, e)) {
                ctx->death_booms++;
                int32_t area[SH_MAX_ALLIES];
                int32_t na = collect_area_allies(b, e, e->x, e->y, SH_EF_BOOM_RADIUS, true, area, SH_MAX_ALLIES);
                for (int32_t i = 0; i < na; i++) hurt_ally(b, uslot, area[i], es->atk * 2.0, SH_DMG_ARTS, false);
            }
            break;
        case SH_EK_POLLUTED:
            if (!is_silenced(b, e)) {
                add_pollution_zone(ctx, uslot, e->id, e->x, e->y, 2.0, 8.0, 50.0, 25.0);
            }
            break;
        case SH_EK_ACTOXI:
            if (!is_silenced(b, e)) {
                double cx = e->x, cy = e->y;
                if (valid_slot(b, killer_slot) && b->units[killer_slot].side == SH_SIDE_ALLY && b->units[killer_slot].alive) {
                    cx = b->units[killer_slot].x; cy = b->units[killer_slot].y;
                }
                add_damage_zone(ctx, -1, 0, cx, cy, 0.8, 8.0, 1.0, es->atk * 0.15, SH_DMG_ARTS, -1, 0.0, false);
            }
            break;
        case SH_EK_EXPOSE_ON_DEATH:
            if (!is_silenced(b, e)) {
                double r = reg ? reg->p[2] : 1.7;
                double r2 = r * r + 1e-6;
                for (int32_t i = 0; i < b->ally_count; i++) {
                    int32_t as = b->ally_slots[i];
                    if (b->units[as].alive && dist2_pts(b->units[as].x, b->units[as].y, e->x, e->y) <= r2) {
                        sh_enemies_full_expose(b, as, reg ? reg->p[0] : 8.0, reg ? reg->p[1] : 1.2);
                    }
                }
            }
            break;
        case SH_EK_PASSENGER_BUS:
        case SH_EK_PASSENGER_CAMEL:
            passenger_bus_unload(ctx, b, uslot, ext);
            break;
        case SH_EK_CHALICE:
            if (ext->flags & SH_EEXT_FLAG_CHALICE_REG) {
                ext->flags &= ~SH_EEXT_FLAG_CHALICE_REG;
                if (ctx->chalice_count > 0) ctx->chalice_count--;
            }
            break;
        case SH_EK_BSLIME:
        case SH_EK_SNSLIME:
        case SH_EK_REG_WINBOM:
        case SH_EK_REG_KRGRG:
            if (!is_silenced(b, e)) {
                ctx->death_booms++;
                double scale = reg ? reg->p[0] : 2.0;
                ShDmgType dt = (ext->kind == SH_EK_REG_WINBOM || ext->kind == SH_EK_REG_KRGRG) ? SH_DMG_ARTS : SH_DMG_PHYS;
                int32_t area[SH_MAX_ALLIES];
                int32_t na = collect_area_allies(b, e, e->x, e->y, SH_EF_BOOM_RADIUS, true, area, SH_MAX_ALLIES);
                for (int32_t i = 0; i < na; i++) {
                    hurt_ally(b, uslot, area[i], es->atk * scale, dt, false);
                    if (!b->units[area[i]].alive) continue;
                    if (ext->kind == SH_EK_SNSLIME || ext->kind == SH_EK_REG_WINBOM) {
                        sh_unit_apply_status(b, &b->units[area[i]], SH_STATUS_COLD, 10.0, 0.0, uslot);
                    } else if (ext->kind == SH_EK_REG_KRGRG) {
                        sh_unit_apply_status(b, &b->units[area[i]], SH_STATUS_COLD, 5.0, 0.0, uslot);
                        if (b->units[area[i]].alive) sh_unit_apply_status(b, &b->units[area[i]], SH_STATUS_FREEZE, 5.0, 0.0, uslot);
                    }
                }
            }
            break;
        case SH_EK_SPNAXE:
        case SH_EK_REG_SPNSHD:
        case SH_EK_REG_DFELLO:
            if (reg && reg->child_key) {
                int32_t cnt = (ext->kind == SH_EK_REG_DFELLO) ? 1 : 2;
                spawn_children(ctx, b, e, reg->child_key, cnt, true, 0.0);
            }
            break;
        case SH_EK_MNCRER:
            if (!is_silenced(b, e)) {
                double r2 = 1.2 * 1.2 + 1e-6;
                double amt = es->atk * 5.0;
                for (int32_t i = 0; i < b->enemy_count; i++) {
                    int32_t os = b->enemy_slots[i];
                    if (os != uslot && b->units[os].alive &&
                        dist2_pts(b->units[os].x, b->units[os].y, e->x, e->y) <= r2) {
                        sh_heal_unit(b, uslot, os, amt, false);
                    }
                }
            }
            break;
        case SH_EK_BOSS_PIPE:
            /* 弦 leaves with 管 */
            for (int32_t i = 0; i < b->enemy_count; i++) {
                int32_t os = b->enemy_slots[i];
                ShEnemyExtState *ox = sh_enemies_full_get_ext(ctx, b, os);
                if (ox && ox->kind == SH_EK_BOSS_STRING && b->units[os].alive) {
                    sh_battle_kill_unit(b, os, -1);
                }
            }
            break;
        case SH_EK_BOSS_LUCIEN:
        case SH_EK_BOSS_GUN:
            /* Shared boss pool hit 0: collapse mirror twin immediately */
            if (b->cfg.has_shared_boss && b->shared_boss_hp <= 0.0) {
                for (int32_t i = 0; i < b->enemy_count; i++) {
                    int32_t os = b->enemy_slots[i];
                    if (os != uslot && b->units[os].alive && b->units[os].is_boss &&
                        b->units[os].def_id == e->def_id) {
                        sh_battle_kill_unit(b, os, -1);
                    }
                }
            }
            break;
        case SH_EK_REG_REBORN_CREATION:
            if (ext->prev_blocked_by >= 0) sync_reborn_blocker(ctx, b, ext->prev_blocked_by);
            break;
        case SH_EK_REG_DEATHRATTLE:
        case SH_EK_REG_DTHROW:
        case SH_EK_REG_DKLORD:
        case SH_EK_REG_DKMAGE:
            if (reg && reg->child_key) {
                ShEnemyDelayed *d = alloc_delayed(ctx);
                if (d) {
                    d->kind = SH_EDELAY_SPAWN_REPLACE;
                    d->holds_battle = true;
                    d->x = e->x; d->y = e->y; d->count = 1;
                    d->due = b->time + 1.0;
                    size_t l = strlen(reg->child_key);
                    if (l >= sizeof(d->spawn_key)) l = sizeof(d->spawn_key) - 1;
                    memcpy(d->spawn_key, reg->child_key, l);
                    d->spawn_key[l] = '\0';
                }
            }
            break;
        case SH_EK_REG_DFAT:
            if (reg && reg->child_key) spawn_children(ctx, b, e, reg->child_key, 1, false, 0.0);
            break;
        case SH_EK_REG_DSFULL: {
            double r = sh_rng_next(&b->rng);
            bool v2 = (ext->flags & SH_EEXT_FLAG_HIDDEN_VARIANT) != 0u;
            double p1 = 0.2, p2 = v2 ? 0.7 : 0.5;
            const char *ck = (r < p1) ? "enemy_1434_dsshel"
                           : (r < p1 + p2) ? (v2 ? "enemy_1436_dsdivi_2" : "enemy_1436_dsdivi")
                           : (v2 ? "enemy_1433_dsbasi_2" : "enemy_1433_dsbasi");
            spawn_children(ctx, b, e, ck, 1, false, 2.0);
            break;
        }
        case SH_EK_REG_HARCHN:
            if (!is_silenced(b, e) && reg && reg->child_key) {
                ShEnemyDelayed *d = alloc_delayed(ctx);
                if (d) {
                    d->kind = SH_EDELAY_SPAWN_REPLACE;
                    d->holds_battle = true;
                    d->x = e->x; d->y = e->y; d->count = (int32_t)reg->p[0];
                    d->due = b->time + 0.2;
                    size_t l = strlen(reg->child_key);
                    if (l >= sizeof(d->spawn_key)) l = sizeof(d->spawn_key) - 1;
                    memcpy(d->spawn_key, reg->child_key, l);
                    d->spawn_key[l] = '\0';
                }
            }
            break;
        case SH_EK_REG_ACREFD:
            if (!is_silenced(b, e)) {
                int32_t best = -1;
                double bres = INFINITY;
                double r2 = 1.2 * 1.2 + 1e-6;
                for (int32_t i = 0; i < b->enemy_count; i++) {
                    int32_t os = b->enemy_slots[i];
                    if (os == uslot || !b->units[os].alive) continue;
                    if (dist2_pts(b->units[os].x, b->units[os].y, e->x, e->y) > r2) continue;
                    double r = sh_unit_stats_fast(b, &b->units[os])->res;
                    if (r < bres) { bres = r; best = os; }
                }
                if (best >= 0) {
                    double add_v[SH_ADD_COUNT] = {0};
                    add_v[SH_ADD_RES_FLAT] = 10.0;
                    add_simple_buff(b, &b->units[best], sh_key_hash("reg:res"), INFINITY, true, false, 0,
                                    (1u << SH_ADD_RES_FLAT), add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
                }
            }
            break;
        case SH_EK_REGBOSS_WEB: {
            uint32_t bk = sh_key_hash("reg:bind") ^ (uint32_t)e->id;
            for (int32_t i = 0; i < b->ally_count; i++) {
                remove_buff_by_key(b, &b->units[b->ally_slots[i]], bk);
            }
            break;
        }
        case SH_EK_REGBOSS_BEAST: {
            /* Global phys 200% + kills other non-Tail enemies */
            for (int32_t i = 0; i < b->ally_count; i++) {
                int32_t as = b->ally_slots[i];
                if (b->units[as].alive) hurt_ally(b, uslot, as, es->atk * 2.0, SH_DMG_PHYS, true);
            }
            for (int32_t i = 0; i < b->enemy_count; i++) {
                int32_t os = b->enemy_slots[i];
                if (os == uslot || !b->units[os].alive) continue;
                ShEnemyExtState *ox = sh_enemies_full_get_ext(ctx, b, os);
                if (ox && ox->kind == SH_EK_REGBOSS_TAIL) continue;
                b->units[os].counted = false;
                b->units[os].in_total = false;
                sh_battle_kill_unit(b, os, -1);
            }
            break;
        }
        case SH_EK_SALT_CANNON: {
            for (int32_t i = 0; i < SH_ENEMY_FULL_MAX_CANNONS; i++) {
                ShSaltCannonRuntime *sc = &ctx->cannons[i];
                if (sc->active && sc->unit_slot == uslot) {
                    ShGrid *g = sh_battle_grid_mut(b);
                    if (g && sh_grid_in_bounds(sc->row, sc->col)) {
                        sh_grid_set_obstacle(g, sc->row, sc->col, false, SH_OB_BLOCK);
                    }
                    if (sc->passenger_slot >= 0) {
                        salt_cannon_release(ctx, b, sc, sc->passenger_slot, sc->passenger_id, e->x, e->y);
                    }
                    sc->active = false;
                    break;
                }
            }
            break;
        }
        default:
            break;
    }

    /* Notify deathWatch listeners */
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t ws = b->enemy_slots[i];
        if (ws == uslot) continue;
        ShEnemyExtState *wext = sh_enemies_full_get_ext(ctx, b, ws);
        if (wext && wext->watch_deaths) handle_other_death(ctx, b, ws, wext, uslot);
    }
}

static void hook_death(ShBattle *b, ShHookCtx *hc, void *user_ctx) {
    ShEnemyFullCtx *ctx = (ShEnemyFullCtx *)user_ctx;
    if (!ctx || !b || !hc) return;
    int32_t uslot = (hc->unit_slot >= 0) ? hc->unit_slot : hc->target_slot;
    if (!valid_slot(b, uslot)) return;
    if (b->units[uslot].side == SH_SIDE_ENEMY) {
        ShEnemyExtState *ext = &ctx->ext[uslot];
        if (ext->active && ext->unit_id == b->units[uslot].id) {
            handle_enemy_death(ctx, b, uslot, ext, hc->source_slot);
            return;
        }
    }
    /* Still notify deathWatch listeners even for allies / unattached enemies */
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t ws = b->enemy_slots[i];
        if (ws == uslot) continue;
        ShEnemyExtState *wext = sh_enemies_full_get_ext(ctx, b, ws);
        if (wext && wext->watch_deaths) handle_other_death(ctx, b, ws, wext, uslot);
    }
}

static void hook_before_status(ShBattle *b, ShHookCtx *hc, void *user_ctx) {
    ShEnemyFullCtx *ctx = (ShEnemyFullCtx *)user_ctx;
    if (!ctx || !b || !hc || hc->cancel) return;
    int32_t tslot = (hc->target_slot >= 0) ? hc->target_slot : hc->unit_slot;
    if (!valid_slot(b, tslot)) return;
    ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, tslot);
    if (!ext) return;
    if (ext->kind == SH_EK_SALT_CANNON &&
        (hc->status == SH_STATUS_COLD || hc->status == SH_STATUS_STUN || hc->status == SH_STATUS_FREEZE ||
         hc->status == SH_STATUS_LEVITATE || hc->status == SH_STATUS_SILENCE || hc->status == SH_STATUS_SLEEP)) {
        hc->cancel = true;
        return;
    }
    uint32_t imm = ext->immune_mask;
    if (!imm) return;
    if ((hc->status == SH_STATUS_STUN && (imm & SH_ESTAT_IMM_STUN)) ||
        (hc->status == SH_STATUS_FREEZE && (imm & SH_ESTAT_IMM_FREEZE)) ||
        (hc->status == SH_STATUS_COLD && (imm & SH_ESTAT_IMM_COLD)) ||
        (hc->status == SH_STATUS_SLEEP && (imm & SH_ESTAT_IMM_SLEEP)) ||
        (hc->status == SH_STATUS_SILENCE && (imm & SH_ESTAT_IMM_SILENCE)) ||
        (hc->status == SH_STATUS_FEAR && (imm & SH_ESTAT_IMM_FEAR)) ||
        (hc->status == SH_STATUS_LEVITATE && (imm & SH_ESTAT_IMM_LEVITATE)) ||
        (hc->status == SH_STATUS_SLUGGISH && (imm & SH_ESTAT_IMM_SLUGGISH))) {
        hc->cancel = true;
    }
}

static void hook_status_applied(ShBattle *b, ShHookCtx *hc, void *user_ctx) {
    ShEnemyFullCtx *ctx = (ShEnemyFullCtx *)user_ctx;
    if (!ctx || !b || !hc) return;
    int32_t tslot = (hc->target_slot >= 0) ? hc->target_slot : hc->unit_slot;
    if (!valid_slot(b, tslot) || b->units[tslot].side != SH_SIDE_ENEMY) return;
    ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, tslot);
    if (!ext) return;
    ShUnit *e = &b->units[tslot];

    if (ext->kind == SH_EK_SYUFO && !(ext->flags & SH_EEXT_FLAG_CRAWL)) {
        if (hc->status == SH_STATUS_STUN || hc->status == SH_STATUS_FREEZE ||
            hc->status == SH_STATUS_SLEEP || hc->status == SH_STATUS_GROUNDBIND) {
            ext->flags |= SH_EEXT_FLAG_CRAWL;
            set_float_flag(b, e, false);
            if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                b->spawns[e->spawn_idx].base.melee_apply = true;
                b->spawns[e->spawn_idx].profile.ranged = false;
                e->is_ranged_enemy = false;
            }
            sh_unit_apply_status(b, e, SH_STATUS_STUN, 0.5, 0.0, -1);
            sh_enemies_full_set_form(ctx, b, tslot, SH_EFORM_CRAWL);
        }
    } else if (ext->kind == SH_EK_PARROT) {
        if (hc->status == SH_STATUS_FREEZE) {
            ext->flags |= SH_EEXT_FLAG_CHILL_PENDING;
        } else if (!(ext->flags & SH_EEXT_FLAG_GROUNDED) &&
                   (hc->status == SH_STATUS_STUN || hc->status == SH_STATUS_SLEEP || hc->status == SH_STATUS_GROUNDBIND)) {
            ext->flags |= SH_EEXT_FLAG_GROUNDED;
            set_float_flag(b, e, false);
            remove_buff_by_key(b, e, sh_key_hash("ab:parrotRun"));
            add_simple_buff(b, e, sh_key_hash("ab:parrotDown"), INFINITY, true, false,
                            SH_FLAG_UNBLOCKABLE, 0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            sh_unit_apply_status(b, e, SH_STATUS_STUN, 8.0, 0.0, -1);
            sh_enemies_full_set_form(ctx, b, tslot, SH_EFORM_GROUNDED);
        }
    }
}

static void hook_element_hit_boss(ShBattle *b, ShHookCtx *hc, void *user_ctx) {
    ShEnemyFullCtx *ctx = (ShEnemyFullCtx *)user_ctx;
    if (!ctx || !b || !hc || hc->cancel) return;
    int32_t tslot = (hc->target_slot >= 0) ? hc->target_slot : hc->unit_slot;
    if (!valid_slot(b, tslot)) return;
    if (is_unit_leader(b, &b->units[tslot]) && hc->elem_id == SH_ELEM_EROSION) {
        hc->cancel = true;
        hc->cancelled = true;
        ctx->erosion_blocked++;
        return;
    }
    if (b->units[tslot].side == SH_SIDE_ALLY) {
        for (int32_t i = 0; i < SH_ENEMY_FULL_MAX_DOTS; i++) {
            const ShEnemyAllyDot *d = &ctx->dots[i];
            if (d->active && d->kind == SH_EDOT_PARASITE && d->target_slot == tslot &&
                d->target_deploy_seq == b->units[tslot].deploy_seq && d->ep_mul > 0.0) {
                hc->mul *= d->ep_mul;
            }
        }
    }
}

static void hook_element_burst(ShBattle *b, ShHookCtx *hc, void *user_ctx) {
    ShEnemyFullCtx *ctx = (ShEnemyFullCtx *)user_ctx;
    if (!ctx || !b || !hc) return;
    int32_t tslot = (hc->target_slot >= 0) ? hc->target_slot : hc->unit_slot;
    if (!valid_slot(b, tslot)) return;
    ShUnit *t = &b->units[tslot];
    if (t->side == SH_SIDE_ENEMY) {
        ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, tslot);
        if (ext && ext->kind == SH_EK_BOSS_SPRING_ELEM && ext->spring_up) {
            boss_spring_drop(ctx, b, tslot, ext);
        }
        return;
    }
    /* Parasite host element burst -> spreads 1000 of same element to 4 orthogonal neighbors (ignoreSelect) */
    for (int32_t i = 0; i < SH_ENEMY_FULL_MAX_DOTS; i++) {
        ShEnemyAllyDot *d = &ctx->dots[i];
        if (!d->active || d->kind != SH_EDOT_PARASITE || d->target_slot != tslot) continue;
        double spread = (d->spread_ep > 0.0) ? d->spread_ep : SH_EF_PARASITE_SPREAD;
        for (int32_t j = 0; j < b->ally_count; j++) {
            int32_t os = b->ally_slots[j];
            if (os == tslot) continue;
            ShUnit *o = &b->units[os];
            if (!o->alive || o->hidden) continue;
            int32_t dr = abs((int)o->tile_r - (int)t->tile_r);
            int32_t dc = abs((int)o->tile_c - (int)t->tile_c);
            if (dr + dc <= 1) {
                sh_apply_element(b, d->src_slot, os, hc->elem_id, spread);
                ctx->elem_procs++;
            }
        }
    }
}

static void hook_heal_bleed(ShBattle *b, ShHookCtx *hc, void *user_ctx) {
    ShEnemyFullCtx *ctx = (ShEnemyFullCtx *)user_ctx;
    if (!ctx || !b || !hc || !(hc->amount > 0.0)) return;
    int32_t tslot = (hc->target_slot >= 0) ? hc->target_slot : hc->unit_slot;
    if (!valid_slot(b, tslot) || b->units[tslot].side != SH_SIDE_ALLY) return;
    uint32_t kb = sh_key_hash("ab:bleed");
    if (sh_unit_find_buff(b, &b->units[tslot], kb) >= 0) {
        remove_buff_by_key(b, &b->units[tslot], kb);
        for (int32_t i = 0; i < SH_ENEMY_FULL_MAX_DOTS; i++) {
            if (ctx->dots[i].active && ctx->dots[i].kind == SH_EDOT_BLEED &&
                ctx->dots[i].target_slot == tslot) {
                ctx->dots[i].active = false;
            }
        }
    }
}

static void hook_cannon_hp_changed(ShBattle *b, ShHookCtx *hc, void *user_ctx) {
    ShEnemyFullCtx *ctx = (ShEnemyFullCtx *)user_ctx;
    if (!ctx || !b || !hc) return;
    int32_t tslot = (hc->target_slot >= 0) ? hc->target_slot : hc->unit_slot;
    if (!valid_slot(b, tslot)) return;
    for (int32_t i = 0; i < SH_ENEMY_FULL_MAX_CANNONS; i++) {
        if (ctx->cannons[i].active && ctx->cannons[i].unit_slot == tslot) {
            ctx->cannons[i].floor_hit = (b->units[tslot].hp <= 1.0);
            break;
        }
    }
}

static void hook_cannon_fatal(ShBattle *b, ShHookCtx *hc, void *user_ctx) {
    ShEnemyFullCtx *ctx = (ShEnemyFullCtx *)user_ctx;
    if (!ctx || !b || !hc) return;
    int32_t uslot = (hc->unit_slot >= 0) ? hc->unit_slot : hc->target_slot;
    if (!valid_slot(b, uslot)) return;
    for (int32_t i = 0; i < SH_ENEMY_FULL_MAX_CANNONS; i++) {
        ShSaltCannonRuntime *sc = &ctx->cannons[i];
        if (!sc->active || sc->unit_slot != uslot) continue;
        ShUnit *c = &b->units[uslot];
        if (!sc->floor_hit) {
            sc->floor_hit = true;
            hc->prevented = true;
            c->hp = 1.0;
            return;
        }
        hc->prevented = true;
        c->hp = 1.0;
        if (sc->passenger_slot < 0 || !unit_alive_at(b, sc->passenger_slot, sc->passenger_id)) {
            sh_battle_kill_unit(b, uslot, -1);
            return;
        }
        if (sc->dying) return;
        sc->dying = true;
        add_simple_buff(b, c, sh_key_hash("device:saltCannon:dying"), INFINITY, true, false,
                        SH_FLAG_UNTARGETABLE, 0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
        salt_cannon_fire(ctx, b, sc);
        return;
    }
}

/* =========================================================================
 * Per-Enemy Tick Logic (All Families, Bounty Leaders, Bosses & Regulation)
 * ========================================================================= */

static void tick_enemy_refraction(ShEnemyFullCtx *ctx, ShBattle *b, int32_t eslot, ShEnemyExtState *ext) {
    ShUnit *e = &b->units[eslot];
    const ShEnemyRegEntry *reg = ext_reg(ext);
    bool on = !is_silenced(b, e);
    double hp_pct = (ext->kind == SH_EK_ACREFR) ? enemy_bb(ctx, e, "Refracting.max_hp", 1.0) : 0.0;
    if (hp_pct > 0.0 && !on && !ext->refraction_hp_lost) {
        ext->refraction_hp_lost = true;
        sh_enemies_full_set_form(ctx, b, eslot, SH_EFORM_STOPPED);
    }
    if (on == ext->refraction_on) return;
    ext->refraction_on = on;
    uint32_t kr = sh_key_hash("ab:refraction");
    if (on) {
        double add_v[SH_ADD_COUNT] = {0};
        uint32_t mask = (1u << SH_ADD_RES_FLAT);
        add_v[SH_ADD_RES_FLAT] = reg ? reg->p[0] : 70.0;
        if (hp_pct > 0.0 && !ext->refraction_hp_lost) {
            mask |= (1u << SH_ADD_HP_PCT);
            add_v[SH_ADD_HP_PCT] = hp_pct;
        }
        add_simple_buff(b, e, kr, INFINITY, true, true, 0, mask, add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
    } else {
        remove_buff_by_key(b, e, kr);
        double mhp = sh_unit_stats(b, e)->max_hp;
        if (e->hp > mhp) e->hp = mhp;
    }
}

static void tick_enemy_unit(ShEnemyFullCtx *ctx, ShBattle *b, int32_t eslot, ShEnemyExtState *ext, double dt) {
    ShUnit *e = &b->units[eslot];
    const ShUnitStats *es = sh_unit_stats_fast(b, e);
    const ShEnemyRegEntry *reg = ext_reg(ext);

    /* Boss shared pool HP sync (main boss bodies only — parts have independent HP and transfer damage) */
    if (e->is_boss && b->cfg.has_shared_boss) {
        bool is_part = (ext->kind == SH_EK_BOSS_BLADE || ext->kind == SH_EK_BOSS_SHELL ||
                        ext->kind == SH_EK_BOSS_SPRING_ARTS || ext->kind == SH_EK_BOSS_SPRING_ELEM ||
                        ext->kind == SH_EK_BOSS_SPRING_HITS || ext->kind == SH_EK_BOSS_STRING ||
                        ext->kind == SH_EK_BOSS_ECHO || ext->kind == SH_EK_BOSS_PHANTOM ||
                        ext->kind == SH_EK_BOSS_EQUIP || ext->kind == SH_EK_REGBOSS_GEAR ||
                        ext->kind == SH_EK_REGBOSS_ARMOR || ext->kind == SH_EK_REGBOSS_WEB ||
                        ext->kind == SH_EK_REGBOSS_TAIL);
        if (!is_part) {
            e->hp = b->shared_boss_hp;
            ext->last_hp = e->hp;
            if (b->shared_boss_hp <= 0.0 && e->alive) {
                sh_battle_kill_unit(b, eslot, -1);
                return;
            }
        }
    }

    /* Reborn transition tick */
    if (ext->phase == 1 && (ext->kind == SH_EK_CRHRO || ext->kind == SH_EK_REID ||
        ext->kind == SH_EK_MCMSTR || ext->kind == SH_EK_JAKILL || ext->kind == SH_EK_XI ||
        ext->kind == SH_EK_BLKSWB || ext->kind == SH_EK_WLFMSTER || ext->kind == SH_EK_REG_LFKGHT)) {
        if (ext->kind == SH_EK_WLFMSTER) {
            /* Zaaro refills HP smoothly and radiates Ancient Awe during rebirth */
            double dur = ext->reborn_until - ext->reborn_t0;
            if (dur < SH_TICK) dur = SH_TICK;
            double k = clamp01((b->time - ext->reborn_t0) / dur);
            double nhp = es->max_hp * k;
            e->hp = (nhp < 1.0) ? 1.0 : nhp;
            double add_v[SH_ADD_COUNT] = {0};
            add_v[SH_ADD_ASPD] = -50.0;
            for (int32_t i = 0; i < b->ally_count; i++) {
                ShUnit *u = &b->units[b->ally_slots[i]];
                if (aura_selectable(b, u) && dist_pts(u->x, u->y, e->x, e->y) <= 1.5 + 1e-9) {
                    add_aura_buff(b, u, sh_key_hash("ab:ancientAwe"), 0.2, (1u << SH_ADD_ASPD), add_v, 0, NULL, 0, true);
                }
            }
        }
        if (b->time >= ext->reborn_until - 1e-9) {
            finish_reborn(ctx, b, eslot);
        }
        return;
    }

    /* Native battle.c handles SH_FLAG_STEALTH while blocked and stealth_restore via SH_FLAG_STEALTH_OFF on unblock. */

    /* Detect live block transitions (when battle.c blocks/unblocks directly) */
    if (e->blocked_by != ext->prev_blocked_by) {
        int32_t old_blk = ext->prev_blocked_by;
        ext->prev_blocked_by = e->blocked_by;
        if (e->blocked_by >= 0) {
            ShHookCtx bctx;
            sh_hook_ctx_init(&bctx);
            bctx.target_slot = eslot;
            bctx.source_slot = e->blocked_by;
            hook_blocked(b, &bctx, ctx);
        } else if (old_blk >= 0) {
            if (ext->kind == SH_EK_REG_REBORN_CREATION) {
                sync_reborn_blocker(ctx, b, old_blk);
            }
            /* Fallback stealth_restore switch if unblock bypassed battle_unblock_enemy */
            if (ext->stealth_active && ext->stealth_restore > 0.0 &&
                sh_unit_find_buff(b, e, sh_key_hash("stealth:off")) < 0) {
                ShBuff so;
                memset(&so, 0, sizeof(so));
                so.key_hash = sh_key_hash("stealth:off");
                so.source_uid = eslot;
                so.duration = ext->stealth_restore;
                so.stacks = 1;
                so.max_stacks = 1;
                so.refresh = SH_REFRESH_EXTEND;
                so.flags = SH_FLAG_STEALTH_OFF;
                so.stealth_target_key = sh_key_hash("ab:stealth");
                sh_unit_add_buff(b, e, &so);
            }
        }
    }

    /* Detect HP drops in live battles when sh_deal_damage ran without emitting SH_HOOK_DAMAGED */
    if (e->hp < ext->last_hp - 1e-9) {
        double drop = ext->last_hp - e->hp;
        ext->last_hp = e->hp;
        handle_enemy_taken(ctx, b, eslot, ext, -1, drop, SH_DMG_PHYS);
    } else {
        ext->last_hp = e->hp;
    }

    /* Unbalanced movement detection */
    double move_extra = 0.0;
    double prev_x = ext->prev_x, prev_y = ext->prev_y;
    if (ext->has_prev_pos && !ext->prev_hidden && !e->hidden) {
        double own = es->move_speed * SH_MOVE_SCALE * dt * 1.5 + 1e-3;
        move_extra = dist_pts(e->x, e->y, prev_x, prev_y) - own;
    }
    ext->prev_x = e->x; ext->prev_y = e->y; ext->prev_hidden = e->hidden; ext->has_prev_pos = true;

    /* Per-handler tick behaviors */
    switch ((ShEnemyHandlerKind)ext->kind) {
        case SH_EK_SHADOW_KILLER: {
            bool on = enemy_is_stealthed(b, e);
            if (on && ext->i[0] == 0) ext->flags |= SH_EEXT_FLAG_POWER_READY;
            ext->i[0] = on ? 1 : 0;
            break;
        }
        case SH_EK_JAZZ: {
            bool rev = !enemy_is_stealthed(b, e);
            if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                b->spawns[e->spawn_idx].profile.no_attack = !rev;
            }
            if (ext->i[0] > 0) {
                int32_t ts = ext->i[1];
                if (!valid_slot(b, ts) || !b->units[ts].alive || b->units[ts].deploy_seq != ext->i[2] ||
                    (es->flags & (SH_FLAG_SILENCE | SH_FLAG_STUN))) {
                    ext->i[0] = 0;
                    remove_buff_by_key(b, e, sh_key_hash("ab:channel"));
                    if (ext->skill_count > 0) ext->skills[0].left = ext->skills[0].cd;
                } else {
                    ext->f[1] += dt;
                    double iv = (ext->f[0] > 0.0) ? ext->f[0] : 0.5;
                    if (ext->f[1] >= iv - 1e-9) {
                        ext->f[1] -= iv;
                        hurt_ally(b, eslot, ts, es->atk * 0.2, SH_DMG_ARTS, false);
                        elem_ally(ctx, b, eslot, ts, SH_ELEM_BURN, es->atk * 0.1);
                        if (--ext->i[0] <= 0) {
                            remove_buff_by_key(b, e, sh_key_hash("ab:channel"));
                            if (ext->skill_count > 0) ext->skills[0].left = ext->skills[0].cd;
                        }
                    }
                }
            }
            break;
        }
        case SH_EK_SHADOW_BLADE: {
            ext->aura_acc += dt;
            if (ext->aura_acc >= 0.5 - 1e-9) {
                ext->aura_acc -= 0.5;
                int32_t partner = find_nearest_enemy_kind(b, eslot, ctx, SH_EK_HOLY_GUARD);
                if (partner >= 0 && dist_pts(b->units[partner].x, b->units[partner].y, e->x, e->y) <= 1.1 + 1e-9) {
                    const ShUnitBase *ub = sh_unit_base_ro(b, e);
                    double bat = (ub && ub->bat > 0.0) ? ub->bat : 1.0;
                    double add_v[SH_ADD_COUNT] = {0};
                    add_v[SH_ADD_BAT_PCT] = -1.3 / bat;
                    add_aura_buff(b, e, sh_key_hash("ab:shadowSync"), 0.5, (1u << SH_ADD_BAT_PCT), add_v, 0, NULL, 0, false);
                }
            }
            break;
        }
        case SH_EK_BLADES:
            if (ext->i[2] != 0) { ext->i[2] = 0; e->atk_cd = 0.0; }
            break;
        case SH_EK_DEEPSEA_SWIM:
        case SH_EK_DEEPSEA_DROWN_STUN3: {
            ext->tick_acc += dt;
            if (ext->tick_acc >= 0.25 - 1e-9) {
                ext->tick_acc -= 0.25;
                bool wet = is_on_terrain(b, e, SH_TERRAIN_DEEPSEA);
                if (ext->kind == SH_EK_DEEPSEA_SWIM) {
                    if (wet && ext->i[0] == 0) {
                        double add_v[SH_ADD_COUNT] = {0};
                        add_v[SH_ADD_ATK_PCT] = enemy_bb(ctx, e, "Swim.atk", 0.5);
                        add_simple_buff(b, e, sh_key_hash("ab:swim"), INFINITY, false, true, SH_FLAG_STEALTH,
                                        (1u << SH_ADD_ATK_PCT), add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
                    } else if (!wet && ext->i[0] != 0) {
                        remove_buff_by_key(b, e, sh_key_hash("ab:swim"));
                    }
                    if (wet) remove_buff_by_key(b, e, sh_key_hash("terrain:deepsea"));
                } else if (wet) {
                    double v = reg ? reg->p[0] : 1000.0;
                    sh_deal_damage(b, -1, eslot, v * 0.25, SH_DMG_TRUE, 1.0, 0, 0, 0, 0, true);
                }
                ext->i[0] = wet ? 1 : 0;
            }
            break;
        }
        case SH_EK_DEATH_EYE: {
            if (ext->i[0] > 0) {
                int32_t ts = ext->i[1];
                if (!valid_slot(b, ts) || !b->units[ts].alive || b->units[ts].deploy_seq != ext->i[2] ||
                    (es->flags & (SH_FLAG_STUN | SH_FLAG_SILENCE))) {
                    ext->i[0] = 0;
                    remove_buff_by_key(b, e, sh_key_hash("ab:channel"));
                    if (ext->skill_count > 0) ext->skills[0].left = ext->skills[0].cd;
                } else {
                    ext->f[0] += dt;
                    if (ext->f[0] >= 1.0 - 1e-9) {
                        ext->f[0] -= 1.0;
                        hurt_ally(b, eslot, ts, es->atk * 0.4, SH_DMG_ARTS, false);
                        if (--ext->i[0] <= 0) {
                            remove_buff_by_key(b, e, sh_key_hash("ab:channel"));
                            if (ext->skill_count > 0) ext->skills[0].left = ext->skills[0].cd;
                            int32_t area[SH_MAX_ALLIES];
                            int32_t na = collect_area_allies(b, e, b->units[ts].x, b->units[ts].y, 1.0, false, area, SH_MAX_ALLIES);
                            elem_ally(ctx, b, eslot, ts, SH_ELEM_APOPTOSIS, es->atk * 2.0);
                            for (int32_t i = 0; i < na; i++) {
                                if (area[i] != ts) elem_ally(ctx, b, eslot, area[i], SH_ELEM_APOPTOSIS, es->atk * 2.0);
                            }
                        }
                    }
                }
            }
            break;
        }
        case SH_EK_NUCLEUS: {
            if (ext->flags & SH_EEXT_FLAG_COMBAT_ON) {
                ext->aura_acc += dt;
                if (ext->aura_acc >= 1.0 - 1e-9) {
                    ext->aura_acc -= 1.0;
                    int32_t area[SH_MAX_ALLIES];
                    int32_t na = collect_area_allies(b, e, e->x, e->y, 2.5, false, area, SH_MAX_ALLIES);
                    double ratio = reg ? reg->p[3] : 0.05;
                    for (int32_t i = 0; i < na; i++) elem_ally(ctx, b, eslot, area[i], SH_ELEM_NEURAL, es->atk * ratio);
                }
            }
            break;
        }
        case SH_EK_PARASITE: {
            ext->tick_acc += dt;
            if (ext->tick_acc >= 0.2 - 1e-9) {
                ext->tick_acc -= 0.2;
                int32_t host = (e->blocked_by >= 0 && valid_slot(b, e->blocked_by) && b->units[e->blocked_by].alive)
                                   ? e->blocked_by : -1;
                if (ext->link_slot >= 0 && ext->link_slot != host) {
                    if (valid_slot(b, ext->link_slot)) remove_buff_by_key(b, &b->units[ext->link_slot], sh_key_hash("ab:parasite"));
                    remove_buff_by_key(b, e, sh_key_hash("ab:parasiteAttached"));
                    ext->link_slot = -1;
                }
                if (host >= 0 && ext->link_slot != host) {
                    ext->link_slot = host;
                    ShUnit *hu = &b->units[host];
                    e->x = (double)hu->tile_c; e->y = (double)hu->tile_r;
                    e->tile_r = hu->tile_r; e->tile_c = hu->tile_c;
                    invalidate_enemy_route(b, e);
                    add_simple_buff(b, e, sh_key_hash("ab:parasiteAttached"), INFINITY, false, false,
                                    SH_FLAG_NO_MOVE | SH_FLAG_SELF_BOUND, 0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
                    add_simple_buff(b, hu, sh_key_hash("ab:parasite"), INFINITY, false, true, 0, 0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
                    ShEnemyAllyDot *d = find_or_alloc_dot(ctx, host, hu->deploy_seq,
                                                          SH_EDOT_PARASITE, sh_key_hash("ab:parasite"));
                    if (d) {
                        d->src_slot = eslot; d->src_id = e->id;
                        d->dmg_type = SH_DMG_ARTS; d->time_left = INFINITY;
                        d->interval = 1.0; d->acc = 0.0;
                        d->amount = 0.3; d->ep_mul = 1.3; d->spread_ep = SH_EF_PARASITE_SPREAD;
                    }
                }
            }
            break;
        }
        case SH_EK_FLAME_VINE: {
            if (ext->i[0] == 1) {
                ext->tick_acc += dt;
                if (ext->tick_acc >= 0.5 - 1e-9) {
                    ext->tick_acc -= 0.5;
                    double k = clamp01((b->time - ext->f[0]) / 50.0);
                    double add_v[SH_ADD_COUNT] = {0};
                    add_v[SH_ADD_ATK_PCT] = 2.0 * k;
                    add_simple_buff(b, e, sh_key_hash("ab:pow"), INFINITY, true, false, 0,
                                    (1u << SH_ADD_ATK_PCT), add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
                }
            }
            break;
        }
        case SH_EK_TANK: {
            /* Cancel any windup that locked onto a high-ground or flying ally */
            if (e->swing_active && e->swing_target_count > 0) {
                int32_t ts = e->swing_targets[0];
                if (!valid_slot(b, ts) || !b->units[ts].ground || b->units[ts].motion == SH_MOTION_FLY) {
                    const ShUnitBase *eb = sh_unit_base_ro(b, e);
                    double r = (eb && eb->range_radius > 0.0) ? (eb->range_radius + SH_ALLY_COLLIDER_RADIUS) : 0.0;
                    int32_t cands[SH_MAX_ALLIES];
                    int32_t nc = (r > 0.0) ? collect_targets_near(b, e, e->x, e->y, r, true, cands, SH_MAX_ALLIES) : 0;
                    int32_t best = -1;
                    for (int32_t i = 0; i < nc; i++) {
                        const ShUnit *a = &b->units[cands[i]];
                        if (!a->ground || a->motion == SH_MOTION_FLY) continue;
                        if (best < 0 || aggro_cmp_slots(b, cands[i], best) < 0) best = cands[i];
                    }
                    if (best >= 0) {
                        e->swing_targets[0] = (int16_t)best;
                    } else {
                        e->swing_active = false;
                        e->swing_target_count = 0;
                        e->atk_cd = 0.0;
                        e->atk_stand_until = 0.0;
                        e->move_hold_until = fmax(e->unbalance_until, e->pause_until);
                    }
                }
            }
            break;
        }
        case SH_EK_DSUBRL:
        case SH_EK_CJHOT: {
            if (e->hidden) break;
            ext->aura_acc += dt;
            double iv = 1.0;
            if (ext->aura_acc >= iv - 1e-9) {
                ext->aura_acc -= iv;
                bool no_air = (ext->kind == SH_EK_CJHOT);
                double r = 1.6;
                int32_t area[SH_MAX_ALLIES];
                int32_t na = collect_area_allies(b, e, e->x, e->y, r, no_air, area, SH_MAX_ALLIES);
                for (int32_t i = 0; i < na; i++) {
                    double dealt = hurt_ally(b, eslot, area[i], es->atk, SH_DMG_ARTS, false);
                    if (dealt > 0.0) ctx->dot_ticks++;
                    if (ext->kind == SH_EK_DSUBRL && dealt > 0.0) {
                        elem_ally(ctx, b, eslot, area[i], SH_ELEM_NEURAL, es->atk * 0.05);
                    } else if (ext->kind == SH_EK_CJHOT) {
                        elem_ally(ctx, b, eslot, area[i], SH_ELEM_BURN, es->atk * 0.4);
                    }
                }
            }
            break;
        }
        case SH_EK_REFRACTION:
        case SH_EK_STATUE:
        case SH_EK_ACREFR:
        case SH_EK_REG_ACREFM:
        case SH_EK_REG_ACREFD:
            tick_enemy_refraction(ctx, b, eslot, ext);
            break;
        case SH_EK_PHALANX: {
            tick_enemy_refraction(ctx, b, eslot, ext);
            ext->aura_acc += dt;
            if (ext->aura_acc >= 0.5 - 1e-9) {
                ext->aura_acc -= 0.5;
                int32_t n = 0;
                double r2 = 1.5 * 1.5 + 1e-6;
                for (int32_t i = 0; i < b->enemy_count; i++) {
                    int32_t os = b->enemy_slots[i];
                    if (os != eslot && b->units[os].alive &&
                        strcmp(ctx->ext[os].enemy_key, ext->enemy_key) == 0 &&
                        dist2_pts(b->units[os].x, b->units[os].y, e->x, e->y) <= r2) n++;
                }
                if (n > 0) {
                    double add_v[SH_ADD_COUNT] = {0};
                    add_v[SH_ADD_DEF_FLAT] = 200.0 * (double)n;
                    add_aura_buff(b, e, sh_key_hash("ab:phalanx"), 0.5, (1u << SH_ADD_DEF_FLAT), add_v, 0, NULL, 0, false);
                }
            }
            break;
        }
        case SH_EK_HOLY_GUARD: {
            tick_enemy_refraction(ctx, b, eslot, ext);
            ext->aura_acc += dt;
            if (ext->aura_acc >= 0.5 - 1e-9) {
                ext->aura_acc -= 0.5;
                int32_t sb = find_nearest_enemy_kind(b, eslot, ctx, SH_EK_SHADOW_BLADE);
                if (sb >= 0 && dist_pts(b->units[sb].x, b->units[sb].y, e->x, e->y) <= 1.1 + 1e-9) {
                    double add_v[SH_ADD_COUNT] = {0};
                    add_v[SH_ADD_ASPD] = -30.0;
                    for (int32_t i = 0; i < b->ally_count; i++) {
                        ShUnit *u = &b->units[b->ally_slots[i]];
                        if (aura_selectable(b, u) && dist_pts(u->x, u->y, e->x, e->y) <= 1.1 + 1e-9) {
                            add_aura_buff(b, u, sh_key_hash("ab:forceField"), 0.5, (1u << SH_ADD_ASPD), add_v, 0, NULL, 0, true);
                        }
                    }
                }
            }
            break;
        }
        case SH_EK_ENEMY_DEF_AURA:
        case SH_EK_ENEMY_RES_AURA:
        case SH_EK_FROST_AURA: {
            if (is_silenced(b, e)) break;
            ext->aura_acc += dt;
            if (ext->aura_acc >= 0.5 - 1e-9) {
                ext->aura_acc -= 0.5;
                double r = reg ? reg->p[0] : 2.5;
                double r2 = r * r + 1e-6;
                double add_v[SH_ADD_COUNT] = {0};
                if (ext->kind == SH_EK_FROST_AURA) {
                    add_v[SH_ADD_ASPD] = reg ? reg->p[1] : -50.0;
                    for (int32_t i = 0; i < b->ally_count; i++) {
                        ShUnit *u = &b->units[b->ally_slots[i]];
                        if (u->alive && u->deployed && dist2_pts(u->x, u->y, e->x, e->y) <= r2) {
                            add_aura_buff(b, u, sh_key_hash("ab:frost"), 0.5, (1u << SH_ADD_ASPD), add_v, 0, NULL, 0, true);
                        }
                    }
                } else {
                    int32_t mod = (ext->kind == SH_EK_ENEMY_DEF_AURA) ? SH_ADD_DEF_FLAT : SH_ADD_RES_FLAT;
                    add_v[mod] = reg ? reg->p[1] : 30.0;
                    uint32_t kh = (ext->kind == SH_EK_ENEMY_DEF_AURA) ? sh_key_hash("ab:defdrn") : sh_key_hash("ab:mrfly");
                    for (int32_t i = 0; i < b->enemy_count; i++) {
                        int32_t os = b->enemy_slots[i];
                        if (os != eslot && b->units[os].alive &&
                            dist2_pts(b->units[os].x, b->units[os].y, e->x, e->y) <= r2) {
                            add_aura_buff(b, &b->units[os], kh, 0.5, (1u << (unsigned int)mod), add_v, 0, NULL, 0, false);
                        }
                    }
                }
            }
            break;
        }
        case SH_EK_SEED_DIVE: {
            if (ext->i[0] == 0 && !unbalanced_now(b, e)) {
                int32_t cands[SH_MAX_ALLIES];
                int32_t nc = collect_targets_near(b, e, e->x, e->y, 2.0, true, cands, SH_MAX_ALLIES);
                if (nc > 0) {
                    int32_t best = cands[0];
                    double bd = dist_pts(b->units[best].x, b->units[best].y, e->x, e->y);
                    for (int32_t i = 1; i < nc; i++) {
                        double d = dist_pts(b->units[cands[i]].x, b->units[cands[i]].y, e->x, e->y);
                        if (d < bd) { bd = d; best = cands[i]; }
                    }
                    ext->i[0] = 1; ext->i[1] = best; ext->f[0] = b->units[best].x; ext->f[1] = b->units[best].y;
                    add_simple_buff(b, e, sh_key_hash("ab:dive"), INFINITY, false, false,
                                    SH_FLAG_NO_MOVE | SH_FLAG_UNTARGETABLE | SH_FLAG_INVULNERABLE | SH_FLAG_UNBLOCKABLE,
                                    0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
                }
            } else if (ext->i[0] == 1) {
                double tx = ext->f[0], ty = ext->f[1];
                if (valid_slot(b, ext->i[1]) && b->units[ext->i[1]].alive) {
                    tx = b->units[ext->i[1]].x; ty = b->units[ext->i[1]].y;
                    ext->f[0] = tx; ext->f[1] = ty;
                }
                if (step_toward_pos(e, tx, ty, 10.0 * dt)) {
                    if (valid_slot(b, ext->i[1]) && b->units[ext->i[1]].alive) {
                        hurt_ally(b, eslot, ext->i[1], es->atk, SH_DMG_PHYS, false);
                    }
                    sh_battle_kill_unit(b, eslot, -1);
                    return;
                }
            }
            break;
        }
        case SH_EK_RUSH_LANCER: {
            bool held = false;
            if (b->buff_pool) {
                for (int32_t bi = 0; bi < e->buff_count; bi++) {
                    const ShBuff *bf = &b->buff_pool[e->buff_ids[bi]];
                    if (bf->status == SH_STATUS_STUN || bf->status == SH_STATUS_BIND) {
                        held = true;
                        break;
                    }
                }
            }
            if (held) {
                if (ext->i[0] != 0) { ext->i[0] = 0; ext->i[1] = 0; remove_buff_by_key(b, e, sh_key_hash("ab:rush")); }
            } else if (ext->i[0] == 0) {
                if (e->blocked_by < 0) { ext->i[0] = 1; ext->i[1] = 0; ext->f[0] = 0.0; }
            } else if (ext->i[1] < 25) {
                ext->f[0] += dt;
                if (ext->f[0] >= 0.5 - 1e-9) {
                    ext->f[0] -= 0.5;
                    ext->i[1]++;
                    double mul_v[SH_MUL_COUNT] = {0};
                    mul_v[SH_MUL_MOVE] = 1.0 + 0.5 * (double)ext->i[1];
                    add_simple_buff(b, e, sh_key_hash("ab:rush"), INFINITY, true, false, 0,
                                    0, NULL, (1u << SH_MUL_MOVE), mul_v, SH_REFRESH_REPLACE, 1);
                }
            }
            break;
        }
        case SH_EK_PASSENGER_BUS:
        case SH_EK_PASSENGER_CAMEL:
            passenger_bus_tick(ctx, b, eslot, ext);
            break;
        case SH_EK_CHIMERA: {
            ext->tick_acc += dt;
            if (ext->tick_acc >= 0.25 - 1e-9) {
                ext->tick_acc -= 0.25;
                if (!(ext->flags & SH_EEXT_FLAG_COMBAT_ON) && is_on_terrain(b, e, SH_TERRAIN_INFECTION)) {
                    ext->flags |= SH_EEXT_FLAG_COMBAT_ON;
                    ext->atk_dmg_type_override = SH_DMG_ARTS;
                }
                if (ext->flags & SH_EEXT_FLAG_COMBAT_ON) {
                    ext->aura_acc += 0.25;
                    bool pulse = (ext->aura_acc >= 0.5 - 1e-9);
                    if (pulse) ext->aura_acc -= 0.5;
                    double r2 = 1.2 * 1.2 + 1e-6;
                    double mul_v[SH_MUL_COUNT] = {0};
                    mul_v[SH_MUL_SP_RECOVERY] = 0.2;
                    for (int32_t i = 0; i < b->ally_count; i++) {
                        int32_t as = b->ally_slots[i];
                        ShUnit *u = &b->units[as];
                        if (!u->alive || !u->deployed || dist2_pts(u->x, u->y, e->x, e->y) > r2) continue;
                        add_aura_buff(b, u, sh_key_hash("ab:originium"), 0.25, 0, NULL,
                                      (1u << SH_MUL_SP_RECOVERY), mul_v, 0, true);
                        if (pulse && b->time - ctx->ally_chimera_at[as] >= 0.5 - 1e-6) {
                            ctx->ally_chimera_at[as] = b->time;
                            hurt_ally(b, eslot, as, 50.0, SH_DMG_TRUE, true);
                        }
                    }
                }
            }
            break;
        }
        case SH_EK_RAGER: {
            ext->dot_acc += dt;
            if (ext->dot_acc >= 1.0 - 1e-9) {
                ext->dot_acc -= 1.0;
                sh_deal_damage(b, -1, eslot, 500.0, SH_DMG_TRUE, 1.0, 0, 0, 0, 0, true);
            }
            break;
        }
        case SH_EK_DSEED: {
            ext->dot_acc += dt;
            if (ext->dot_acc >= 1.0 - 1e-9) {
                ext->dot_acc -= 1.0;
                sh_deal_hp_lose(b, -1, eslot, es->max_hp * 0.1);
            }
            break;
        }
        case SH_EK_SYUFO: {
            if (!(ext->flags & SH_EEXT_FLAG_CRAWL) &&
                (es->flags & (SH_FLAG_STUN | SH_FLAG_FREEZE | SH_FLAG_SLEEP | SH_FLAG_GROUNDBIND))) {
                ShHookCtx sc; sh_hook_ctx_init(&sc); sc.target_slot = eslot; sc.status = SH_STATUS_STUN;
                hook_status_applied(b, &sc, ctx);
            }
            break;
        }
        case SH_EK_PARROT: {
            if ((es->flags & SH_FLAG_FREEZE) && !(ext->flags & SH_EEXT_FLAG_CHILL_PENDING)) {
                ext->flags |= SH_EEXT_FLAG_CHILL_PENDING;
            }
            if (!(ext->flags & SH_EEXT_FLAG_GROUNDED) &&
                (es->flags & (SH_FLAG_STUN | SH_FLAG_SLEEP | SH_FLAG_GROUNDBIND))) {
                ShHookCtx sc; sh_hook_ctx_init(&sc); sc.target_slot = eslot; sc.status = SH_STATUS_STUN;
                hook_status_applied(b, &sc, ctx);
                break;
            }
            if ((ext->flags & SH_EEXT_FLAG_CHILL_PENDING) && !(es->flags & SH_FLAG_FREEZE)) {
                ext->flags &= ~SH_EEXT_FLAG_CHILL_PENDING;
                sh_unit_apply_status(b, e, SH_STATUS_STUN, 0.05, 0.0, -1);
                if (!(ext->flags & SH_EEXT_FLAG_GROUNDED)) {
                    ShHookCtx sc; sh_hook_ctx_init(&sc); sc.target_slot = eslot; sc.status = SH_STATUS_STUN;
                    hook_status_applied(b, &sc, ctx);
                }
            }
            if ((ext->flags & SH_EEXT_FLAG_GROUNDED) && !(es->flags & (SH_FLAG_STUN | SH_FLAG_GROUNDBIND))) {
                ext->flags &= ~SH_EEXT_FLAG_GROUNDED;
                remove_buff_by_key(b, e, sh_key_hash("ab:parrotDown"));
                remove_buff_by_key(b, e, sh_key_hash("ab:parrotRun"));
                set_float_flag(b, e, true);
                sh_enemies_full_set_form(ctx, b, eslot, SH_EFORM_HOVER);
            }
            break;
        }
        case SH_EK_HLCHGR: {
            ext->tick_acc += dt;
            if (ext->tick_acc >= 6.0 - 1e-9 && ext->i[0] < 5) {
                ext->tick_acc -= 6.0;
                ext->i[0]++;
                const ShUnitBase *ub = sh_unit_base_ro(b, e);
                double add_v[SH_ADD_COUNT] = {0};
                add_v[SH_ADD_MOVE_FLAT] = 0.2 * (ub ? ub->move_speed : 1.0);
                add_v[SH_ADD_ATK_PCT] = 0.2;
                add_simple_buff(b, e, sh_key_hash("ab:enhance"), INFINITY, true, false, 0,
                                (1u << SH_ADD_MOVE_FLAT) | (1u << SH_ADD_ATK_PCT), add_v,
                                0, NULL, SH_REFRESH_STACK, 5);
            }
            break;
        }
        case SH_EK_CRSHD: {
            if (e->blocked_by >= 0 && valid_slot(b, e->blocked_by) && b->units[e->blocked_by].alive) {
                double dx = b->units[e->blocked_by].x - e->x;
                if (fabs(dx) > 1e-6) ext->facing = (dx > 0.0) ? 1 : -1;
            } else {
                double dx = e->x - prev_x;
                if (fabs(dx) > 1e-6) ext->facing = (dx > 0.0) ? 1 : -1;
            }
            ext->dot_acc += dt;
            if (ext->dot_acc >= 1.0 - 1e-9) {
                ext->dot_acc -= 1.0;
                if (e->blocked_by >= 0 && valid_slot(b, e->blocked_by)) {
                    elem_ally(ctx, b, eslot, e->blocked_by, SH_ELEM_NEURAL, es->atk * 0.15);
                }
            }
            break;
        }
        case SH_EK_YMGTOP: {
            bool spinning = (ext->f[0] > b->time);
            if (spinning && move_extra > 0.05) {
                ext->f[0] = 0.0;
                spinning = false;
            }
            if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                b->spawns[e->spawn_idx].profile.no_attack = spinning;
            }
            if (spinning && !is_silenced(b, e) && !(es->flags & (SH_FLAG_STUN | SH_FLAG_SLEEP | SH_FLAG_DISARM))) {
                ext->aura_acc += dt;
                if (ext->aura_acc >= 1.0 - 1e-9) {
                    ext->aura_acc -= 1.0;
                    int32_t area[SH_MAX_ALLIES];
                    int32_t na = collect_area_allies(b, e, e->x, e->y, 1.0, true, area, SH_MAX_ALLIES);
                    for (int32_t i = 0; i < na; i++) hurt_ally(b, eslot, area[i], es->atk * 1.2, SH_DMG_PHYS, false);
                }
            }
            break;
        }
        case SH_EK_POMPEII: {
            if (e->blocked_by < 0) { ext->f[0] = 0.0; break; }
            if (es->flags & (SH_FLAG_STUN | SH_FLAG_FREEZE | SH_FLAG_SLEEP | SH_FLAG_LEVITATE)) break;
            ext->f[0] += dt;
            if (ext->f[0] + 1e-9 >= 10.0) {
                ext->f[0] = 0.0;
                int32_t area[SH_MAX_ALLIES];
                int32_t na = collect_area_allies(b, e, e->x, e->y, 1.4, true, area, SH_MAX_ALLIES);
                for (int32_t i = 0; i < na; i++) hurt_ally(b, eslot, area[i], 1000.0, SH_DMG_ARTS, false);
            }
            break;
        }
        case SH_EK_BALLOON: {
            if (ext->f[0] > 0.0 && b->time >= ext->f[0] - 1e-9) {
                ext->f[0] = 0.0;
                double mul_v[SH_MUL_COUNT] = {0};
                mul_v[SH_MUL_MOVE] = 0.1;
                add_simple_buff(b, e, sh_key_hash("ab:landing"), 1.333, false, false,
                                SH_FLAG_UNBLOCKABLE, 0, NULL, (1u << SH_MUL_MOVE), mul_v, SH_REFRESH_REPLACE, 1);
            }
            break;
        }
        case SH_EK_AXETRO: {
            if (isfinite(ext->f[0]) && b->time - ext->f[0] >= 4.0 - 1e-9) {
                ext->f[0] = -INFINITY;
                remove_buff_by_key(b, e, sh_key_hash("ab:axeStack"));
            }
            break;
        }
        case SH_EK_FLKING: {
            for (int32_t p = 0; p < b->player_count; p++) {
                b->players[p].dp -= 0.5 * b->cfg.dp_per_sec * dt;
                if (b->players[p].dp < 0.0) b->players[p].dp = 0.0;
            }
            ext->aura_acc += dt;
            if (ext->aura_acc >= 0.5 - 1e-9) {
                ext->aura_acc -= 0.5;
                double mul_v[SH_MUL_COUNT] = {0};
                mul_v[SH_MUL_ATK] = 0.5; mul_v[SH_MUL_DEF] = 0.5;
                double rd_v[SH_MUL_COUNT] = {0};
                rd_v[SH_MUL_REDEPLOY] = 2.0;
                for (int32_t i = 0; i < b->ally_count; i++) {
                    ShUnit *u = &b->units[b->ally_slots[i]];
                    if (!u->alive || !u->deployed) continue;
                    add_aura_buff(b, u, sh_key_hash("ab:tombstone"), 0.5, 0, NULL,
                                  (1u << SH_MUL_ATK) | (1u << SH_MUL_DEF), mul_v, 0, true);
                    add_simple_buff(b, u, sh_key_hash("ab:tombRedeploy"), 0.6, true, false, 0,
                                    0, NULL, (1u << SH_MUL_REDEPLOY), rd_v, SH_REFRESH_REPLACE, 1);
                }
            }
            break;
        }
        case SH_EK_SMGRD: {
            ext->aura_acc += dt;
            if (ext->aura_acc >= 0.5 - 1e-9) {
                ext->aura_acc -= 0.5;
                int32_t r0 = iround_coord(e->y), c0 = iround_coord(e->x);
                double add_v[SH_ADD_COUNT] = {0};
                add_v[SH_ADD_ASPD] = -50.0;
                for (int32_t i = 0; i < b->ally_count; i++) {
                    ShUnit *u = &b->units[b->ally_slots[i]];
                    if (!u->alive || !u->deployed) continue;
                    if (abs((int)u->tile_r - (int)r0) <= 1 && abs((int)u->tile_c - (int)c0) <= 1) {
                        add_aura_buff(b, u, sh_key_hash("ab:blackFog"), 0.5, (1u << SH_ADD_ASPD), add_v, 0, NULL, 0, true);
                    }
                }
            }
            break;
        }
        case SH_EK_MCMSTR: {
            if (ext->phase >= 2) {
                ext->dot_acc += dt;
                if (ext->dot_acc >= 1.0 - 1e-9) {
                    ext->dot_acc -= 1.0;
                    sh_deal_damage(b, -1, eslot, enemy_bb(ctx, e, "bird_run.damage", 1300.0),
                                   SH_DMG_TRUE, 1.0, 0, 0, 0, 0, true);
                }
            }
            break;
        }
        case SH_EK_XI: {
            if (ext->i[0] != 0 && b->time >= ext->f[2] - 1e-9) {
                ext->i[0] = 0;
                int32_t sidx = sh_unit_find_buff(b, e, sh_key_hash("ab:xiShield"));
                if (sidx >= 0 && b->buff_pool && b->buff_pool[e->buff_ids[sidx]].shield > 1e-6) {
                    remove_buff_by_key(b, e, sh_key_hash("ab:xiShield"));
                    int32_t area[SH_MAX_ALLIES];
                    int32_t na = collect_area_allies(b, e, e->x, e->y, 3.0, false, area, SH_MAX_ALLIES);
                    for (int32_t i = 0; i < na; i++) hurt_ally(b, eslot, area[i], es->atk * ext->f[3], SH_DMG_ARTS, false);
                }
            }
            break;
        }
        case SH_EK_WLFMSTER: {
            if (ext->phase >= 2) {
                double add_v[SH_ADD_COUNT] = {0};
                add_v[SH_ADD_ASPD] = -50.0;
                for (int32_t i = 0; i < b->ally_count; i++) {
                    ShUnit *u = &b->units[b->ally_slots[i]];
                    if (aura_selectable(b, u) && dist_pts(u->x, u->y, e->x, e->y) <= 1.5 + 1e-9) {
                        add_aura_buff(b, u, sh_key_hash("ab:ancientAwe"), 0.2, (1u << SH_ADD_ASPD), add_v, 0, NULL, 0, true);
                    }
                }
            } else if (ext->skill_count > 0) {
                int32_t active_fc = 0;
                for (int32_t i = 0; i < SH_ENEMY_FULL_MAX_DOTS; i++) {
                    if (ctx->dots[i].active && ctx->dots[i].kind == SH_EDOT_FEAR_CAGE &&
                        ctx->dots[i].src_slot == eslot) active_fc++;
                }
                if (active_fc < ext->i[0]) {
                    ext->skills[0].left -= 5.0 * (double)(ext->i[0] - active_fc);
                    if (active_fc == 0) ext->f[3] = b->time + 7.0;
                }
                if (active_fc > 0 || b->time < ext->f[3]) {
                    ext->skills[0].left += dt; /* 静默 pauses SP */
                }
                ext->i[0] = active_fc;
            }
            break;
        }
        case SH_EK_MPPLAI: {
            if (ext->phase >= 2 && ext->i[0] == 1) {
                bool on = (unit_hp_ratio(b, e) < 0.5);
                if (on != (ext->i[1] != 0)) {
                    ext->i[1] = on ? 1 : 0;
                    if (on) {
                        double add_v[SH_ADD_COUNT] = {0};
                        add_v[SH_ADD_ATK_PCT] = 1.0;
                        add_simple_buff(b, e, sh_key_hash("ab:anger"), INFINITY, true, true, 0,
                                        (1u << SH_ADD_ATK_PCT), add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
                    } else {
                        remove_buff_by_key(b, e, sh_key_hash("ab:anger"));
                    }
                }
            }
            break;
        }
        case SH_EK_XDELK: {
            if (ext->i[0] != 0) {
                int32_t ts = ext->i[1];
                if (move_extra > 0.05 || (es->flags & SH_FLAG_STUN) || !valid_slot(b, ts) ||
                    !b->units[ts].alive || e->blocked_by != ts) {
                    ext->i[0] = 0;
                    remove_buff_by_key(b, e, sh_key_hash("ab:elkCharge"));
                } else if (b->time + 1e-9 >= ext->f[0] && !unbalanced_now(b, e)) {
                    ext->i[0] = 0;
                    remove_buff_by_key(b, e, sh_key_hash("ab:elkCharge"));
                    hurt_ally(b, eslot, ts, es->atk * 2.0, SH_DMG_PHYS, false);
                    if (b->units[ts].alive) sh_unit_apply_status(b, &b->units[ts], SH_STATUS_STUN, 5.0, 0.0, eslot);
                }
            }
            break;
        }
        case SH_EK_YUANZAI: {
            int32_t l = 0, r = 0;
            for (int32_t i = 0; i < b->ally_count; i++) {
                ShUnit *u = &b->units[b->ally_slots[i]];
                if (!u->alive || !u->deployed || u->kind != SH_KIND_OP) continue;
                if (u->x > e->x + 1e-6) r++;
                else if (u->x < e->x - 1e-6) l++;
            }
            if (r != l) ext->facing = (r > l) ? 1 : -1;
            break;
        }
        case SH_EK_CBJEDI:
        case SH_EK_REG_KRGRG: {
            if (!unbalanced_now(b, e)) { ext->dot_acc = 0.0; break; }
            double dmg = (ext->kind == SH_EK_CBJEDI) ? 400.0 : (reg ? reg->p[3] : 80.0);
            double iv = 0.066;
            ext->dot_acc += dt;
            int32_t guard = 0;
            while (ext->dot_acc >= iv - 1e-9 && e->alive && guard++ < 4) {
                ext->dot_acc -= iv;
                if (ext->kind == SH_EK_CBJEDI) sh_deal_damage(b, -1, eslot, dmg, SH_DMG_TRUE, 1.0, 0, 0, 0, 0, true);
                else sh_deal_hp_lose(b, -1, eslot, dmg);
            }
            break;
        }
        case SH_EK_YMGDS:
            if (move_extra > 0.05) sh_unit_apply_status(b, e, SH_STATUS_STUN, 3.0, 0.0, -1);
            break;
        case SH_EK_XDSNOW:
            if (move_extra > 0.05) {
                double dx = e->x - prev_x, dy = e->y - prev_y, d = sh_hypot(dx, dy);
                if (d > 1e-6) {
                    int32_t cr = iround_coord(e->y + (dy / d) * 0.6);
                    int32_t cc = iround_coord(e->x + (dx / d) * 0.6);
                    const ShGrid *g = sh_battle_grid_ro(b);
                    if (g && (!sh_grid_in_bounds(cr, cc) || g->tiles[cr * SH_COLS + cc].height != SH_HEIGHT_LOW ||
                              !sh_grid_ground_passable(g, cr, cc, false))) {
                        sh_deal_damage(b, -1, eslot, 5000.0, SH_DMG_TRUE, 1.0, 0, 0, 0, 0, true);
                    }
                }
            }
            break;
        case SH_EK_XDPENG:
            if (move_extra > 0.05 && !(ext->flags & SH_EEXT_FLAG_FIRST_DONE)) {
                ext->flags |= SH_EEXT_FLAG_FIRST_DONE;
                if (e->spawn_idx >= 0 && b->spawns && e->spawn_idx < b->spawn_count) {
                    b->spawns[e->spawn_idx].profile.no_attack = true;
                }
                double mul_v[SH_MUL_COUNT] = {0};
                mul_v[SH_MUL_MOVE] = 3.0;
                add_simple_buff(b, e, sh_key_hash("ab:noEgg"), INFINITY, true, true, SH_FLAG_UNBLOCKABLE,
                                0, NULL, (1u << SH_MUL_MOVE), mul_v, SH_REFRESH_REPLACE, 1);
            }
            break;

        /* ---- OFFICIAL BOSSES ---- */
        case SH_EK_BOSS_HELM: {
            if (!(ext->flags & SH_EEXT_FLAG_LOW_HP_DONE) && unit_hp_ratio(b, e) < 0.2) {
                ext->flags |= SH_EEXT_FLAG_LOW_HP_DONE;
                ext->phase = 2;
                ctx->boss_phase_shifts++;
                double mul_v[SH_MUL_COUNT] = {0};
                mul_v[SH_MUL_PHYS_TAKEN] = 0.5; mul_v[SH_MUL_ARTS_TAKEN] = 0.5;
                add_simple_buff(b, e, sh_key_hash("boss:helmGuard"), INFINITY, true, true, 0,
                                0, NULL, (1u << SH_MUL_PHYS_TAKEN) | (1u << SH_MUL_ARTS_TAKEN), mul_v, SH_REFRESH_REPLACE, 1);
            }
            break;
        }
        case SH_EK_BOSS_BLADE: {
            if (ext->phase == 1 && can_cast_enemy(b, e, false)) {
                if (step_toward_pos(e, ext->f[2], ext->f[3], es->move_speed * SH_MOVE_SCALE * dt)) {
                    int32_t leader = find_nearest_enemy_kind(b, eslot, ctx, SH_EK_BOSS_HELM);
                    stun_blast_3x3(ctx, b, leader >= 0 ? leader : eslot, eslot,
                                   iround_coord(ext->f[3]), iround_coord(ext->f[2]), 10.0, 200.0, 10.0);
                    ext->phase = 3;
                    spawn_child_enemy(ctx, b, e, ext->enemy_key, ext->f[0], ext->f[1], true, true,
                                      1.0, 0.0, 0, -1, 0, e->hp, 0.0);
                    sh_battle_kill_unit(b, eslot, -1);
                    return;
                }
            }
            break;
        }
        case SH_EK_BOSS_SHELL: {
            if (ext->i[0] == 0 && (ext->f[0] != 0.0 || ext->f[1] != 0.0)) {
                if (step_toward_pos(e, ext->f[0], ext->f[1], es->move_speed * SH_MOVE_SCALE * dt)) {
                    ext->i[0] = 1;
                    int32_t credit = (ext->link_slot >= 0 && unit_alive_at(b, ext->link_slot, ext->link_id))
                                         ? ext->link_slot : eslot;
                    stun_blast_3x3(ctx, b, credit, eslot, iround_coord(ext->f[1]), iround_coord(ext->f[0]),
                                   10.0, 400.0, 10.0);
                    sh_battle_kill_unit(b, eslot, -1);
                    return;
                }
            }
            break;
        }
        case SH_EK_BOSS_GUN: {
            if (e->route_idx >= 0 && b->routes) {
                ShRoute *rt = &b->routes[e->route_idx];
                if (rt->leg_count >= 2 && rt->leg_idx >= rt->leg_count - 1) {
                    rt->leg_idx = 0; rt->wait_left = 0.0;
                    invalidate_enemy_route(b, e);
                }
            }
            if (ext->i[2] != 0 && !unbalanced_now(b, e)) {
                double sp = (es->move_speed + 2.0) * SH_MOVE_SCALE * dt;
                double ox = e->x, oy = e->y;
                bool arrived = step_toward_pos(e, ext->f[0], ext->f[1], sp);
                const ShGrid *g = sh_battle_grid_ro(b);
                if (g && !sh_grid_ground_passable(g, e->tile_r, e->tile_c, false)) { e->x = ox; e->y = oy; }
                int32_t area[SH_MAX_ALLIES];
                int32_t na = collect_area_allies(b, e, e->x, e->y, SH_EF_CHARGE_RADIUS, false, area, SH_MAX_ALLIES);
                double sc = (ext->flags & SH_EEXT_FLAG_HIDDEN_VARIANT) ? 1.5 : 1.2;
                for (int32_t i = 0; i < na; i++) {
                    int32_t as = area[i];
                    if (as < 32 && !(ext->i[3] & (1 << as))) {
                        ext->i[3] |= (1 << as);
                        hurt_ally(b, eslot, as, es->atk * sc, SH_DMG_PHYS, false);
                    }
                }
                if (arrived || b->time >= ext->f[2] || (e->x == ox && e->y == oy)) {
                    ext->i[2] = 0;
                    remove_buff_by_key(b, e, sh_key_hash("boss:charge"));
                    invalidate_enemy_route(b, e);
                }
            }
            if (ext->flags & SH_EEXT_FLAG_HIDDEN_VARIANT) {
                ext->aura_acc += dt;
                if (ext->aura_acc >= 1.0 - 1e-9) {
                    ext->aura_acc -= 1.0;
                    for (int32_t i = 0; i < b->enemy_count; i++) {
                        int32_t os = b->enemy_slots[i];
                        ShEnemyExtState *ox = sh_enemies_full_get_ext(ctx, b, os);
                        if (!ox || !is_spring_kind(ox->kind) || !b->units[os].alive) continue;
                        for (int32_t j = 0; j < b->ally_count; j++) {
                            int32_t as = b->ally_slots[j];
                            ShUnit *u = &b->units[as];
                            if (u->alive && u->deployed &&
                                seg_dist(u->x, u->y, e->x, e->y, b->units[os].x, b->units[os].y) <= SH_EF_LINK_WIDTH) {
                                hurt_ally(b, eslot, as, 100.0, SH_DMG_PHYS, true);
                            }
                        }
                    }
                }
            }
            break;
        }
        case SH_EK_BOSS_SPRING_ARTS:
        case SH_EK_BOSS_SPRING_ELEM:
        case SH_EK_BOSS_SPRING_HITS: {
            if (e->route_idx >= 0 && b->routes) {
                ShRoute *rt = &b->routes[e->route_idx];
                if (rt->leg_count >= 2 && rt->leg_idx >= rt->leg_count - 1) {
                    rt->leg_idx = 0; rt->wait_left = 0.0;
                    invalidate_enemy_route(b, e);
                }
            }
            if (ext->kind == SH_EK_BOSS_SPRING_ARTS && ext->spring_up) {
                int32_t sidx = sh_unit_find_buff(b, e, sh_key_hash("boss:springShield"));
                if (sidx < 0 || !b->buff_pool || b->buff_pool[e->buff_ids[sidx]].shield <= 1e-6) {
                    boss_spring_drop(ctx, b, eslot, ext);
                }
            }
            if (!ext->spring_up && b->time - ext->spring_down_at >= 25.0 - 1e-9) {
                boss_spring_raise(ctx, b, eslot, ext);
            }
            if (ext->i[2] != 0 && !unbalanced_now(b, e)) {
                int32_t gslot = (ext->link_slot >= 0 && unit_alive_at(b, ext->link_slot, ext->link_id))
                                    ? ext->link_slot : find_nearest_enemy_kind(b, eslot, ctx, SH_EK_BOSS_GUN);
                if (gslot >= 0) {
                    step_toward_pos(e, b->units[gslot].x, b->units[gslot].y,
                                    es->move_speed * ext->f[1] * SH_MOVE_SCALE * dt);
                }
                int32_t area[SH_MAX_ALLIES];
                int32_t na = collect_area_allies(b, e, e->x, e->y, SH_EF_CHARGE_RADIUS, false, area, SH_MAX_ALLIES);
                for (int32_t i = 0; i < na; i++) {
                    if (area[i] < 32 && !(ext->i[3] & (1 << area[i]))) {
                        ext->i[3] |= (1 << area[i]);
                        hurt_ally(b, eslot, area[i], es->atk, SH_DMG_PHYS, false);
                    }
                }
                if (b->time >= ext->f[0] - 1e-9) {
                    ext->i[2] = 0; ext->i[3] = 0;
                    remove_buff_by_key(b, e, sh_key_hash("boss:dash"));
                    invalidate_enemy_route(b, e);
                }
            }
            break;
        }
        case SH_EK_BOSS_PIPE:
        case SH_EK_BOSS_STRING: {
            bool is_pipe = (ext->kind == SH_EK_BOSS_PIPE);
            if (is_pipe) {
                bool low = (unit_hp_ratio(b, e) < 0.5);
                if (low && sh_unit_find_buff(b, e, sh_key_hash("boss:pipeEvade")) < 0) {
                    double add_v[SH_ADD_COUNT] = {0};
                    add_v[SH_ADD_DODGE_PHYS] = 0.1; add_v[SH_ADD_DODGE_ARTS] = 0.1;
                    add_simple_buff(b, e, sh_key_hash("boss:pipeEvade"), INFINITY, true, false, 0,
                                    (1u << SH_ADD_DODGE_PHYS) | (1u << SH_ADD_DODGE_ARTS), add_v,
                                    0, NULL, SH_REFRESH_REPLACE, 1);
                } else if (!low) {
                    remove_buff_by_key(b, e, sh_key_hash("boss:pipeEvade"));
                }
            }
            double iv = (unit_hp_ratio(b, e) < 0.5) ? 20.0 : 40.0;
            ext->f[0] += dt;
            if (ext->f[0] >= iv - 1e-9) {
                ext->f[0] = 0.0;
                ShRouteSpec rspec;
                memset(&rspec, 0, sizeof(rspec));
                rspec.allow_diagonal = false;
                double sx = 10.0, sy = 5.0;
                if (b->player_count < 2) {
                    /* act1autochess_h07_03_s / h08_03_s extraRoute[0]: [5,10] -> [1,3] */
                    rspec.leg_count = 1;
                    rspec.legs[0] = (ShRouteLeg){ .type = SH_LEG_MOVE, .r = 1, .c = 3 };
                } else if (ext->kind == SH_EK_BOSS_STRING || (ext->flags & SH_EEXT_FLAG_HIDDEN_VARIANT)) {
                    /* act1autochess_h08_03 extraRoute[0]: [5,10] -> [1,17] -> disappear -> wait 3 -> appear [5,10] -> [1,3] */
                    rspec.leg_count = 5;
                    rspec.legs[0] = (ShRouteLeg){ .type = SH_LEG_MOVE,      .r = 1, .c = 17 };
                    rspec.legs[1] = (ShRouteLeg){ .type = SH_LEG_DISAPPEAR, .r = 1, .c = 17 };
                    rspec.legs[2] = (ShRouteLeg){ .type = SH_LEG_WAIT,      .r = 1, .c = 17, .wait_time = 3.0 };
                    rspec.legs[3] = (ShRouteLeg){ .type = SH_LEG_APPEAR,    .r = 5, .c = 10 };
                    rspec.legs[4] = (ShRouteLeg){ .type = SH_LEG_MOVE,      .r = 1, .c = 3 };
                } else {
                    /* act1autochess_h07_03 extraRoute[0]: [5,10] -> [1,3] -> disappear -> wait 1 -> appear [5,10] -> [1,17] */
                    rspec.leg_count = 5;
                    rspec.legs[0] = (ShRouteLeg){ .type = SH_LEG_MOVE,      .r = 1, .c = 3 };
                    rspec.legs[1] = (ShRouteLeg){ .type = SH_LEG_DISAPPEAR, .r = 1, .c = 3 };
                    rspec.legs[2] = (ShRouteLeg){ .type = SH_LEG_WAIT,      .r = 1, .c = 3, .wait_time = 1.0 };
                    rspec.legs[3] = (ShRouteLeg){ .type = SH_LEG_APPEAR,    .r = 5, .c = 10 };
                    rspec.legs[4] = (ShRouteLeg){ .type = SH_LEG_MOVE,      .r = 1, .c = 17 };
                }
                spawn_child_enemy_route(ctx, b, e, "enemy_9023_acdums", sx, sy, false, false,
                                        1.0, 0.0, 0, eslot, is_pipe ? 0 : 1, 0.0, 0.0, &rspec);
            }
            if (can_cast_enemy(b, e, false)) {
                ext->f[1] += dt;
                if (ext->f[1] >= es->interval - 1e-9 && b->time >= ext->held_until - 1e-9) {
                    int32_t echoes[16];
                    int32_t en = 0;
                    int32_t want_gold = is_pipe ? 0 : 1;
                    for (int32_t i = 0; i < b->enemy_count && en < 16; i++) {
                        int32_t os = b->enemy_slots[i];
                        ShEnemyExtState *ox = sh_enemies_full_get_ext(ctx, b, os);
                        if (ox && ox->kind == SH_EK_BOSS_ECHO && ox->i[0] == want_gold && b->units[os].alive) {
                            echoes[en++] = os;
                        }
                    }
                    if (en > 0) {
                        ext->f[1] = 0.0;
                        ShEnemySkillSlot *cast = attack_turn_skill_try(ctx, b, eslot, ext, false);
                        if (cast) {
                            ext->held_until = b->time + cast->clip;
                        } else {
                            int32_t pick = echoes[sh_rng_int(&b->rng, en)];
                            e->last_attack_at = b->time;
                            e->stat_attacks++;
                            echo_on_hit(ctx, b, pick);
                        }
                    }
                }
            }
            break;
        }
        case SH_EK_BOSS_QUINTUS: {
            double lost = 1.0 - unit_hp_ratio(b, e);
            int32_t new_stage = -1;
            if (ext->phase == 0 && (lost >= 0.33 - 1e-9 || b->time - ext->f[0] >= 75.0 - 1e-9)) new_stage = 1;
            else if (ext->phase == 1 && (lost >= 0.66 - 1e-9 || b->time - ext->f[1] >= 200.0 - 1e-9)) new_stage = 2;
            if (new_stage > 0) {
                ext->phase = (uint8_t)new_stage;
                ext->f[1] = b->time;
                ctx->boss_phase_shifts++;
                double add_v[SH_ADD_COUNT] = {0};
                add_v[SH_ADD_ATK_PCT] = (new_stage == 1) ? 0.4 : 0.7;
                add_simple_buff(b, e, sh_key_hash("boss:grow"), INFINITY, true, true, 0,
                                (1u << SH_ADD_ATK_PCT), add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
                /* Reset skill cooldowns to new stage's icd/cd */
                if (new_stage == 1) {
                    ext->skills[0].cd = 35.0; ext->skills[0].left = 15.0;
                    ext->skills[1].cd = 40.0; ext->skills[1].left = 4.0;
                    ext->skills[2].cd = 35.0; ext->skills[2].left = 10.0;
                } else {
                    ext->skills[0].cd = 3.5;  ext->skills[0].left = 1.0;
                    ext->skills[1].cd = 40.0; ext->skills[1].left = 13.0;
                    ext->skills[2].cd = 18.0; ext->skills[2].left = 15.0;
                    ext->skills[3].cd = 100.0; ext->skills[3].left = 200.0;
                }
            }
            break;
        }
        case SH_EK_BOSS_LUCIEN:
        case SH_EK_BOSS_PHANTOM: {
            if (ext->kind == SH_EK_BOSS_LUCIEN && e->route_idx >= 0 && b->routes) {
                ShRoute *rt = &b->routes[e->route_idx];
                if (rt->leg_count >= 2 && rt->leg_idx >= rt->leg_count - 1) {
                    rt->leg_idx = 0; rt->wait_left = 0.0;
                    invalidate_enemy_route(b, e);
                }
            }
            bool on = (e->blocked_by < 0);
            if (on != (ext->i[0] != 0)) {
                ext->i[0] = on ? 1 : 0;
                if (on) {
                    double prob = (b->cfg.has_shared_boss && ctx->ds != NULL) ? 0.2 : enemy_bb(ctx, e, "evade.prob", 0.4);
                    double add_v[SH_ADD_COUNT] = {0};
                    add_v[SH_ADD_DODGE_PHYS] = prob; add_v[SH_ADD_DODGE_ARTS] = prob;
                    add_simple_buff(b, e, sh_key_hash("boss:evade"), INFINITY, true, false, 0,
                                    (1u << SH_ADD_DODGE_PHYS) | (1u << SH_ADD_DODGE_ARTS), add_v,
                                    0, NULL, SH_REFRESH_REPLACE, 1);
                } else {
                    remove_buff_by_key(b, e, sh_key_hash("boss:evade"));
                }
            }
            break;
        }
        case SH_EK_BOSS_LION: {
            if (ext->phase < 2 && unit_hp_ratio(b, e) <= 0.5 + 1e-9) {
                ext->phase = 2;
                ctx->boss_phase_shifts++;
                double add_v[SH_ADD_COUNT] = {0};
                add_v[SH_ADD_DEF_PCT] = 1.0;
                add_v[SH_ADD_RES_FLAT] = 45.0;
                add_simple_buff(b, e, sh_key_hash("boss:advance"), INFINITY, true, true, 0,
                                (1u << SH_ADD_DEF_PCT) | (1u << SH_ADD_RES_FLAT), add_v,
                                0, NULL, SH_REFRESH_REPLACE, 1);
            }
            if (can_cast_enemy(b, e, false)) {
                ext->sp += dt;
                /* Check equipment on field for 莫非王土 */
                int32_t eqs[16];
                int32_t en = 0;
                for (int32_t i = 0; i < b->enemy_count && en < 16; i++) {
                    int32_t os = b->enemy_slots[i];
                    ShEnemyExtState *ox = sh_enemies_full_get_ext(ctx, b, os);
                    if (ox && ox->kind == SH_EK_BOSS_EQUIP && b->units[os].alive) eqs[en++] = os;
                }
                /* Sort equipment oldest-first by spawn_seq (id) so slice(-want) always picks the latest */
                for (int32_t i = 1; i < en; i++) {
                    int32_t key_s = eqs[i];
                    int32_t key_seq = b->units[key_s].spawn_seq;
                    int32_t j = i - 1;
                    while (j >= 0 && b->units[eqs[j]].spawn_seq > key_seq) {
                        eqs[j + 1] = eqs[j];
                        j--;
                    }
                    eqs[j + 1] = key_s;
                }
                if (en == 0) {
                    ext->f[0] = -1.0;
                } else {
                    if (ext->f[0] < 0.0) ext->f[0] = b->time + 2.0;
                    if (b->time >= ext->f[0] - 1e-9) {
                        int32_t want = (ext->phase >= 2) ? 2 : 1;
                        int32_t start = (en > want) ? (en - want) : 0;
                        for (int32_t i = start; i < en; i++) {
                            int32_t qs = eqs[i];
                            ShUnit *q = &b->units[qs];
                            const char *ek = ctx->ext[qs].enemy_key;
                            if (strcmp(ek, "enemy_10028_vtswd") == 0) {
                                int32_t cands[SH_MAX_ALLIES];
                                int32_t nc = collect_targets_near(b, e, e->x, e->y, 3.4, true, cands, SH_MAX_ALLIES);
                                if (nc > 0) hurt_ally(b, eslot, cands[sh_rng_int(&b->rng, nc)], es->atk * 2.0, SH_DMG_PHYS, false);
                            } else if (strcmp(ek, "enemy_10029_vtshld") == 0) {
                                ext->vest_side = (q->x > e->x + 1e-6) ? 1.0 : -1.0;
                                ext->vest_cut = 0.8;
                                ShBuff bf;
                                memset(&bf, 0, sizeof(bf));
                                bf.key_hash = sh_key_hash("boss:vest");
                                bf.source_uid = eslot; bf.duration = INFINITY;
                                bf.stacks = 1; bf.max_stacks = 1; bf.refresh = SH_REFRESH_REPLACE;
                                bf.persist = true; bf.visible = true; bf.shield = 5000.0;
                                sh_unit_add_buff(b, e, &bf);
                            } else if (strcmp(ek, "enemy_10030_vtwand") == 0) {
                                ext->flags |= SH_EEXT_FLAG_WAND_ARMED;
                            }
                            sh_battle_kill_unit(b, qs, -1);
                        }
                        ext->f[0] = b->time + 25.0;
                    }
                }
            }
            break;
        }
        case SH_EK_BOSS_DEER: {
            if (ext->phase < 2 && unit_hp_ratio(b, e) < 0.5) {
                ext->phase = 2;
                ctx->boss_phase_shifts++;
                double dr = (b->cfg.has_shared_boss && b->player_count >= 2)
                                ? 0.3
                                : enemy_bb(ctx, e, "Madness.damage_resistance", 0.6);
                double take = clamp01(1.0 - dr);
                double mul_v[SH_MUL_COUNT] = {0};
                mul_v[SH_MUL_PHYS_TAKEN] = take; mul_v[SH_MUL_ARTS_TAKEN] = take;
                add_simple_buff(b, e, sh_key_hash("boss:madness"), INFINITY, true, true, 0,
                                0, NULL, (1u << SH_MUL_PHYS_TAKEN) | (1u << SH_MUL_ARTS_TAKEN), mul_v, SH_REFRESH_REPLACE, 1);
            }
            if (can_cast_enemy(b, e, false)) {
                ext->f[0] += dt;
                if (ext->f[0] >= es->interval - 1e-9 && b->time >= ext->held_until - 1e-9) {
                    int32_t cands[SH_MAX_ALLIES];
                    int32_t nc = collect_all_targets(b, e, cands, SH_MAX_ALLIES);
                    if (nc > 0) {
                        sort_fair_order(ctx, b, e, cands, nc);
                        ext->f[0] = 0.0;
                        ShEnemySkillSlot *cast = attack_turn_skill_try(ctx, b, eslot, ext, false);
                        if (cast) {
                            ext->held_until = b->time + cast->clip;
                        } else {
                            int32_t cols[2] = { -1, -1 };
                            int32_t cn = 0;
                            int32_t want = (ext->phase >= 2) ? 2 : 1;
                            for (int32_t i = 0; i < nc && cn < want; i++) {
                                int32_t col = b->units[cands[i]].tile_c;
                                if (cn == 0 || cols[0] != col) cols[cn++] = col;
                            }
                            for (int32_t k = 0; k < cn; k++) {
                                for (int32_t j = 0; j < b->ally_count; j++) {
                                    int32_t as = b->ally_slots[j];
                                    ShUnit *u = &b->units[as];
                                    if (u->tile_c == cols[k] && area_selectable(b, e, u)) {
                                        /* 冰凌 is a normal attack (isAttack: true) */
                                        hurt_ally_ex(b, eslot, as, es->atk, SH_DMG_PHYS, 0.0, false, false);
                                    }
                                }
                            }
                            e->last_attack_at = b->time;
                            e->stat_attacks++;
                        }
                    }
                }
            }
            break;
        }

        /* ---- REGULATION ENEMIES ---- */
        case SH_EK_REG_LTNCLR: {
            if (e->blocked_by < 0) {
                ext->tick_acc += dt;
                if (ext->tick_acc >= 1.0 - 1e-9) {
                    ext->tick_acc -= 1.0;
                    if (ext->i[0] < 30) ext->i[0]++;
                    double add_v[SH_ADD_COUNT] = {0};
                    add_v[SH_ADD_ATK_FLAT] = 30.0 * (double)ext->i[0];
                    add_simple_buff(b, e, sh_key_hash("reg:boost"), INFINITY, true, false, 0,
                                    (1u << SH_ADD_ATK_FLAT), add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
                }
            }
            break;
        }
        case SH_EK_REG_LRWZRD: {
            if (ext->i[1] != 0) {
                ext->f[0] += dt;
                if (ext->f[0] >= 1.0 - 1e-9) {
                    ext->f[0] -= 1.0;
                    ext->f[1] += ext->f[3];
                    if (ext->f[1] > ext->f[2]) ext->f[1] = ext->f[2];
                    int32_t fa[SH_MAX_ALLIES];
                    int32_t nf = collect_field_allies(b, e, false, fa, SH_MAX_ALLIES);
                    double dmg = es->atk * ext->f[4] * (1.0 + ext->f[1]);
                    bool horiz = (ext->i[2] != 0);
                    for (int32_t i = 0; i < nf; i++) {
                        ShUnit *u = &b->units[fa[i]];
                        if (horiz ? (fabs(u->y - ext->f[5]) < 0.5) : (fabs(u->x - ext->f[5]) < 0.5)) {
                            hurt_ally(b, eslot, fa[i], dmg, SH_DMG_ARTS, false);
                        }
                    }
                    if (ext->f[1] + 1e-9 >= ext->f[2]) ext->i[1] = 0;
                }
            } else if (ext->i[0] < 3 && can_cast_enemy(b, e, false)) {
                /* Capture nearest Soul Vortex within range */
                for (int32_t i = 0; i < b->enemy_count; i++) {
                    int32_t os = b->enemy_slots[i];
                    if (os != eslot && b->units[os].alive &&
                        strcmp(ctx->ext[os].enemy_key, "enemy_1428_lrsoul") == 0 &&
                        dist_pts(b->units[os].x, b->units[os].y, e->x, e->y) <= 1.7 + 1e-9) {
                        ext->i[0]++;
                        sh_battle_kill_unit(b, os, -1);
                        break;
                    }
                }
            }
            break;
        }
        case SH_EK_REG_LRMZRD: {
            if (ext->i[0] > 0) {
                ext->f[0] += 2.0 * dt;
                double fx = e->x + cos(ext->f[0]);
                double fy = e->y + sin(ext->f[0]);
                int32_t area[SH_MAX_ALLIES];
                int32_t na = collect_area_allies(b, e, fx, fy, 0.4, false, area, SH_MAX_ALLIES);
                if (na > 0) {
                    hurt_ally(b, eslot, area[0], es->atk * (reg ? reg->p[1] : 1.0), SH_DMG_ARTS, false);
                    ext->i[0]--;
                }
            }
            break;
        }
        case SH_EK_REG_DSUPLY: {
            if (is_silenced(b, e) || e->hidden) break;
            int32_t n = 0;
            for (int32_t i = 0; i < b->enemy_count; i++) {
                int32_t os = b->enemy_slots[i];
                if (b->units[os].alive && !b->units[os].hidden &&
                    strcmp(ctx->ext[os].enemy_key, ext->enemy_key) == 0 && !is_silenced(b, &b->units[os])) n++;
            }
            if (n > 5) n = 5;
            if (n > 0) {
                double add_v[SH_ADD_COUNT] = {0};
                add_v[SH_ADD_ATK_PCT] = 0.1 * (double)n;
                for (int32_t i = 0; i < b->enemy_count; i++) {
                    int32_t os = b->enemy_slots[i];
                    ShEnemyExtState *ox = sh_enemies_full_get_ext(ctx, b, os);
                    if (ox && (ox->flags & SH_EEXT_FLAG_REBORN_CREATION) && b->units[os].alive) {
                        ox->f[2] = 0.1 * (double)n;
                        add_simple_buff(b, &b->units[os], sh_key_hash("reg:dsuply:1"), 0.1, false, false, 0,
                                        (1u << SH_ADD_ATK_PCT), add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
                    }
                }
            }
            break;
        }
        case SH_EK_REG_DKLORD: {
            if (reg && reg->child_key) {
                int32_t n = 0;
                for (int32_t i = 0; i < b->enemy_count; i++) {
                    int32_t os = b->enemy_slots[i];
                    if (b->units[os].alive && strcmp(ctx->ext[os].enemy_key, reg->child_key) == 0) n++;
                }
                if (n > 6) n = 6;
                if (n > 0) {
                    double add_v[SH_ADD_COUNT] = {0};
                    add_v[SH_ADD_ATK_PCT] = reg->p[1] * (double)n;
                    add_simple_buff(b, e, sh_key_hash("reg:lord"), 0.35, false, false, 0,
                                    (1u << SH_ADD_ATK_PCT), add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
                }
            }
            break;
        }
        case SH_EK_REG_MHBOAR: {
            bool held = ((es->flags & (SH_FLAG_STUN | SH_FLAG_FREEZE | SH_FLAG_LEVITATE | SH_FLAG_BIND)) != 0u);
            if (held) {
                if (ext->i[0] != 0) { ext->i[0] = 0; ext->i[2] = 0; remove_buff_by_key(b, e, sh_key_hash("reg:boarRush")); }
            } else if (ext->i[0] == 0 && e->blocked_by < 0) {
                ext->i[0] = 1; ext->i[1] = 0; ext->i[2] = 0; ext->f[0] = 0.0;
            }
            if (ext->i[0] != 0 && ext->i[1] < 35) {
                ext->f[0] += dt;
                if (ext->f[0] >= 0.333 - 1e-9) {
                    ext->f[0] -= 0.333;
                    ext->i[1]++;
                    if ((double)ext->i[1] * 0.333 >= 3.0 - 1e-9) {
                        ext->i[2]++;
                        double mul_v[SH_MUL_COUNT] = {0};
                        mul_v[SH_MUL_MOVE] = 1.0 + 0.333 * (double)ext->i[2];
                        add_simple_buff(b, e, sh_key_hash("reg:boarRush"), INFINITY, true, false, 0,
                                        0, NULL, (1u << SH_MUL_MOVE), mul_v, SH_REFRESH_REPLACE, 1);
                    }
                }
            }
            if (e->moving) {
                int32_t area[SH_MAX_ALLIES];
                int32_t na = collect_area_allies(b, e, e->x, e->y, 0.5, false, area, SH_MAX_ALLIES);
                for (int32_t i = 0; i < na; i++) {
                    if (b->units[area[i]].ground && area[i] < 32 && !(ext->i[3] & (1 << area[i]))) {
                        ext->i[3] |= (1 << area[i]);
                        hurt_ally(b, eslot, area[i], es->move_speed * 800.0, SH_DMG_PHYS, false);
                    }
                }
            }
            break;
        }
        case SH_EK_REG_MNCTUR: {
            if (ext->i[0] == 2) {
                bool still = ((es->flags & (SH_FLAG_STUN | SH_FLAG_BIND | SH_FLAG_GROUNDBIND)) != 0u) || unbalanced_now(b, e);
                bool arrived = false;
                if (!still) {
                    double ox = e->x, oy = e->y;
                    arrived = step_toward_pos(e, ext->f[0], ext->f[1], es->move_speed * SH_MOVE_SCALE * dt);
                    const ShGrid *g = sh_battle_grid_ro(b);
                    if (g && !sh_grid_ground_passable(g, e->tile_r, e->tile_c, false)) { e->x = ox; e->y = oy; arrived = true; }
                }
                int32_t area[SH_MAX_ALLIES];
                int32_t na = collect_area_allies(b, e, e->x, e->y, 0.45, true, area, SH_MAX_ALLIES);
                if (na > 0) {
                    hurt_ally(b, eslot, area[0], es->atk * 2.0, SH_DMG_PHYS, false);
                    ext->i[0] = 0;
                    remove_buff_by_key(b, e, sh_key_hash("reg:mncturRun"));
                } else if (arrived) {
                    ext->i[0] = 0;
                    remove_buff_by_key(b, e, sh_key_hash("reg:mncturRun"));
                }
            }
            break;
        }
        case SH_EK_REG_ACBLK: {
            double add_v[SH_ADD_COUNT] = {0};
            add_v[SH_ADD_BLOCK_CNT] = -1.0;
            for (int32_t i = 0; i < b->ally_count; i++) {
                ShUnit *u = &b->units[b->ally_slots[i]];
                if (u->kind == SH_KIND_OP && aura_selectable(b, u) &&
                    dist_pts(u->x, u->y, e->x, e->y) <= 1.8 + 1e-9) {
                    add_aura_buff(b, u, sh_key_hash("reg:blockdown"), 0.25, (1u << SH_ADD_BLOCK_CNT), add_v, 0, NULL, 0, true);
                }
            }
            break;
        }

        /* ---- REGULATION BOSSES ---- */
        case SH_EK_REGBOSS_MECH: {
            if (!(ext->flags & SH_EEXT_FLAG_HIDDEN_VARIANT) && ext->phase < 2 && unit_hp_ratio(b, e) < 0.5) {
                ext->phase = 2;
                ctx->boss_phase_shifts++;
                reg_mech_spawn_armors(ctx, b, eslot);
            }
            break;
        }
        case SH_EK_REGBOSS_ARMOR: {
            if ((ext->flags & SH_EEXT_FLAG_ARMOR_LAUNCHED) && !(ext->flags & SH_EEXT_FLAG_ARMOR_STOPPED)) {
                if (ext->i[1] == 0) {
                    ext->i[1] = 1;
                    remove_buff_by_key(b, e, sh_key_hash("reg:hold"));
                    add_simple_buff(b, e, sh_key_hash("reg:flyhold"), INFINITY, true, false,
                                    SH_FLAG_NO_MOVE, 0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
                }
                double dir = (ext->i[0] == -1) ? -1.0 : 1.0;
                double drift = 0.0;
                double cap = 0.5 * dt;
                double pend = ext->f[3];
                double take = (fabs(pend) < cap) ? fabs(pend) : cap;
                if (take > 0.0) {
                    double sgn = (pend > 0.0) ? 1.0 : -1.0;
                    ext->f[3] = pend - sgn * take;
                    drift = sgn * take;
                }
                e->x += dir * 5.0 * dt + drift;
                e->tile_c = (int16_t)iround_coord(e->x);
                bool edge = (e->x < 0.2 || e->x > (double)SH_COLS - 1.2);
                if (edge) {
                    ext->flags |= SH_EEXT_FLAG_ARMOR_STOPPED;
                    int32_t area[SH_MAX_ALLIES];
                    int32_t na = collect_area_allies(b, e, e->x, e->y, 0.9, false, area, SH_MAX_ALLIES);
                    for (int32_t i = 0; i < na; i++) hurt_ally(b, eslot, area[i], es->atk, SH_DMG_PHYS, false);
                }
                if (ext->link_slot >= 0 && unit_alive_at(b, ext->link_slot, ext->link_id) &&
                    dist_pts(e->x, e->y, b->units[ext->link_slot].x, b->units[ext->link_slot].y) < 0.7) {
                    reg_mech_kill_armors(ctx, b, ext->link_id);
                    return;
                }
            }
            /* Bound ASPD-100 between pair of launched Armors */
            if (ext->link_id > 0) {
                double min_x = INFINITY, max_x = -INFINITY;
                int32_t launched = 0;
                for (int32_t i = 0; i < b->enemy_count; i++) {
                    int32_t os = b->enemy_slots[i];
                    ShEnemyExtState *ox = sh_enemies_full_get_ext(ctx, b, os);
                    if (ox && ox->kind == SH_EK_REGBOSS_ARMOR && ox->link_id == ext->link_id &&
                        (ox->flags & SH_EEXT_FLAG_ARMOR_LAUNCHED) && b->units[os].alive) {
                        launched++;
                        if (b->units[os].x < min_x) min_x = b->units[os].x;
                        if (b->units[os].x > max_x) max_x = b->units[os].x;
                    }
                }
                if (launched >= 2) {
                    double add_v[SH_ADD_COUNT] = {0};
                    add_v[SH_ADD_ASPD] = -100.0;
                    for (int32_t i = 0; i < b->ally_count; i++) {
                        ShUnit *u = &b->units[b->ally_slots[i]];
                        if (u->alive && u->x > min_x && u->x < max_x) {
                            add_simple_buff(b, u, sh_key_hash("reg:bound"), 0.35, false, true, 0,
                                            (1u << SH_ADD_ASPD), add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
                        }
                    }
                }
            }
            break;
        }
        case SH_EK_REGBOSS_SPIDER: {
            if (!can_cast_enemy(b, e, false)) break;
            ext->f[0] += dt;
            if (ext->f[0] >= es->interval - 1e-9) {
                int32_t cands[SH_MAX_ALLIES];
                int32_t nc = collect_all_targets(b, e, cands, SH_MAX_ALLIES);
                if (nc > 0) {
                    ext->f[0] = 0.0;
                    for (int32_t i = 1; i < nc; i++) {
                        int32_t k = cands[i], j = i - 1;
                        while (j >= 0 && b->units[cands[j]].hp < b->units[k].hp) { cands[j + 1] = cands[j]; j--; }
                        cands[j + 1] = k;
                    }
                    int32_t max_t = (ext->flags & SH_EEXT_FLAG_HIDDEN_VARIANT) ? 4 : 3;
                    for (int32_t i = 0; i < nc && i < max_t; i++) {
                        int32_t as = cands[i];
                        hurt_ally(b, eslot, as, es->atk, SH_DMG_PHYS, false);
                        if ((ext->flags & SH_EEXT_FLAG_HIDDEN_VARIANT) && b->units[as].alive) {
                            ShEnemyAllyDot *d = find_or_alloc_dot(ctx, as, b->units[as].deploy_seq,
                                                                  SH_EDOT_POISON, sh_key_hash("reg:poison"));
                            if (d) {
                                d->src_slot = eslot; d->src_id = e->id;
                                d->dmg_type = SH_DMG_ARTS; d->time_left = 5.0;
                                d->interval = 1.0; d->acc = 0.0; d->amount = 50.0;
                            }
                        }
                    }
                    e->last_attack_at = b->time;
                    e->stat_attacks++;
                }
            }
            break;
        }
        case SH_EK_REGBOSS_WEB: {
            ext->dot_acc += dt;
            if (ext->dot_acc >= 1.0 - 1e-9) {
                ext->dot_acc -= 1.0;
                sh_deal_hp_lose(b, -1, eslot, es->max_hp * 0.04);
            }
            if (!e->alive) return;
            uint32_t bk = sh_key_hash("reg:bind") ^ (uint32_t)e->id;
            double add_v[SH_ADD_COUNT] = {0};
            add_v[SH_ADD_BLOCK_CNT] = -99.0;
            for (int32_t i = 0; i < b->ally_count; i++) {
                ShUnit *u = &b->units[b->ally_slots[i]];
                if (u->alive && fabs(u->x - e->x) < 0.5 && fabs(u->y - e->y) < 0.5) {
                    add_simple_buff(b, u, bk, 25.0, false, true, SH_FLAG_DISARM | SH_FLAG_SILENCE,
                                    (1u << SH_ADD_BLOCK_CNT), add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
                }
            }
            break;
        }
        case SH_EK_REGBOSS_EEL: {
            uint32_t ksh = sh_key_hash("reg:shield");
            if (e->blocked_by >= 0) {
                if (sh_unit_find_buff(b, e, ksh) >= 0) {
                    remove_buff_by_key(b, e, ksh);
                    ext->i[0] = 1; /* boost next attack */
                }
            } else if (sh_unit_find_buff(b, e, ksh) < 0) {
                double dr = (ext->flags & SH_EEXT_FLAG_HIDDEN_VARIANT) ? 0.7 : 0.4;
                double mul_v[SH_MUL_COUNT] = {0};
                mul_v[SH_MUL_PHYS_TAKEN] = 1.0 - dr; mul_v[SH_MUL_ARTS_TAKEN] = 1.0 - dr;
                add_simple_buff(b, e, ksh, INFINITY, true, true, 0, 0, NULL,
                                (1u << SH_MUL_PHYS_TAKEN) | (1u << SH_MUL_ARTS_TAKEN), mul_v, SH_REFRESH_REPLACE, 1);
            }
            if (ext->flags & SH_EEXT_FLAG_HIDDEN_VARIANT) {
                ext->aura_acc += dt;
                if (ext->aura_acc >= 30.0 - 1e-9) {
                    ext->aura_acc -= 30.0;
                    /* Weather: strike crowded tile (>= 2 allies on same tile) */
                    int32_t best_r = -1, best_c = -1, best_n = 1;
                    for (int32_t i = 0; i < b->ally_count; i++) {
                        ShUnit *u = &b->units[b->ally_slots[i]];
                        if (!u->alive) continue;
                        int32_t cnt = 0;
                        for (int32_t j = 0; j < b->ally_count; j++) {
                            ShUnit *v = &b->units[b->ally_slots[j]];
                            if (v->alive && v->tile_r == u->tile_r && v->tile_c == u->tile_c) cnt++;
                        }
                        if (cnt > best_n) { best_n = cnt; best_r = u->tile_r; best_c = u->tile_c; }
                    }
                    if (best_n >= 2) {
                        for (int32_t i = 0; i < b->ally_count; i++) {
                            int32_t as = b->ally_slots[i];
                            if (b->units[as].alive && b->units[as].tile_r == best_r && b->units[as].tile_c == best_c) {
                                hurt_ally(b, eslot, as, es->atk, SH_DMG_ARTS, false);
                                elem_ally(ctx, b, eslot, as, SH_ELEM_NEURAL, es->atk * 0.4);
                            }
                        }
                    }
                }
            }
            break;
        }
        case SH_EK_REGBOSS_BEAST: {
            if (!(ext->flags & SH_EEXT_FLAG_OVERLOAD) && unit_hp_ratio(b, e) < 0.5) {
                ext->flags |= SH_EEXT_FLAG_OVERLOAD;
                ext->phase = 2;
                ctx->boss_phase_shifts++;
                e->block_weight = 1;
                double add_v[SH_ADD_COUNT] = {0};
                double mul_v[SH_MUL_COUNT] = {0};
                add_v[SH_ADD_ATK_PCT] = 0.5;
                mul_v[SH_MUL_MOVE] = 2.0;
                add_simple_buff(b, e, sh_key_hash("reg:overload"), INFINITY, true, true, 0,
                                (1u << SH_ADD_ATK_PCT), add_v, (1u << SH_MUL_MOVE), mul_v, SH_REFRESH_REPLACE, 1);
                sh_enemies_full_set_form(ctx, b, eslot, SH_EFORM_OVERLOAD);
            }
            ext->aura_acc += dt;
            if (ext->aura_acc >= 2.5 - 1e-9) {
                ext->aura_acc -= 2.5;
                int32_t area[SH_MAX_ALLIES];
                int32_t na = collect_area_allies(b, e, e->x, e->y, 1.6, false, area, SH_MAX_ALLIES);
                for (int32_t i = 0; i < na; i++) hurt_ally(b, eslot, area[i], es->atk, SH_DMG_PHYS, false);
            }
            break;
        }
        case SH_EK_REGBOSS_TAIL: {
            ext->tick_acc += dt;
            if (ext->phase < 2 && ext->tick_acc >= 500.0 - 1e-9) {
                reg_tail_enter_form2(ctx, b, eslot, ext);
            }
            double r2 = 1.5 * 1.5 + 1e-6;
            for (int32_t i = 0; i < b->enemy_count; i++) {
                int32_t os = b->enemy_slots[i];
                if (os == eslot || !b->units[os].alive) continue;
                ShEnemyExtState *ox = sh_enemies_full_get_ext(ctx, b, os);
                if (ox && ox->kind == SH_EK_REGBOSS_BEAST) continue;
                if (dist2_pts(b->units[os].x, b->units[os].y, e->x, e->y) > r2) continue;
                /* ReturnToDust: absorb enemy -> LP -1, global arts 50%, +20% ATK stack (cap 20) */
                b->units[os].counted = false; b->units[os].in_total = false; b->units[os].lpr = 0;
                sh_battle_kill_unit(b, os, -1);
                sh_enemies_full_lp_loss(ctx, b, 1.0, eslot);
                for (int32_t j = 0; j < b->ally_count; j++) {
                    int32_t as = b->ally_slots[j];
                    if (b->units[as].alive) hurt_ally(b, eslot, as, es->atk * 0.5, SH_DMG_ARTS, true);
                }
                if (ext->i[0] < 20) ext->i[0]++;
                double add_v[SH_ADD_COUNT] = {0};
                add_v[SH_ADD_ATK_PCT] = 0.2 * (double)ext->i[0];
                add_simple_buff(b, e, sh_key_hash("reg:dust"), INFINITY, true, false, 0,
                                (1u << SH_ADD_ATK_PCT), add_v, 0, NULL, SH_REFRESH_REPLACE, 1);
            }
            break;
        }
        default:
            break;
    }

    if (!e->alive) return;

    /* Skill Cooldown & SP-driven Skill Execution */
    for (int32_t s = 0; s < ext->skill_count && e->alive; s++) {
        ShEnemySkillSlot *sk = &ext->skills[s];
        if (!sk->enabled) continue;
        if (sk->flags & SH_ESK_FLAG_SP_DRIVEN) {
            if (can_cast_enemy(b, e, (sk->flags & SH_ESK_FLAG_SILENCEABLE) != 0u)) {
                sk->acc += dt;
                if (sk->acc + 1e-9 >= sk->sp_cost && sk->sp_cost > 0.0 &&
                    enemy_skill_cond(ctx, b, eslot, ext, sk)) {
                    sk->acc = 0.0;
                    fire_enemy_skill(ctx, b, eslot, ext, sk);
                }
            }
        } else {
            sk->left -= dt;
            if (!(sk->flags & SH_ESK_FLAG_ATK_TURN) && sk->left <= 1e-9 &&
                can_cast_enemy(b, e, (sk->flags & SH_ESK_FLAG_SILENCEABLE) != 0u) &&
                enemy_skill_cond(ctx, b, eslot, ext, sk)) {
                fire_enemy_skill(ctx, b, eslot, ext, sk);
            }
        }
    }

    /* Keep stat_attacks watermark synced (attack-turn skills already fire in hook_before_attack) */
    if (e->alive && e->stat_attacks > ext->last_stat_attacks) {
        ext->last_stat_attacks = e->stat_attacks;
    }

    /* Own-turn attack-class skills (fire when attack ready with no swing) */
    if (ext->own_turn && e->alive && !e->swing_active && !(e->atk_cd > 0.0)) {
        if (!(es->flags & (SH_FLAG_FEAR | SH_FLAG_DISARM)) &&
            !((es->flags & SH_FLAG_TREMBLE) && e->blocked_by >= 0)) {
            ShEnemySkillSlot *cast = attack_turn_skill_try(ctx, b, eslot, ext, true);
            if (cast) {
                double iv = es->interval;
                e->atk_cd = (cast->clip > iv) ? cast->clip : iv;
            }
        }
    }
}

/* =========================================================================
 * Pending Spawn Meta Binding + Master Tick & Lifecycle Hooks
 * ========================================================================= */

static void apply_pending_meta_if_any(ShEnemyFullCtx *ctx, ShBattle *b, int32_t eslot) {
    ShUnit *e = &b->units[eslot];
    if (e->spawn_idx < 0) return;
    for (int32_t i = 0; i < SH_ENEMY_FULL_MAX_DELAYED; i++) {
        ShEnemyDelayed *m = &ctx->delayed[i];
        if (!m->active || m->kind != SH_EDELAY_INTERNAL_META || m->count != e->spawn_idx) continue;
        m->active = false;
        sh_enemies_full_attach_unit(ctx, b, eslot, m->spawn_key);
        ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, eslot);
        if (ext) {
            ext->link_slot = m->src_slot;
            ext->link_id = m->src_id;
            uint64_t ef = (uint64_t)m->extra;
            ext->flags |= ef;
            if (ext->kind == SH_EK_BOSS_ECHO) {
                ext->i[0] = m->target_slot;
            }
            if (ext->kind == SH_EK_BOSS_SHELL || (ef & (SH_EEXT_FLAG_DRONE_LINKED | SH_EEXT_FLAG_SPLIT_CHILD))) {
                ext->f[0] = m->x;
                ext->f[1] = m->y;
            }
            if (m->amount > 0.0) {
                double mul_v[SH_MUL_COUNT] = {0};
                mul_v[SH_MUL_MOVE] = m->amount;
                add_simple_buff(b, e, sh_key_hash("reg:fast"), INFINITY, true, false, 0,
                                0, NULL, (1u << SH_MUL_MOVE), mul_v, SH_REFRESH_REPLACE, 1);
            }
            if ((ef & SH_EEXT_FLAG_SPLIT_CHILD) && m->x > 0.0) {
                e->hp = sh_unit_stats_fast(b, e)->max_hp * clamp01(m->x);
                ext->last_hp = e->hp;
            }
            if (ext->kind == SH_EK_BOSS_ECHO && m->target_slot == 1) {
                set_echo_form(ctx, b, eslot, true);
            }
            if (ext->kind == SH_EK_BOSS_BLADE && m->x > 0.0) {
                double mhp = sh_unit_stats_fast(b, e)->max_hp;
                e->hp = (m->x < mhp) ? m->x : mhp;
                ext->last_hp = e->hp;
            }
            bool is_part_or_boss = e->is_boss ||
                (ext->kind == SH_EK_BOSS_BLADE || ext->kind == SH_EK_BOSS_SHELL ||
                 ext->kind == SH_EK_BOSS_SPRING_ARTS || ext->kind == SH_EK_BOSS_SPRING_ELEM ||
                 ext->kind == SH_EK_BOSS_SPRING_HITS || ext->kind == SH_EK_BOSS_STRING ||
                 ext->kind == SH_EK_BOSS_EQUIP || ext->kind == SH_EK_REGBOSS_GEAR ||
                 ext->kind == SH_EK_REGBOSS_ARMOR || ext->kind == SH_EK_REGBOSS_WEB ||
                 ext->kind == SH_EK_REGBOSS_TAIL);
            const ShEnemyDef *ed_c = (ctx->ds && e->def_id >= 0 && e->def_id < ctx->ds->enemy_count)
                                         ? &ctx->ds->enemies[e->def_id] : NULL;
            if (!is_part_or_boss && (!ed_c || !ed_c->not_count_in_total)) {
                e->in_total = true;
            }
        }
        break;
    }
}

static void hook_enemy_spawn(ShBattle *b, ShHookCtx *hc, void *user_ctx) {
    ShEnemyFullCtx *ctx = (ShEnemyFullCtx *)user_ctx;
    if (!ctx || !b || !hc) return;
    int32_t eslot = (hc->unit_slot >= 0) ? hc->unit_slot : hc->target_slot;
    if (!valid_slot(b, eslot) || b->units[eslot].side != SH_SIDE_ENEMY) return;
    apply_pending_meta_if_any(ctx, b, eslot);
    if (!sh_enemies_full_get_ext(ctx, b, eslot) && ctx->ds != NULL) {
        int32_t did = b->units[eslot].def_id;
        if (did >= 0 && did < ctx->ds->enemy_count) {
            sh_enemies_full_attach_unit(ctx, b, eslot, ctx->ds->enemies[did].key);
        }
    }
}

static _Thread_local double  tls_portal_wait[SH_MAX_UNITS];
static _Thread_local int32_t tls_portal_uid[SH_MAX_UNITS];

static void advance_hidden_portal_route(ShBattle *b, int32_t eslot, ShUnit *e, double dt) {
    if (!b || !e || !e->hidden || e->route_idx < 0 || !b->routes || eslot < 0 || eslot >= SH_MAX_UNITS) return;
    ShRoute *rt = &b->routes[e->route_idx];
    if (rt->finished || rt->leg_idx < 0 || rt->leg_idx >= rt->leg_count) return;
    const ShRouteSpec *rs = NULL;
    if (rt->spawn_idx >= 0) {
        if (b->shared_wave && rt->spawn_idx < b->shared_wave->count)
            rs = &b->shared_wave->entries[rt->spawn_idx].route;
        else if (b->spawns && rt->spawn_idx < b->spawn_count)
            rs = &b->spawns[rt->spawn_idx].route;
    }
    if (!rs) return;
    while (rt->leg_idx < rt->leg_count) {
        const ShRouteLeg *leg = &rs->legs[rt->leg_idx];
        rt->cur_leg_type = leg->type;
        if (leg->type == SH_LEG_WAIT) {
            if (tls_portal_uid[eslot] != e->id) {
                /* First tick hidden: battle.c already ticked wait_left once on DISAPPEAR */
                tls_portal_uid[eslot] = e->id;
                tls_portal_wait[eslot] = rt->wait_left;
                return;
            }
            if (rt->wait_left < tls_portal_wait[eslot] - 1e-12) {
                /* battle.c itself is advancing wait_left: do not double-tick */
                tls_portal_wait[eslot] = rt->wait_left;
                return;
            }
            if (rt->wait_left <= 0.0) rt->wait_left = leg->wait_time;
            rt->wait_left -= dt;
            if (rt->wait_left <= 1e-9) {
                rt->wait_left = 0.0;
                rt->leg_idx++;
                rt->plan_valid = false;
                if (rt->leg_idx < rt->leg_count) rt->cur_leg_type = rs->legs[rt->leg_idx].type;
                continue;
            }
            tls_portal_wait[eslot] = rt->wait_left;
            return;
        }
        if (leg->type == SH_LEG_APPEAR) {
            e->hidden = false;
            e->x = (double)leg->c;
            e->y = (double)leg->r;
            e->tile_r = leg->r;
            e->tile_c = leg->c;
            rt->leg_idx++;
            if (rt->leg_idx < rt->leg_count) rt->cur_leg_type = rs->legs[rt->leg_idx].type;
            invalidate_enemy_route(b, e);
            tls_portal_uid[eslot] = -1;
            return;
        }
        if (leg->type == SH_LEG_DISAPPEAR) {
            rt->leg_idx++;
            rt->plan_valid = false;
            continue;
        }
        break;
    }
}

static void try_portal_pickup_near_end(ShBattle *b, ShUnit *e, const ShEnemyExtState *ext, double dt) {
    if (!b || !e || !e->alive || e->hidden || e->is_boss || e->route_idx < 0 || !b->routes) return;
    if (ext && (ext->kind == SH_EK_BOSS_BLADE || ext->kind == SH_EK_BOSS_SHELL || ext->kind == SH_EK_BOSS_EQUIP)) return;
    ShRoute *rt = &b->routes[e->route_idx];
    if (rt->finished || rt->leg_count <= 0 || rt->leg_idx != rt->leg_count - 1) return;
    const ShRouteSpec *rs_ro = NULL;
    if (rt->spawn_idx >= 0) {
        if (b->shared_wave && rt->spawn_idx < b->shared_wave->count)
            rs_ro = &b->shared_wave->entries[rt->spawn_idx].route;
        else if (b->spawns && rt->spawn_idx < b->spawn_count)
            rs_ro = &b->spawns[rt->spawn_idx].route;
    }
    if (!rs_ro || rt->leg_idx >= rs_ro->leg_count) return;
    const ShRouteLeg *leg = &rs_ro->legs[rt->leg_idx];
    if (leg->type != SH_LEG_MOVE) return;
    const ShGrid *g = sh_battle_grid_ro(b);
    if (!g || !sh_grid_in_bounds(leg->r, leg->c)) return;
    if (g->tiles[leg->r * SH_COLS + leg->c].special != SH_SPECIAL_TELIN) return;
    const ShUnitStats *es = sh_unit_stats_fast(b, e);
    if (es->flags & (SH_FLAG_NO_MOVE | SH_FLAG_SELF_BOUND)) return;
    double step_r = es->move_speed * SH_MOVE_SCALE * dt * 2.5;
    double thresh = (step_r > 0.55) ? step_r : 0.55;
    if (dist_pts(e->x, e->y, (double)leg->c, (double)leg->r) > thresh) return;
    /* Compact finished prefix legs if needed so sh_portal_pickup has room for 4 appended legs */
    if (!b->shared_wave && b->spawns && rt->spawn_idx >= 0 && rt->spawn_idx < b->spawn_count &&
        rt->leg_count + 4 > SH_MAX_ROUTE_LEGS) {
        ShRouteSpec *rs = &b->spawns[rt->spawn_idx].route;
        rs->legs[0] = rs->legs[rt->leg_idx];
        rs->leg_count = 1;
        rt->leg_idx = 0;
        rt->leg_count = 1;
    }
    if (iround_coord(e->y) == leg->r && iround_coord(e->x) == leg->c) {
        (void)sh_portal_pickup(b, e);
    } else if (!b->shared_wave && b->spawns && rt->spawn_idx >= 0 && rt->spawn_idx < b->spawn_count &&
               rt->leg_count + 4 <= SH_MAX_ROUTE_LEGS) {
        /* Approaching telin at high speed: append portal legs right before arrival */
        const ShRect *R = &g->rect;
        bool has_out = false, has_end = false;
        int32_t out_r = 0, out_c = 0, end_r = 0, end_c = 0;
        double best_out_d = -1.0, best_end_d = INFINITY;
        for (int32_t tr = R->r0; tr <= R->r1; tr++) {
            for (int32_t tc = R->c0; tc <= R->c1; tc++) {
                uint8_t sp = g->tiles[tr * SH_COLS + tc].special;
                if (sp == SH_SPECIAL_TELOUT) {
                    double d = hypot((double)(tr - leg->r), (double)(tc - leg->c));
                    if (!has_out || d > best_out_d) { has_out = true; best_out_d = d; out_r = tr; out_c = tc; }
                } else if (sp == SH_SPECIAL_END) {
                    double d = hypot((double)(tr - leg->r), (double)(tc - leg->c));
                    if (!has_end || d < best_end_d) { has_end = true; best_end_d = d; end_r = tr; end_c = tc; }
                }
            }
        }
        if (has_out) {
            ShRouteSpec *rs = &b->spawns[rt->spawn_idx].route;
            int32_t idx = rt->leg_count;
            memset(&rs->legs[idx], 0, 3u * sizeof(ShRouteLeg));
            rs->legs[idx + 0].type = SH_LEG_DISAPPEAR;
            rs->legs[idx + 1].type = SH_LEG_WAIT;
            rs->legs[idx + 1].wait_time = SH_PORTAL_WAIT;
            rs->legs[idx + 2].type = SH_LEG_APPEAR;
            rs->legs[idx + 2].r = (int16_t)out_r;
            rs->legs[idx + 2].c = (int16_t)out_c;
            int32_t nc = idx + 3;
            if (has_end) {
                memset(&rs->legs[nc], 0, sizeof(ShRouteLeg));
                rs->legs[nc].type = SH_LEG_MOVE;
                rs->legs[nc].r = (int16_t)end_r;
                rs->legs[nc].c = (int16_t)end_c;
                nc++;
            }
            rs->leg_count = nc;
            rt->leg_count = (int16_t)nc;
            rt->tail_version = 0u;
            e->fast_walk_ready = false;
            e->rem_dist_valid = false;
        }
    }
}

static void hook_tick(ShBattle *b, ShHookCtx *hc, void *user_ctx) {
    ShEnemyFullCtx *ctx = (ShEnemyFullCtx *)user_ctx;
    if (!ctx || !b) return;
    double dt = (hc && hc->dt > 0.0) ? hc->dt : b->dt;

    /* 1. Detect dead previously-attached enemies whose death hook wasn't emitted directly.
     * Leaked / non-lethally removed enemies (hp > 0) are NOT killed and must NEVER trigger death spawns/booms! */
    for (int32_t s = 0; s < b->unit_count && s < SH_MAX_UNITS; s++) {
        ShEnemyExtState *ext = &ctx->ext[s];
        if (!ext->active || ext->death_fired) continue;
        if (b->units[s].id == ext->unit_id && !b->units[s].alive) {
            if (b->units[s].hp > 0.0) {
                ext->death_fired = true;
            } else {
                handle_enemy_death(ctx, b, s, ext, -1);
            }
        }
    }

    /* 2. Auto-attach newly spawned enemies & run per-enemy ticks */
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t eslot = b->enemy_slots[i];
        ShUnit *e = &b->units[eslot];
        if (!e->alive) continue;

        ShEnemyExtState *ext = sh_enemies_full_get_ext(ctx, b, eslot);
        if (!ext) {
            apply_pending_meta_if_any(ctx, b, eslot);
            ext = sh_enemies_full_get_ext(ctx, b, eslot);
            if (!ext && ctx->ds != NULL && e->def_id >= 0 && e->def_id < ctx->ds->enemy_count) {
                sh_enemies_full_attach_unit(ctx, b, eslot, ctx->ds->enemies[e->def_id].key);
                ext = sh_enemies_full_get_ext(ctx, b, eslot);
            }
        }
        if (!ext || ext->carrier_slot >= 0) continue;
        if (e->hidden) {
            advance_hidden_portal_route(b, eslot, e, dt);
            if (e->hidden && ext->kind != SH_EK_BOSS_SHELL) continue;
        } else {
            try_portal_pickup_near_end(b, e, ext, dt);
        }
        tick_enemy_unit(ctx, b, eslot, ext, dt);
    }

    /* 3. Tick zones, ally DoTs, delayed actions & salt cannons */
    tick_zones(ctx, b, dt);
    tick_ally_dots(ctx, b, dt);
    tick_delayed(ctx, b);
    tick_salt_cannons(ctx, b, dt);
}

static void hook_battle_end(ShBattle *b, ShHookCtx *hc, void *user_ctx) {
    (void)b; (void)hc; (void)user_ctx;
}

/* =========================================================================
 * Public Lifecycle & Attachment API
 * ========================================================================= */

ShEnemyExtState *sh_enemies_full_get_ext(ShEnemyFullCtx *ctx, const ShBattle *b, int32_t unit_slot) {
    if (!ctx || !valid_slot(b, unit_slot)) return NULL;
    ShEnemyExtState *ext = &ctx->ext[unit_slot];
    if (!ext->active || ext->unit_id != b->units[unit_slot].id) return NULL;
    return ext;
}

bool sh_enemies_full_attach_unit(ShEnemyFullCtx *ctx, ShBattle *b, int32_t unit_slot, const char *enemy_id) {
    if (!ctx || !valid_slot(b, unit_slot) || !enemy_id || !enemy_id[0]) return false;
    int32_t hidx = sh_enemies_full_lookup_handler(enemy_id);
    ShEnemyExtState *ext = &ctx->ext[unit_slot];
    int32_t saved_carrier_slot = -1;
    int32_t saved_carrier_id = 0;
    if (ext->active && ext->unit_id == b->units[unit_slot].id && ext->carrier_slot >= 0) {
        saved_carrier_slot = ext->carrier_slot;
        saved_carrier_id = ext->carrier_id;
    }
    memset(ext, 0, sizeof(*ext));
    ext->active = true;
    ext->unit_id = b->units[unit_slot].id;
    ext->handler_idx = hidx;
    ext->carrier_slot = saved_carrier_slot;
    ext->carrier_id = saved_carrier_id;
    ext->link_slot = -1;
    ext->prev_blocked_by = b->units[unit_slot].blocked_by;
    ext->atk_dmg_type_override = -1;
    ext->stealth_off_until = -INFINITY;
    ext->stealth_restore = SH_STEALTH_RESTORE;
    size_t len = strlen(enemy_id);
    if (len >= sizeof(ext->enemy_key)) len = sizeof(ext->enemy_key) - 1;
    memcpy(ext->enemy_key, enemy_id, len);
    ext->enemy_key[len] = '\0';
    if (unit_slot >= 0 && unit_slot < SH_MAX_UNITS) tls_portal_uid[unit_slot] = -1;
    sh_enemies_full_set_form(ctx, b, unit_slot, SH_EFORM_DEFAULT);

    if (hidx >= 0) {
        ext->family = (uint16_t)k_registry[hidx].family;
        ext->kind = (uint16_t)k_registry[hidx].kind;
        on_spawn_setup(ctx, b, unit_slot, ext);
    } else {
        /* Fallback: generic blackboard/ability_flags rules when unknown custom ID */
        ext->family = SH_EFAM_STATS_ONLY;
        ext->kind = SH_EK_STATS_ONLY;
        if (ctx->ds && b->units[unit_slot].def_id >= 0 && b->units[unit_slot].def_id < ctx->ds->enemy_count) {
            uint64_t abf = ctx->ds->enemies[b->units[unit_slot].def_id].ability_flags;
            if (abf & SH_EAB_STEALTH) apply_initial_stealth(b, &b->units[unit_slot], ext, -1.0);
            if (abf & SH_EAB_UNBLOCKABLE) {
                add_simple_buff(b, &b->units[unit_slot], sh_key_hash("ab:unblockable"), INFINITY, true, false,
                                SH_FLAG_UNBLOCKABLE, 0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
            }
            if (abf & SH_EAB_FLOAT) set_float_flag(b, &b->units[unit_slot], true);
        }
    }
    ctx->attached_units++;
    return true;
}

int32_t sh_enemies_full_spawn_salt_cannon(ShEnemyFullCtx *ctx, ShBattle *b,
                                          int32_t row, int32_t col, ShDir dir, double distance,
                                          double hp, double atk, double sp_cost,
                                          double init_sp, double sp_recovery) {
    if (!ctx || !b || !(sp_cost > 0.0) || !(sp_recovery > 0.0) || !(hp > 0.0)) return -1;
    static const int32_t DR[4] = { 1, 0, -1, 0 };
    static const int32_t DC[4] = { 0, 1, 0, -1 };
    int32_t d = ((int32_t)dir) & 3;
    double tx = (double)col + (double)DC[d] * distance;
    double ty = (double)row + (double)DR[d] * distance;

    ShSaltCannonRuntime *sc = NULL;
    for (int32_t i = 0; i < SH_ENEMY_FULL_MAX_CANNONS; i++) {
        if (!ctx->cannons[i].active) { sc = &ctx->cannons[i]; break; }
    }
    if (!sc) return -1;

    ShSpawnEntry sp;
    memset(&sp, 0, sizeof(sp));
    sp.time = b->time;
    sp.player_idx = 0;
    sp.def_id = -1;
    sp.x = (double)col;
    sp.y = (double)row;
    sp.motion = SH_MOTION_GROUND;
    sp.precounted = false;
    sp.block_weight = 1;
    sp.lpr = 0;
    sp.base = (ShUnitBase){
        .max_hp = hp, .atk = atk, .def = 0.0, .res = 0.0, .aspd = 100.0, .bat = 1.0,
        .move_speed = 0.0, .sp_recovery = sp_recovery, .taunt_level = -1.0, .mass_level = 10.0,
        .immunities = SH_IMMUNE_STUN | SH_IMMUNE_FROZEN | SH_IMMUNE_SLEEP | SH_IMMUNE_SILENCE |
                      SH_IMMUNE_LEVITATE | SH_IMMUNE_COLD | SH_IMMUNE_DISPLACE
    };
    sp.profile = (ShAttackProfile){ .no_attack = true, .max_targets = 0, .elem_id = -1 };
    sp.route.allow_diagonal = true;
    sp.route.leg_count = 1;
    sp.route.legs[0] = (ShRouteLeg){ .type = SH_LEG_WAIT, .r = (int16_t)row, .c = (int16_t)col, .wait_time = 99999.0 };
    int32_t sidx = sh_battle_add_spawn(b, &sp);
    if (sidx < 0) return -1;

    /* Advance 1 spawn pass if battle already started so unit exists immediately, or bind on tick */
    int32_t prev_cnt = b->unit_count;
    if (!b->started) sh_battle_start(b);
    if (b->unit_count == prev_cnt) sh_battle_step(b);
    int32_t slot = (b->unit_count > prev_cnt) ? (b->unit_count - 1) : -1;
    if (slot < 0) return -1;

    ShUnit *c = &b->units[slot];
    c->kind = SH_KIND_DEVICE;
    c->no_leak = true;
    c->in_total = false;
    c->counted = false;
    c->x = (double)col; c->y = (double)row;
    c->tile_r = (int16_t)row; c->tile_c = (int16_t)col;
    add_simple_buff(b, c, sh_key_hash("device:saltCannon"), INFINITY, true, false,
                    SH_FLAG_NO_MOVE | SH_FLAG_UNBLOCKABLE | SH_FLAG_NO_DISPLACE,
                    0, NULL, 0, NULL, SH_REFRESH_REPLACE, 1);
    ShGrid *g = sh_battle_grid_mut(b);
    if (g && sh_grid_in_bounds(row, col)) sh_grid_set_obstacle(g, row, col, true, SH_OB_BLOCK);

    sh_enemies_full_attach_unit(ctx, b, slot, "trap_196_cnnon");
    memset(sc, 0, sizeof(*sc));
    sc->active = true;
    sc->unit_slot = slot;
    sc->unit_id = c->id;
    sc->row = row;
    sc->col = col;
    sc->dir = (uint8_t)dir;
    sc->to_x = tx;
    sc->to_y = ty;
    sc->sp = (init_sp > 0.0) ? init_sp : 0.0;
    sc->sp_cost = sp_cost;
    sc->sp_recovery = sp_recovery;
    sc->blast_radius = SH_EF_CANNON_BLAST_RADIUS;
    sc->passenger_slot = -1;
    sc->flight_passenger_slot = -1;
    return slot;
}

bool sh_enemies_full_init(ShEnemyFullCtx *ctx, ShBattle *b, const ShDataStore *ds) {
    if (!ctx || !b) return false;
    memset(ctx, 0, sizeof(*ctx));
    ctx->battle = b;
    ctx->ds = ds;
    ctx->fair_turn = -1;
    tls_ability_dmg_depth = 0;
    for (int32_t i = 0; i < SH_MAX_UNITS; i++) {
        tls_portal_uid[i] = -1;
        tls_portal_wait[i] = 0.0;
        ctx->ally_polluted_at[i] = -INFINITY;
        ctx->ally_chimera_at[i] = -INFINITY;
        ctx->ext[i].carrier_slot = -1;
        ctx->ext[i].link_slot = -1;
        ctx->ext[i].handler_idx = -1;
        ctx->ext[i].atk_dmg_type_override = -1;
    }
    if (!b->hooks) {
        sh_hooks_init(&ctx->owned_bus);
        sh_battle_attach_hooks(b, &ctx->owned_bus);
        ctx->owns_bus = true;
        ctx->bus = &ctx->owned_bus;
    } else {
        ctx->bus = b->hooks;
        ctx->owns_bus = false;
    }
    ShHookBus *h = ctx->bus;
    int32_t n = 0;
    ctx->hook_handles[n++] = sh_hooks_on(h, SH_HOOK_ENEMY_SPAWN, hook_enemy_spawn, ctx, SH_EF_PRIO_ENEMY_SPAWN, -1, false);
    ctx->hook_handles[n++] = sh_hooks_on(h, SH_HOOK_HIT, hook_hit_out, ctx, SH_EF_PRIO_HIT_OUT, -1, false);
    ctx->hook_handles[n++] = sh_hooks_on(h, SH_HOOK_HIT, hook_chalice_share, ctx, SH_EF_PRIO_CHALICE_SHARE, -1, false);
    ctx->hook_handles[n++] = sh_hooks_on(h, SH_HOOK_HIT, hook_hit_in, ctx, SH_EF_PRIO_HIT_IN, -1, false);
    ctx->hook_handles[n++] = sh_hooks_on(h, SH_HOOK_DAMAGED, hook_damaged, ctx, SH_EF_PRIO_DISPATCH, -1, false);
    ctx->hook_handles[n++] = sh_hooks_on(h, SH_HOOK_BEFORE_ATTACK, hook_before_attack, ctx, SH_EF_PRIO_DISPATCH, -1, false);
    ctx->hook_handles[n++] = sh_hooks_on(h, SH_HOOK_ATTACK, hook_attack, ctx, SH_EF_PRIO_DISPATCH, -1, false);
    ctx->hook_handles[n++] = sh_hooks_on(h, SH_HOOK_BLOCKED, hook_blocked, ctx, SH_EF_PRIO_DISPATCH, -1, false);
    ctx->hook_handles[n++] = sh_hooks_on(h, SH_HOOK_KILL, hook_kill, ctx, SH_EF_PRIO_KILL, -1, false);
    ctx->hook_handles[n++] = sh_hooks_on(h, SH_HOOK_DEATH, hook_death, ctx, SH_EF_PRIO_DISPATCH, -1, false);
    ctx->hook_handles[n++] = sh_hooks_on(h, SH_HOOK_BEFORE_STATUS, hook_before_status, ctx, SH_EF_PRIO_DISPATCH, -1, false);
    ctx->hook_handles[n++] = sh_hooks_on(h, SH_HOOK_STATUS_APPLIED, hook_status_applied, ctx, SH_EF_PRIO_DISPATCH, -1, false);
    ctx->hook_handles[n++] = sh_hooks_on(h, SH_HOOK_ELEMENT_HIT, hook_element_hit_boss, ctx, SH_EF_PRIO_BOSS_EROSION, -1, false);
    ctx->hook_handles[n++] = sh_hooks_on(h, SH_HOOK_ELEMENT_BURST, hook_element_burst, ctx, SH_EF_PRIO_DISPATCH, -1, false);
    ctx->hook_handles[n++] = sh_hooks_on(h, SH_HOOK_HEAL, hook_heal_bleed, ctx, SH_EF_PRIO_HEAL_BLEED, -1, false);
    ctx->hook_handles[n++] = sh_hooks_on(h, SH_HOOK_HP_CHANGED, hook_cannon_hp_changed, ctx, SH_EF_PRIO_DISPATCH, -1, false);
    ctx->hook_handles[n++] = sh_hooks_on(h, SH_HOOK_FATAL, hook_cannon_fatal, ctx, SH_EF_PRIO_CANNON_FATAL, -1, false);
    ctx->hook_handles[n++] = sh_hooks_on(h, SH_HOOK_TICK, hook_tick, ctx, SH_EF_PRIO_DISPATCH, -1, false);
    ctx->hook_handles[n++] = sh_hooks_on(h, SH_HOOK_BATTLE_END, hook_battle_end, ctx, SH_EF_PRIO_DISPATCH, -1, false);
    ctx->hook_count = n;
    ctx->installed = true;
    ensure_registry_ht();
    return true;
}

ShEnemyFullCtx *sh_enemies_full_attach(ShBattle *b, const ShDataStore *ds) {
    if (!b) return NULL;
    ShEnemyFullCtx *ctx = (ShEnemyFullCtx *)calloc(1, sizeof(*ctx));
    if (!ctx) return NULL;
    if (!sh_enemies_full_init(ctx, b, ds)) {
        free(ctx);
        return NULL;
    }
    return ctx;
}

void sh_enemies_full_detach(ShEnemyFullCtx *ctx) {
    if (!ctx || !ctx->installed) return;
    if (ctx->bus) {
        for (int32_t i = 0; i < ctx->hook_count; i++) {
            sh_hooks_off(ctx->bus, ctx->hook_handles[i]);
        }
    }
    if (ctx->owns_bus) {
        if (ctx->battle && ctx->battle->hooks == &ctx->owned_bus) {
            sh_battle_attach_hooks(ctx->battle, NULL);
        }
        sh_hooks_destroy(&ctx->owned_bus);
        ctx->owns_bus = false;
    }
    ctx->hook_count = 0;
    ctx->installed = false;
}

void sh_enemies_full_destroy(ShEnemyFullCtx *ctx) {
    if (!ctx) return;
    sh_enemies_full_detach(ctx);
    free(ctx);
}
