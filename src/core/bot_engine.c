/* src/core/bot_engine.c — Pure-C23 Bitmask Formation Contact Repair & Zero-IPC Parallel Rehearsal Engine
 * Exact semantic parity with Stronghold-Protocol botFormationCandidates, rehearsal, and combat/trial. */

#include "stronghold/sh_bot.h"
#include <limits.h>
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * Part A: Bitmask Formation Contact Repair
 * ========================================================================= */

void sh_bot_route_init(ShBotRoute *route, bool fly, double n,
                       const int16_t *tiles, int32_t tile_count) {
    if (!route) return;
    memset(route, 0, sizeof(*route));
    route->fly = fly;
    route->n = n;
    if (!tiles || tile_count <= 0) return;
    int32_t cnt = tile_count < SH_TILES ? tile_count : SH_TILES;
    route->tile_count = cnt;
    for (int32_t i = 0; i < cnt; i++) {
        route->tiles[i] = tiles[i];
        sh_cover_set(route->tile_mask, (int32_t)tiles[i]);
    }
}

int32_t sh_bot_build_cover(const int32_t *rel_rc, int32_t rel_count,
                           int32_t r, int32_t c, ShDir dir, int32_t extend,
                           uint64_t out_cover[SH_BOT_COVER_WORDS]) {
    if (!out_cover) return 0;
    sh_cover_clear(out_cover);
    if (!rel_rc || rel_count <= 0) return 0;
    int32_t keys[SH_MAX_RANGE_CELLS];
    int32_t kn = sh_absolute_range_keys(rel_rc, rel_count, r, c, dir, extend,
                                        keys, SH_MAX_RANGE_CELLS);
    for (int32_t i = 0; i < kn; i++) {
        sh_cover_set(out_cover, keys[i]);
    }
    return kn;
}

static inline bool mask_is_nonzero(const uint64_t m[SH_BOT_COVER_WORDS]) {
    return (m[0] | m[1] | m[2] | m[3] | m[4] | m[5] | m[6]) != UINT64_C(0);
}

void sh_bot_formation_relations(const ShBotModel *model,
                                const ShBotUnit *units, int32_t unit_count,
                                ShBotRelations *out_rel) {
    if (!out_rel) return;
    int32_t nu = (units && unit_count > 0)
                 ? (unit_count < SH_BOT_MAX_UNITS ? unit_count : SH_BOT_MAX_UNITS)
                 : 0;
    int32_t nr = (model && model->route_count > 0)
                 ? (model->route_count < SH_BOT_MAX_ROUTES ? model->route_count : SH_BOT_MAX_ROUTES)
                 : 0;

    /* Initialize only active slices to keep inner refinement loop L1-hot */
    for (int32_t i = 0; i < nu; i++) {
        out_rel->active[i] = 0u;
        out_rel->healed[i] = 0u;
        for (int32_t ri = 0; ri < nr; ri++) {
            out_rel->contacts[i][ri] = -1;
        }
    }
    for (int32_t ri = 0; ri < nr; ri++) {
        out_rel->held[ri] = 0u;
        out_rel->air[ri] = 0.0;
    }
    out_rel->missing = 0;
    out_rel->inactive_attackers = 0;
    out_rel->exposure = 0.0;
    out_rel->rank[0] = 0.0;
    out_rel->rank[1] = 0.0;
    out_rel->rank[2] = 0.0;

    if (nu == 0) return;

    /* Pre-index roles in exact ascending unit order (preserves FP64 summation order) */
    int32_t healers[SH_BOT_MAX_UNITS];
    int32_t blockers[SH_BOT_MAX_UNITS];
    int32_t g_atks[SH_BOT_MAX_UNITS];
    int32_t a_atks[SH_BOT_MAX_UNITS];
    int32_t n_heals = 0, n_blocks = 0, n_gatks = 0, n_aatks = 0;

    for (int32_t i = 0; i < nu; i++) {
        const ShBotUnit *u = &units[i];
        if (u->is_heal) healers[n_heals++] = i;
        if (u->blocks && (uint32_t)u->key < (uint32_t)SH_TILES) blockers[n_blocks++] = i;
        if (u->attacks) {
            if (u->ground) g_atks[n_gatks++] = i;
            if (u->air)    a_atks[n_aatks++] = i;
        }
    }

    /* healed[i]: exists h != i with h.is_heal && cover_has(h, u[i].key) */
    if (n_heals > 0) {
        for (int32_t i = 0; i < nu; i++) {
            int32_t uk = (int32_t)units[i].key;
            if ((uint32_t)uk >= (uint32_t)SH_TILES) continue;
            for (int32_t hi = 0; hi < n_heals; hi++) {
                int32_t h = healers[hi];
                if (h != i && sh_cover_has(units[h].cover, uk)) {
                    out_rel->healed[i] = 1u;
                    break;
                }
            }
        }
    }

    int32_t missing = 0;
    double exposure = 0.0;

    for (int32_t ri = 0; ri < nr; ri++) {
        const ShBotRoute *rt = &model->routes[ri];
        int32_t tcnt = rt->tile_count;
        if (tcnt <= 0) continue;
        if (tcnt > SH_TILES) tcnt = SH_TILES;

        uint64_t tmp_rt_mask[SH_BOT_COVER_WORDS];
        const uint64_t *rt_mask = rt->tile_mask;
        if (!mask_is_nonzero(rt_mask)) {
            sh_cover_clear(tmp_rt_mask);
            for (int32_t t = 0; t < tcnt; t++) {
                sh_cover_set(tmp_rt_mask, (int32_t)rt->tiles[t]);
            }
            rt_mask = tmp_rt_mask;
        }

        /* Collect front blockers on non-flying routes */
        int32_t front_u[SH_BOT_MAX_UNITS];
        int32_t front_at[SH_BOT_MAX_UNITS];
        int32_t front_cnt = 0;
        int32_t min_at = tcnt - 1;

        if (!rt->fly && n_blocks > 0) {
            for (int32_t bi = 0; bi < n_blocks; bi++) {
                int32_t ui = blockers[bi];
                int16_t uk = units[ui].key;
                if (!sh_cover_has(rt_mask, (int32_t)uk)) continue;
                int32_t at = -1;
                for (int32_t t = 0; t < tcnt; t++) {
                    if (rt->tiles[t] == uk) {
                        at = t;
                        break;
                    }
                }
                if (at >= 0) {
                    front_u[front_cnt] = ui;
                    front_at[front_cnt] = at;
                    if (front_cnt == 0 || at < min_at) min_at = at;
                    front_cnt++;
                }
            }
        }

        out_rel->held[ri] = (front_cnt > 0) ? 1u : 0u;

        /* Contact support check for each front blocker */
        for (int32_t fi = 0; fi < front_cnt; fi++) {
            int32_t ui = front_u[fi];
            int32_t at = front_at[fi];
            int32_t fk = (int32_t)units[ui].key;
            int32_t prev_tile = (int32_t)rt->tiles[at > 0 ? at - 1 : 0];
            bool supported = false;
            for (int32_t gi = 0; gi < n_gatks; gi++) {
                int32_t a = g_atks[gi];
                if (a == ui) continue;
                if (sh_cover_has(units[a].cover, fk) &&
                    sh_cover_has(units[a].cover, prev_tile)) {
                    supported = true;
                    break;
                }
            }
            out_rel->contacts[ui][ri] = supported ? 1 : 0;
            if (!supported) missing++;
        }

        int32_t first = (front_cnt > 0) ? min_at : (tcnt - 1);
        int32_t contact = (front_cnt > 0) ? (int32_t)rt->tiles[first > 0 ? first - 1 : 0] : -1;

        /* Approach bitmask: tiles[0 .. first] inclusive */
        uint64_t approach_buf[SH_BOT_COVER_WORDS];
        const uint64_t *approach_mask;
        if (first == tcnt - 1) {
            approach_mask = rt_mask;
        } else {
            sh_cover_clear(approach_buf);
            for (int32_t t = 0; t <= first; t++) {
                sh_cover_set(approach_buf, (int32_t)rt->tiles[t]);
            }
            approach_mask = approach_buf;
        }

        const int32_t *atks = rt->fly ? a_atks : g_atks;
        int32_t n_atks = rt->fly ? n_aatks : n_gatks;
        double weight = (rt->n > 0.0) ? rt->n : 1.0;

        for (int32_t ai = 0; ai < n_atks; ai++) {
            int32_t ui = atks[ai];
            const ShBotUnit *u = &units[ui];
            int32_t tiles = sh_cover_and_popcount(approach_mask, u->cover);
            if (contact >= 0 && sh_cover_has(u->cover, contact)) tiles += 3;
            if (tiles > 0) {
                out_rel->active[ui] = 1u;
                double contrib = u->dps * (double)tiles;
                exposure += weight * contrib;
                if (rt->fly) out_rel->air[ri] += contrib;
            }
        }
    }

    int32_t inactive = 0;
    for (int32_t i = 0; i < nu; i++) {
        if (units[i].attacks && !out_rel->active[i]) inactive++;
    }

    out_rel->missing = missing;
    out_rel->inactive_attackers = inactive;
    out_rel->exposure = exposure;
    out_rel->rank[0] = -(double)missing;
    out_rel->rank[1] = -(double)inactive;
    out_rel->rank[2] = exposure;
}

bool sh_bot_preserves_formation(const ShBotRelations *before,
                                const ShBotRelations *after,
                                int32_t unit_count, int32_t route_count) {
    if (!before || !after) return false;
    int32_t nu = unit_count < SH_BOT_MAX_UNITS ? unit_count : SH_BOT_MAX_UNITS;
    int32_t nr = route_count < SH_BOT_MAX_ROUTES ? route_count : SH_BOT_MAX_ROUTES;
    if (nu < 0) nu = 0;
    if (nr < 0) nr = 0;

    /* 1. Contacts: any previously supported front contact (1) must stay supported (1) */
    for (int32_t i = 0; i < nu; i++) {
        for (int32_t ri = 0; ri < nr; ri++) {
            if (before->contacts[i][ri] == 1 && after->contacts[i][ri] != 1) {
                return false;
            }
        }
    }
    /* 2. Active: any previously active unit must remain active */
    for (int32_t i = 0; i < nu; i++) {
        if (before->active[i] && !after->active[i]) return false;
    }
    /* 3. Held: any previously held ground route must remain held */
    for (int32_t ri = 0; ri < nr; ri++) {
        if (before->held[ri] && !after->held[ri]) return false;
    }
    /* 4. Air coverage: non-decreasing per route */
    for (int32_t ri = 0; ri < nr; ri++) {
        if (after->air[ri] < before->air[ri]) return false;
    }
    /* 5. Healed: any previously healed unit must remain healed */
    for (int32_t i = 0; i < nu; i++) {
        if (before->healed[i] && !after->healed[i]) return false;
    }
    return true;
}

bool sh_bot_better_formation(const ShBotRelations *a, const ShBotRelations *b) {
    if (!a || !b) return false;
    for (int32_t k = 0; k < 3; k++) {
        if (fabs(a->rank[k] - b->rank[k]) > 1e-9) {
            return a->rank[k] > b->rank[k];
        }
    }
    return false;
}

int32_t sh_bot_refine_formation(const ShBotModel *model,
                                const ShBotUnit *original, int32_t unit_count,
                                ShBotCandFn cand_fn, void *cand_ctx,
                                int32_t passes, ShBotUnit *out_units) {
    if (!original || !out_units || unit_count <= 0) return 0;
    int32_t nu = unit_count < SH_BOT_MAX_UNITS ? unit_count : SH_BOT_MAX_UNITS;
    if (out_units != original) {
        memcpy(out_units, original, (size_t)nu * sizeof(ShBotUnit));
    }
    if (!model || !cand_fn || passes <= 0) return 0;
    if (passes > 2) passes = 2;
    int32_t nr = model->route_count < SH_BOT_MAX_ROUTES ? model->route_count : SH_BOT_MAX_ROUTES;
    if (nr < 0) nr = 0;

    /* Precompute union of all healer covers (healers never move during refinement) */
    uint64_t all_heal_cover[SH_BOT_COVER_WORDS];
    sh_cover_clear(all_heal_cover);
    for (int32_t j = 0; j < nu; j++) {
        if (out_units[j].is_heal) {
            for (int32_t w = 0; w < SH_BOT_COVER_WORDS; w++) {
                all_heal_cover[w] |= out_units[j].cover[w];
            }
        }
    }

    /* Precompute effective route masks once */
    uint64_t route_masks[SH_BOT_MAX_ROUTES][SH_BOT_COVER_WORDS];
    for (int32_t ri = 0; ri < nr; ri++) {
        const ShBotRoute *rt = &model->routes[ri];
        if (rt->tile_count > 0 && mask_is_nonzero(rt->tile_mask)) {
            memcpy(route_masks[ri], rt->tile_mask, sizeof(route_masks[ri]));
        } else {
            sh_cover_clear(route_masks[ri]);
            int32_t tcnt = rt->tile_count < SH_TILES ? rt->tile_count : SH_TILES;
            for (int32_t t = 0; t < tcnt; t++) {
                sh_cover_set(route_masks[ri], (int32_t)rt->tiles[t]);
            }
        }
    }

    ShBotRelations cur_rel;
    sh_bot_formation_relations(model, out_units, nu, &cur_rel);

    ShBotUnitCand cands[SH_BOT_MAX_UNIT_CANDS];
    int32_t total_moves = 0;

    for (int32_t pass = 0; pass < passes; pass++) {
        bool improved_pass = false;
        for (int32_t i = 0; i < nu; i++) {
            const ShBotUnit *u = &out_units[i];
            if (u->kind == SH_KIND_TOKEN || u->is_heal || !u->attacks) continue;

            int32_t n_cands = cand_fn(cand_ctx, i, u, cands, SH_BOT_MAX_UNIT_CANDS);
            if (n_cands <= 0) continue;
            if (n_cands > SH_BOT_MAX_UNIT_CANDS) n_cands = SH_BOT_MAX_UNIT_CANDS;

            /* Build occupied tile bitmask excluding unit i */
            uint64_t occ_mask[SH_BOT_COVER_WORDS];
            sh_cover_clear(occ_mask);
            for (int32_t j = 0; j < nu; j++) {
                if (j != i) sh_cover_set(occ_mask, (int32_t)out_units[j].key);
            }

            ShBotUnit orig_u = out_units[i];
            const bool need_heal = (cur_rel.healed[i] != 0u);
            int32_t best_ci = -1;

            if (!orig_u.blocks) {
                /* Fast exact incremental path for non-blocker attackers:
                 * Moving a non-blocker cannot alter fronts, held[], approach_mask[], contact[],
                 * healed[j!=i], active[j!=i], or other units' exposure/air contributions. */
                uint64_t approach[SH_BOT_MAX_ROUTES][SH_BOT_COVER_WORDS];
                int32_t contact_tile[SH_BOT_MAX_ROUTES];
                double route_weight[SH_BOT_MAX_ROUTES];
                bool route_applies[SH_BOT_MAX_ROUTES];
                bool route_is_fly[SH_BOT_MAX_ROUTES];
                int32_t base_my_tiles[SH_BOT_MAX_ROUTES];

                /* Fronts whose support depends exclusively on unit i (not supported by any a != i) */
                int32_t dep_front_key[SH_BOT_MAX_UNITS * 2];
                int32_t dep_front_prev[SH_BOT_MAX_UNITS * 2];
                bool dep_front_must[SH_BOT_MAX_UNITS * 2];
                int32_t dep_front_cnt = 0;
                int32_t fixed_missing = 0;

                for (int32_t ri = 0; ri < nr; ri++) {
                    const ShBotRoute *rt = &model->routes[ri];
                    int32_t tcnt = rt->tile_count;
                    route_is_fly[ri] = rt->fly;
                    route_weight[ri] = (rt->n > 0.0) ? rt->n : 1.0;
                    route_applies[ri] = (tcnt > 0) && (rt->fly ? orig_u.air : orig_u.ground);
                    contact_tile[ri] = -1;
                    base_my_tiles[ri] = 0;
                    if (tcnt <= 0) continue;
                    if (tcnt > SH_TILES) tcnt = SH_TILES;

                    int32_t min_at = tcnt - 1;
                    int32_t front_cnt = 0;
                    if (!rt->fly) {
                        for (int32_t j = 0; j < nu; j++) {
                            if (!out_units[j].blocks) continue;
                            int16_t jk = out_units[j].key;
                            if (!sh_cover_has(route_masks[ri], (int32_t)jk)) continue;
                            int32_t at = -1;
                            for (int32_t t = 0; t < tcnt; t++) {
                                if (rt->tiles[t] == jk) { at = t; break; }
                            }
                            if (at < 0) continue;
                            if (front_cnt == 0 || at < min_at) min_at = at;
                            front_cnt++;

                            int32_t prev_t = (int32_t)rt->tiles[at > 0 ? at - 1 : 0];
                            bool sup_other = false;
                            for (int32_t a = 0; a < nu; a++) {
                                if (a == j || a == i) continue;
                                const ShBotUnit *ua = &out_units[a];
                                if (ua->attacks && ua->ground &&
                                    sh_cover_has(ua->cover, (int32_t)jk) &&
                                    sh_cover_has(ua->cover, prev_t)) {
                                    sup_other = true;
                                    break;
                                }
                            }
                            if (!sup_other) {
                                if (orig_u.ground && dep_front_cnt < SH_BOT_MAX_UNITS * 2) {
                                    dep_front_key[dep_front_cnt] = (int32_t)jk;
                                    dep_front_prev[dep_front_cnt] = prev_t;
                                    dep_front_must[dep_front_cnt] = (cur_rel.contacts[j][ri] == 1);
                                    dep_front_cnt++;
                                } else {
                                    fixed_missing++;
                                }
                            }
                        }
                    }

                    int32_t first = (front_cnt > 0) ? min_at : (tcnt - 1);
                    contact_tile[ri] = (front_cnt > 0) ? (int32_t)rt->tiles[first > 0 ? first - 1 : 0] : -1;
                    if (route_applies[ri]) {
                        if (first == tcnt - 1) {
                            memcpy(approach[ri], route_masks[ri], sizeof(approach[ri]));
                        } else {
                            sh_cover_clear(approach[ri]);
                            for (int32_t t = 0; t <= first; t++) {
                                sh_cover_set(approach[ri], (int32_t)rt->tiles[t]);
                            }
                        }
                        int32_t bt = sh_cover_and_popcount(approach[ri], orig_u.cover);
                        if (contact_tile[ri] >= 0 && sh_cover_has(orig_u.cover, contact_tile[ri])) bt += 3;
                        base_my_tiles[ri] = bt;
                    }
                }

                const int32_t other_inactive = cur_rel.inactive_attackers - (cur_rel.active[i] ? 0 : 1);
                const bool must_stay_active = (cur_rel.active[i] != 0u);
                double base_my_exp = 0.0;
                for (int32_t ri = 0; ri < nr; ri++) {
                    if (route_applies[ri] && base_my_tiles[ri] > 0) {
                        base_my_exp += route_weight[ri] * orig_u.dps * (double)base_my_tiles[ri];
                    }
                }
                const double other_exp = cur_rel.exposure - base_my_exp;

                double best_rank[3] = { cur_rel.rank[0], cur_rel.rank[1], cur_rel.rank[2] };

                for (int32_t ci = 0; ci < n_cands; ci++) {
                    const ShBotUnitCand *c = &cands[ci];
                    if (c->key == orig_u.key && c->dir == orig_u.dir) continue;
                    if (sh_cover_has(occ_mask, (int32_t)c->key)) continue;
                    if (need_heal && !sh_cover_has(all_heal_cover, (int32_t)c->key)) continue;

                    int32_t new_missing = fixed_missing;
                    bool ok = true;
                    for (int32_t df = 0; df < dep_front_cnt; df++) {
                        bool sup = sh_cover_has(c->cover, dep_front_key[df]) &&
                                   sh_cover_has(c->cover, dep_front_prev[df]);
                        if (!sup) {
                            if (dep_front_must[df]) { ok = false; break; }
                            new_missing++;
                        }
                    }
                    if (!ok) continue;

                    double r0 = -(double)new_missing;
                    if (best_rank[0] - r0 > 1e-9) continue;

                    bool new_active = false;
                    double my_exp = 0.0;
                    for (int32_t ri = 0; ri < nr; ri++) {
                        if (!route_applies[ri]) continue;
                        int32_t tiles = sh_cover_and_popcount(approach[ri], c->cover);
                        if (contact_tile[ri] >= 0 && sh_cover_has(c->cover, contact_tile[ri])) tiles += 3;
                        if (route_is_fly[ri] && (double)tiles * orig_u.dps < (double)base_my_tiles[ri] * orig_u.dps) {
                            ok = false;
                            break;
                        }
                        if (tiles > 0) {
                            new_active = true;
                            my_exp += route_weight[ri] * orig_u.dps * (double)tiles;
                        }
                    }
                    if (!ok) continue;
                    if (must_stay_active && !new_active) continue;

                    double cand_rank[3] = {
                        r0,
                        -(double)(other_inactive + (new_active ? 0 : 1)),
                        other_exp + my_exp
                    };

                    bool better = false;
                    for (int32_t k = 0; k < 3; k++) {
                        if (fabs(cand_rank[k] - best_rank[k]) > 1e-9) {
                            better = (cand_rank[k] > best_rank[k]);
                            break;
                        }
                    }
                    if (better) {
                        best_rank[0] = cand_rank[0];
                        best_rank[1] = cand_rank[1];
                        best_rank[2] = cand_rank[2];
                        best_ci = ci;
                    }
                }

                if (best_ci >= 0) {
                    out_units[i].key = cands[best_ci].key;
                    out_units[i].dir = cands[best_ci].dir;
                    memcpy(out_units[i].cover, cands[best_ci].cover, sizeof(cands[best_ci].cover));
                    sh_bot_formation_relations(model, out_units, nu, &cur_rel);
                    improved_pass = true;
                    total_moves++;
                }
            } else {
                /* Full evaluation path for ground blockers (moving a blocker changes fronts/approach) */
                ShBotRelations best_rel = cur_rel;
                for (int32_t ci = 0; ci < n_cands; ci++) {
                    const ShBotUnitCand *c = &cands[ci];
                    if (c->key == orig_u.key && c->dir == orig_u.dir) continue;
                    if (sh_cover_has(occ_mask, (int32_t)c->key)) continue;
                    if (need_heal && !sh_cover_has(all_heal_cover, (int32_t)c->key)) continue;

                    out_units[i].key = c->key;
                    out_units[i].dir = c->dir;
                    memcpy(out_units[i].cover, c->cover, sizeof(c->cover));

                    ShBotRelations trial_rel;
                    sh_bot_formation_relations(model, out_units, nu, &trial_rel);

                    if (!sh_bot_preserves_formation(&cur_rel, &trial_rel, nu, nr)) {
                        continue;
                    }
                    if (sh_bot_better_formation(&trial_rel, &best_rel)) {
                        best_rel = trial_rel;
                        best_ci = ci;
                    }
                }

                if (best_ci >= 0) {
                    out_units[i].key = cands[best_ci].key;
                    out_units[i].dir = cands[best_ci].dir;
                    memcpy(out_units[i].cover, cands[best_ci].cover, sizeof(cands[best_ci].cover));
                    cur_rel = best_rel;
                    improved_pass = true;
                    total_moves++;
                } else {
                    out_units[i] = orig_u;
                }
            }
        }
        if (!improved_pass) break;
    }
    return total_moves;
}

static void sort_plan_entries(ShBotPlanEntry *arr, int32_t n) {
    for (int32_t i = 1; i < n; i++) {
        ShBotPlanEntry cur = arr[i];
        int32_t j = i - 1;
        while (j >= 0) {
            bool greater = false;
            if (arr[j].uid != cur.uid) greater = arr[j].uid > cur.uid;
            else if (arr[j].key != cur.key) greater = arr[j].key > cur.key;
            else greater = arr[j].dir > cur.dir;
            if (!greater) break;
            arr[j + 1] = arr[j];
            j--;
        }
        arr[j + 1] = cur;
    }
}

static uint64_t hash_sorted_entries(const ShBotPlanEntry *sorted, int32_t n) {
    uint64_t h = UINT64_C(14695981039346656037);
    const uint64_t prime = UINT64_C(1099511628211);
    h ^= (uint64_t)(uint32_t)n;
    h *= prime;
    for (int32_t i = 0; i < n; i++) {
        uint64_t v = ((uint64_t)(uint32_t)sorted[i].uid << 24)
                   | ((uint64_t)(uint16_t)sorted[i].key << 8)
                   | (uint64_t)sorted[i].dir;
        h ^= v;
        h *= prime;
    }
    /* SplitMix64 finalizer */
    h ^= h >> 30;
    h *= UINT64_C(0xbf58476d1ce4e5b9);
    h ^= h >> 27;
    h *= UINT64_C(0x94d049bb133111eb);
    h ^= h >> 31;
    return h;
}

uint64_t sh_bot_plan_signature(const ShBotPlanEntry *entries, int32_t count) {
    if (!entries || count <= 0) return hash_sorted_entries(NULL, 0);
    int32_t n = count < SH_BOT_MAX_UNITS ? count : SH_BOT_MAX_UNITS;
    ShBotPlanEntry tmp[SH_BOT_MAX_UNITS];
    memcpy(tmp, entries, (size_t)n * sizeof(ShBotPlanEntry));
    sort_plan_entries(tmp, n);
    return hash_sorted_entries(tmp, n);
}

static bool sorted_plans_equal(const ShBotPlanEntry *a, int32_t na,
                               const ShBotPlanEntry *b, int32_t nb) {
    if (na != nb) return false;
    for (int32_t i = 0; i < na; i++) {
        if (a[i].uid != b[i].uid || a[i].key != b[i].key || a[i].dir != b[i].dir) {
            return false;
        }
    }
    return true;
}

int32_t sh_bot_distinct_plans(const ShBotPlan *plans, int32_t plan_count,
                              int32_t *out_indices, ShBotPlan *out_plans,
                              int32_t max_out) {
    if (!plans || plan_count <= 0 || max_out <= 0) return 0;
    int32_t cap = plan_count < max_out ? plan_count : max_out;

    uint64_t stack_sigs[64];
    ShBotPlan stack_sorted[64];
    uint64_t *sigs = stack_sigs;
    ShBotPlan *sorted = stack_sorted;
    bool heap_alloc = false;

    if (cap > 64) {
        sigs = (uint64_t *)malloc((size_t)cap * sizeof(uint64_t));
        sorted = (ShBotPlan *)malloc((size_t)cap * sizeof(ShBotPlan));
        if (!sigs || !sorted) {
            free(sigs);
            free(sorted);
            return 0;
        }
        heap_alloc = true;
    }

    int32_t kept = 0;
    for (int32_t i = 0; i < plan_count && kept < max_out; i++) {
        int32_t cnt = plans[i].count;
        if (cnt < 0) cnt = 0;
        if (cnt > SH_BOT_MAX_UNITS) cnt = SH_BOT_MAX_UNITS;

        ShBotPlan cur_sorted;
        cur_sorted.count = cnt;
        if (cnt > 0) {
            memcpy(cur_sorted.entries, plans[i].entries, (size_t)cnt * sizeof(ShBotPlanEntry));
            sort_plan_entries(cur_sorted.entries, cnt);
        }
        uint64_t sig = hash_sorted_entries(cur_sorted.entries, cnt);

        bool dup = false;
        for (int32_t k = 0; k < kept; k++) {
            if (sigs[k] == sig &&
                sorted_plans_equal(sorted[k].entries, sorted[k].count,
                                   cur_sorted.entries, cur_sorted.count)) {
                dup = true;
                break;
            }
        }
        if (dup) continue;

        sigs[kept] = sig;
        sorted[kept] = cur_sorted;
        if (out_indices) out_indices[kept] = i;
        if (out_plans) out_plans[kept] = plans[i];
        kept++;
    }

    if (heap_alloc) {
        free(sigs);
        free(sorted);
    }
    return kept;
}

/* =========================================================================
 * Part B: Zero-IPC High-Speed Rehearsal Runner & Scorer
 * ========================================================================= */

void sh_rehearsal_config_default(ShRehearsalConfig *cfg) {
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->seed = 1u;
    cfg->player_idx = 0;
    cfg->max_ticks = 0;
    cfg->boss_field = false;
    cfg->enable_prune = true;
    cfg->adaptive = true;
    cfg->stage = 3;
    cfg->tick_budget = 0;
    cfg->zero_complete = true;
    cfg->gain_fn = NULL;
    cfg->gain_ctx = NULL;
}

double sh_rehearsal_score(int32_t leaks, int32_t killed, int32_t index) {
    return -(double)leaks * 1000.0 + (double)killed - (double)index * 0.01;
}

bool sh_rehearsal_beats(const ShRehearsalMetrics *cand,
                        const ShRehearsalMetrics *best,
                        bool boss_field) {
    if (!cand || !cand->valid) return false;
    if (!best || !best->valid) return true;
    if (boss_field && (cand->boss > 0.0 || best->boss > 0.0)) {
        double val = cand->boss * fmax(0.0, 1.0 - (double)cand->leaks / 150.0);
        double best_val = best->boss * fmax(0.0, 1.0 - (double)best->leaks / 150.0);
        if (fabs(val - best_val) > 1e-6) {
            return val > best_val;
        }
    }
    if (cand->leaks != best->leaks) return cand->leaks < best->leaks;
    if (cand->boss != best->boss) return cand->boss > best->boss;
    if (cand->gain != best->gain) return cand->gain > best->gain;
    return cand->score > best->score;
}

typedef struct AllyPlacementSnapshot {
    int32_t ally_count;
    int16_t home_r[SH_MAX_ALLIES];
    int16_t home_c[SH_MAX_ALLIES];
    uint8_t dir[SH_MAX_ALLIES];
} AllyPlacementSnapshot;

static void snapshot_ally_placements(const ShBattle *b, AllyPlacementSnapshot *snap) {
    snap->ally_count = b->ally_count;
    for (int32_t i = 0; i < b->ally_count; i++) {
        const ShUnit *u = &b->units[b->ally_slots[i]];
        snap->home_r[i] = u->home_r;
        snap->home_c[i] = u->home_c;
        snap->dir[i] = u->dir;
    }
}

static void restore_ally_placements(ShBattle *b, const AllyPlacementSnapshot *snap) {
    int32_t cnt = b->ally_count < snap->ally_count ? b->ally_count : snap->ally_count;
    for (int32_t i = 0; i < cnt; i++) {
        ShUnit *u = &b->units[b->ally_slots[i]];
        u->home_r = snap->home_r[i];
        u->home_c = snap->home_c[i];
        u->dir = snap->dir[i];
    }
}

static inline void apply_single_placement(ShBattle *b, int32_t ally_idx,
                                          int32_t board_r, int32_t board_c, ShDir dir) {
    if (ally_idx < 0 || ally_idx >= b->ally_count) return;
    ShUnit *u = &b->units[b->ally_slots[ally_idx]];
    int32_t fr = board_r;
    int32_t fc = board_c;
    ShDir fdir = dir;
    if (u->player_idx >= 0 && u->player_idx < b->player_count) {
        const ShPlayerState *ps = &b->players[u->player_idx];
        if (!ps->coords_field) {
            if (b->cfg.kind == SH_BATTLE_BOSS || b->cfg.kind == SH_BATTLE_HIDDEN) {
                if (fr >= 7) fr += SH_BOSS_ROW_OFFSET;
                if (ps->mirror) {
                    fc = (SH_COLS - 1) - fc;
                    fdir = sh_mirror_dir(fdir);
                }
            } else {
                fc += ps->col_offset;
            }
        }
    }
    u->home_r = (int16_t)fr;
    u->home_c = (int16_t)fc;
    u->dir = (uint8_t)fdir;
}

static void populate_unit_specs(ShBattle *b, const ShRehearsalUnitSpec *specs, int32_t count) {
    b->ally_count = 0;
    b->unit_count = 0;
    b->next_unit_id = 0;
    b->active_regen_units = 0;
    b->active_skill_allies = 0;
    int32_t n = count < SH_MAX_ALLIES ? count : SH_MAX_ALLIES;
    for (int32_t i = 0; i < n; i++) {
        const ShRehearsalUnitSpec *sp = &specs[i];
        int32_t pidx = (sp->player_idx >= 0 && sp->player_idx < b->player_count) ? sp->player_idx : 0;
        sh_battle_add_ally(b, pidx, sp->kind, sp->board_r, sp->board_c, sp->dir,
                           sp->ground, &sp->base, &sp->profile,
                           sp->has_skill ? &sp->skill : NULL,
                           sp->rel_range_rc, sp->rel_range_count);
    }
}

static void apply_candidate(ShBattle *b, const ShRehearsalCandidate *cand,
                            const AllyPlacementSnapshot *snap, bool *mutated_roster) {
    if (!cand) return;
    if (cand->unit_specs && cand->unit_spec_count > 0) {
        populate_unit_specs(b, cand->unit_specs, cand->unit_spec_count);
        *mutated_roster = true;
        return;
    }
    if (snap && !*mutated_roster) {
        restore_ally_placements(b, snap);
    }
    if (cand->placements && cand->placement_count > 0) {
        for (int32_t i = 0; i < cand->placement_count; i++) {
            const ShBotPlacement *p = &cand->placements[i];
            apply_single_placement(b, p->ally_idx, p->board_r, p->board_c, (ShDir)p->dir);
        }
    } else if (cand->plan && cand->plan->count > 0) {
        int32_t n = cand->plan->count < SH_BOT_MAX_UNITS ? cand->plan->count : SH_BOT_MAX_UNITS;
        for (int32_t i = 0; i < n; i++) {
            const ShBotPlanEntry *e = &cand->plan->entries[i];
            int32_t key = (int32_t)e->key;
            if ((uint32_t)key >= (uint32_t)SH_TILES) continue;
            apply_single_placement(b, e->uid, key / SH_COLS, key % SH_COLS, (ShDir)e->dir);
        }
    }
}

static inline int32_t current_battle_leaks(const ShBattle *b, int32_t player_idx) {
    if (player_idx >= 0 && player_idx < b->player_count) {
        return b->players[player_idx].leak_lpr;
    }
    return b->leaked_count;
}

static double current_battle_boss_dmg(const ShBattle *b, int32_t player_idx) {
    if (player_idx >= 0 && player_idx < b->player_count) {
        double bd = b->players[player_idx].boss_dmg;
        if (bd > 0.0 || b->cfg.has_shared_boss) return bd;
    } else if (b->cfg.has_shared_boss) {
        double diff = b->shared_boss_max_hp - b->shared_boss_hp;
        return diff > 0.0 ? diff : 0.0;
    }
    /* Fallback for standalone (non-shared-pool) boss enemies */
    double total = 0.0;
    for (int32_t i = b->ally_count; i < b->unit_count; i++) {
        const ShUnit *u = &b->units[i];
        if (!u->is_boss) continue;
        if (player_idx >= 0 && u->player_idx != player_idx) continue;
        total += u->stat_taken;
    }
    return total;
}

static ShRehearsalMetrics extract_metrics(const ShBattle *b, int32_t cand_idx,
                                          const ShRehearsalCandidate *cand,
                                          const ShRehearsalConfig *cfg,
                                          bool valid, bool cleared) {
    ShRehearsalMetrics m;
    memset(&m, 0, sizeof(m));
    m.index = cand_idx;
    m.valid = valid;
    m.cleared = cleared;

    int32_t pidx = cfg->player_idx;
    m.leaks = current_battle_leaks(b, pidx);
    m.killed = (pidx >= 0 && pidx < b->player_count) ? b->players[pidx].killed : b->killed;
    m.boss = current_battle_boss_dmg(b, pidx);
    m.gain = (cand ? cand->base_gain : 0.0)
           + (cfg->gain_fn ? cfg->gain_fn(b, cand_idx, cfg->gain_ctx) : 0.0);
    m.score = sh_rehearsal_score(m.leaks, m.killed, cand_idx);
    return m;
}

static inline int32_t resolve_max_ticks(const ShBattle *b, const ShRehearsalConfig *cfg) {
    if (cfg->max_ticks > 0) return cfg->max_ticks;
    double tl = (b && b->cfg.time_limit > 0.0) ? b->cfg.time_limit : 180.0;
    int32_t cap = (int32_t)ceil(tl / SH_TICK);
    return cap > 0 ? cap : 5400;
}

static inline int32_t resolve_tick_budget(const ShRehearsalConfig *cfg, int32_t cap) {
    if (cfg->tick_budget < 0) return 0; /* explicitly disabled */
    if (cfg->tick_budget > 0) return cfg->tick_budget;
    if (cfg->adaptive) return 6 * cap;
    return 0;
}

static inline bool is_boss_field(const ShBattle *b, const ShRehearsalConfig *cfg) {
    return cfg->boss_field || b->cfg.kind == SH_BATTLE_BOSS || b->cfg.kind == SH_BATTLE_HIDDEN;
}

/* Executes one candidate on `b` (already configured & reset).
 * If `prune_limit` >= 0 (or `atomic_prune_limit` != NULL), applies exact 64-tick early pruning. */
static ShRehearsalMetrics run_candidate_ticks(ShBattle *b, int32_t cand_idx,
                                              const ShRehearsalCandidate *cand,
                                              const ShRehearsalConfig *cfg,
                                              int32_t max_ticks,
                                              bool allow_prune,
                                              int32_t static_best_leaks,
                                              const _Atomic int32_t *atomic_best_leaks,
                                              int32_t *out_ticks,
                                              bool *out_pruned) {
    int32_t ticks = 0;
    bool pruned = false;

    if (!allow_prune) {
        ticks = sh_battle_advance(b, max_ticks);
    } else {
        while (!b->finished && ticks < max_ticks) {
            int32_t rem = max_ticks - ticks;
            int32_t step = rem < 64 ? rem : 64;
            int32_t ran = sh_battle_advance(b, step);
            ticks += ran;
            if (ran == 0 || b->finished) break;
            if ((ticks & 63) == 0) {
                int32_t limit = atomic_best_leaks
                    ? atomic_load_explicit(atomic_best_leaks, memory_order_relaxed)
                    : static_best_leaks;
                if (limit < INT32_MAX && current_battle_leaks(b, cfg->player_idx) > limit) {
                    pruned = true;
                    break;
                }
            }
        }
    }

    if (out_ticks) *out_ticks = ticks;
    if (out_pruned) *out_pruned = pruned;

    bool cleared = (!pruned && b->finished && b->reason == SH_END_CLEARED);
    return extract_metrics(b, cand_idx, cand, cfg, !pruned, cleared);
}

void sh_rehearsal_run_serial(ShBattle *b, const ShRehearsalConfig *cfg,
                             const ShRehearsalCandidate *cands, int32_t cand_count,
                             ShRehearsalResult *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->winner_index = -1;
    out->stop_reason = SH_STOP_DONE;
    if (!b || !cands || cand_count <= 0) return;

    ShRehearsalConfig local_cfg;
    if (cfg) {
        local_cfg = *cfg;
    } else {
        sh_rehearsal_config_default(&local_cfg);
    }

    int32_t n = cand_count < SH_REHEARSAL_MAX_CANDS ? cand_count : SH_REHEARSAL_MAX_CANDS;
    out->cand_count = n;

    bool boss_field = is_boss_field(b, &local_cfg);
    int32_t cap = resolve_max_ticks(b, &local_cfg);
    int32_t tick_budget = resolve_tick_budget(&local_cfg, cap);
    int32_t min_stage = local_cfg.stage > 0 ? local_cfg.stage : 0;

    AllyPlacementSnapshot snap;
    snapshot_ally_placements(b, &snap);
    bool mutated_roster = false;

    ShRehearsalMetrics best;
    memset(&best, 0, sizeof(best));
    best.index = -1;
    best.valid = false;

    for (int32_t ci = 0; ci < n; ci++) {
        apply_candidate(b, &cands[ci], &snap, &mutated_roster);
        sh_battle_reset(b, local_cfg.seed);

        bool allow_prune = local_cfg.enable_prune && !boss_field && best.valid;
        int32_t ticks = 0;
        bool pruned = false;

        ShRehearsalMetrics m = run_candidate_ticks(
            b, ci, &cands[ci], &local_cfg, cap,
            allow_prune, best.valid ? best.leaks : INT32_MAX, NULL,
            &ticks, &pruned);

        out->metrics[ci] = m;
        out->ticks[ci] = ticks;
        out->pruned[ci] = pruned;
        out->evaluated++;
        out->total_ticks += ticks;
        if (pruned) {
            out->pruned_count++;
        } else if (sh_rehearsal_beats(&m, &best, boss_field)) {
            best = m;
            out->winner_index = ci;
        }

        if (local_cfg.zero_complete && !boss_field && m.valid && m.cleared && m.leaks == 0) {
            out->stop_reason = SH_STOP_ZERO;
            break;
        }
        if (ci + 1 < n && out->evaluated >= min_stage &&
            tick_budget > 0 && out->total_ticks >= tick_budget) {
            out->stop_reason = SH_STOP_BUDGET;
            break;
        }
    }

    if (!mutated_roster) {
        restore_ally_placements(b, &snap);
    }
    out->best = best;
}

/* =========================================================================
 * Parallel Single-Bot Candidate Rehearsal (Exact Winner Parity with Serial)
 * ========================================================================= */

typedef struct BatchCandCtx {
    ShBattle *const *worker_battles;
    int32_t worker_battle_count;
    const ShRehearsalConfig *cfg;
    const ShRehearsalCandidate *cands;
    int32_t cand_count;
    int32_t cap;
    bool boss_field;
    _Atomic int32_t best_leaks;
    _Atomic int32_t zero_idx;
    ShRehearsalMetrics metrics[SH_REHEARSAL_MAX_CANDS];
    int32_t ticks[SH_REHEARSAL_MAX_CANDS];
    bool pruned[SH_REHEARSAL_MAX_CANDS];
    bool ran[SH_REHEARSAL_MAX_CANDS];
} BatchCandCtx;

static inline void atomic_min_int32(_Atomic int32_t *dst, int32_t val) {
    int32_t cur = atomic_load_explicit(dst, memory_order_relaxed);
    while (val < cur &&
           !atomic_compare_exchange_weak_explicit(dst, &cur, val,
                                                  memory_order_relaxed,
                                                  memory_order_relaxed)) {
    }
}

static void batch_cand_range_fn(void *vctx, int32_t start, int32_t end, int32_t worker_idx) {
    BatchCandCtx *ctx = (BatchCandCtx *)vctx;
    if (worker_idx < 0 || worker_idx >= ctx->worker_battle_count) return;
    ShBattle *wb = ctx->worker_battles[worker_idx];
    if (!wb) return;

    AllyPlacementSnapshot snap;
    snapshot_ally_placements(wb, &snap);
    bool mutated_roster = false;

    const bool use_prune = ctx->cfg->enable_prune && !ctx->boss_field;
    const bool use_zero = ctx->cfg->zero_complete && !ctx->boss_field;

    for (int32_t ci = start; ci < end; ci++) {
        if (use_zero) {
            int32_t zi = atomic_load_explicit(&ctx->zero_idx, memory_order_relaxed);
            if (ci >= zi) continue;
        }

        apply_candidate(wb, &ctx->cands[ci], &snap, &mutated_roster);
        sh_battle_reset(wb, ctx->cfg->seed);

        int32_t ticks = 0;
        bool pruned = false;
        ShRehearsalMetrics m = run_candidate_ticks(
            wb, ci, &ctx->cands[ci], ctx->cfg, ctx->cap,
            use_prune, INT32_MAX, use_prune ? &ctx->best_leaks : NULL,
            &ticks, &pruned);

        ctx->metrics[ci] = m;
        ctx->ticks[ci] = ticks;
        ctx->pruned[ci] = pruned;
        ctx->ran[ci] = true;

        if (!pruned && m.valid) {
            if (use_prune) atomic_min_int32(&ctx->best_leaks, m.leaks);
            if (use_zero && m.cleared && m.leaks == 0) {
                atomic_min_int32(&ctx->zero_idx, ci);
            }
        }
    }

    if (!mutated_roster) {
        restore_ally_placements(wb, &snap);
    }
}

void sh_rehearsal_run_batch_pool(ShBattlePool *pool,
                                 ShBattle *const *worker_battles, int32_t worker_battle_count,
                                 const ShRehearsalConfig *cfg,
                                 const ShRehearsalCandidate *cands, int32_t cand_count,
                                 ShRehearsalResult *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->winner_index = -1;
    out->stop_reason = SH_STOP_DONE;
    if (!worker_battles || worker_battle_count <= 0 || !worker_battles[0] || !cands || cand_count <= 0) {
        return;
    }

    int32_t nt = pool ? sh_pool_threads(pool) : 1;
    if (!pool || nt <= 1 || worker_battle_count <= 1 || cand_count <= 1) {
        sh_rehearsal_run_serial(worker_battles[0], cfg, cands, cand_count, out);
        return;
    }

    ShRehearsalConfig local_cfg;
    if (cfg) local_cfg = *cfg;
    else sh_rehearsal_config_default(&local_cfg);

    int32_t n = cand_count < SH_REHEARSAL_MAX_CANDS ? cand_count : SH_REHEARSAL_MAX_CANDS;
    bool boss_field = is_boss_field(worker_battles[0], &local_cfg);
    int32_t cap = resolve_max_ticks(worker_battles[0], &local_cfg);

    BatchCandCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.worker_battles = worker_battles;
    ctx.worker_battle_count = worker_battle_count;
    ctx.cfg = &local_cfg;
    ctx.cands = cands;
    ctx.cand_count = n;
    ctx.cap = cap;
    ctx.boss_field = boss_field;
    atomic_init(&ctx.best_leaks, INT32_MAX);
    atomic_init(&ctx.zero_idx, INT32_MAX);

    sh_pool_parallel_for(pool, n, 1, batch_cand_range_fn, &ctx);

    /* Deterministic reduction in candidate index order 0..n-1 */
    out->cand_count = n;
    ShRehearsalMetrics best;
    memset(&best, 0, sizeof(best));
    best.index = -1;
    best.valid = false;

    for (int32_t ci = 0; ci < n; ci++) {
        if (!ctx.ran[ci]) continue;
        out->metrics[ci] = ctx.metrics[ci];
        out->ticks[ci] = ctx.ticks[ci];
        out->pruned[ci] = ctx.pruned[ci];
        out->evaluated++;
        out->total_ticks += ctx.ticks[ci];
        if (ctx.pruned[ci]) {
            out->pruned_count++;
        } else if (sh_rehearsal_beats(&ctx.metrics[ci], &best, boss_field)) {
            best = ctx.metrics[ci];
            out->winner_index = ci;
        }
        if (local_cfg.zero_complete && !boss_field &&
            ctx.metrics[ci].valid && ctx.metrics[ci].cleared && ctx.metrics[ci].leaks == 0) {
            out->stop_reason = SH_STOP_ZERO;
            break;
        }
    }
    out->best = best;
}

/* =========================================================================
 * Multi-Bot Parallel Rehearsal (e.g. 1,000 Bots x 8-16 Candidates)
 * ========================================================================= */

typedef struct BotsPoolCtx {
    const ShBotRehearsalJob *jobs;
    int32_t job_count;
    ShBattle *const *worker_battles;
    int32_t worker_battle_count;
    ShRehearsalResult *out_results;
} BotsPoolCtx;

static void bots_range_fn(void *vctx, int32_t start, int32_t end, int32_t worker_idx) {
    BotsPoolCtx *ctx = (BotsPoolCtx *)vctx;
    if (worker_idx < 0 || worker_idx >= ctx->worker_battle_count) return;
    ShBattle *wb = ctx->worker_battles[worker_idx];
    if (!wb) return;

    for (int32_t ji = start; ji < end; ji++) {
        const ShBotRehearsalJob *job = &ctx->jobs[ji];
        if (job->battle_cfg) {
            wb->cfg = *job->battle_cfg;
        }
        if (job->shared_grid) {
            sh_battle_attach_shared_grid(wb, job->shared_grid);
        }
        if (job->shared_wave) {
            sh_battle_attach_shared_wave(wb, job->shared_wave);
        }
        if (wb->player_count == 0) {
            sh_battle_add_player(wb, 0, 0, false, false);
        }
        if (job->base_units && job->base_unit_count > 0) {
            populate_unit_specs(wb, job->base_units, job->base_unit_count);
        }
        sh_rehearsal_run_serial(wb, &job->cfg, job->cands, job->cand_count, &ctx->out_results[ji]);
    }
}

void sh_rehearsal_run_bots_pool(ShBattlePool *pool,
                                const ShBotRehearsalJob *jobs, int32_t job_count,
                                ShBattle *const *worker_battles, int32_t worker_battle_count,
                                ShRehearsalResult *out_results) {
    if (!jobs || job_count <= 0 || !out_results) return;

    int32_t nt = pool ? sh_pool_threads(pool) : 1;
    if (nt < 1) nt = 1;

    ShBattle **owned_battles = NULL;
    ShBattle *const *active_battles = worker_battles;
    int32_t active_count = worker_battle_count;

    if (!active_battles || active_count < nt) {
        /* Fallback convenience allocation: 1 reusable battle per worker thread */
        owned_battles = (ShBattle **)calloc((size_t)nt, sizeof(ShBattle *));
        if (!owned_battles) return;

        int32_t max_allies = 16;
        int32_t max_spawns = 64;
        for (int32_t j = 0; j < job_count; j++) {
            if (jobs[j].base_unit_count > max_allies) max_allies = jobs[j].base_unit_count;
            if (jobs[j].shared_wave && jobs[j].shared_wave->count > max_spawns) {
                max_spawns = jobs[j].shared_wave->count;
            }
            for (int32_t c = 0; c < jobs[j].cand_count; c++) {
                if (jobs[j].cands[c].unit_spec_count > max_allies) {
                    max_allies = jobs[j].cands[c].unit_spec_count;
                }
            }
        }
        if (max_allies > SH_MAX_ALLIES) max_allies = SH_MAX_ALLIES;

        ShBattleConfig def_cfg;
        sh_battle_config_default(&def_cfg);
        const ShBattleConfig *init_cfg = jobs[0].battle_cfg ? jobs[0].battle_cfg : &def_cfg;

        for (int32_t w = 0; w < nt; w++) {
            owned_battles[w] = sh_battle_create(init_cfg);
            if (!owned_battles[w]) continue;
            sh_battle_reserve(owned_battles[w], max_allies + max_spawns, max_allies, 32, 0);
            if (jobs[0].shared_grid) sh_battle_attach_shared_grid(owned_battles[w], jobs[0].shared_grid);
            if (jobs[0].shared_wave) sh_battle_attach_shared_wave(owned_battles[w], jobs[0].shared_wave);
            sh_battle_add_player(owned_battles[w], 0, 0, false, false);
        }
        active_battles = owned_battles;
        active_count = nt;
    }

    BotsPoolCtx ctx;
    ctx.jobs = jobs;
    ctx.job_count = job_count;
    ctx.worker_battles = active_battles;
    ctx.worker_battle_count = active_count;
    ctx.out_results = out_results;

    if (!pool || nt <= 1) {
        bots_range_fn(&ctx, 0, job_count, 0);
    } else {
        sh_pool_parallel_for(pool, job_count, 1, bots_range_fn, &ctx);
    }

    if (owned_battles) {
        for (int32_t w = 0; w < nt; w++) {
            sh_battle_destroy(owned_battles[w]);
        }
        free(owned_battles);
    }
}
