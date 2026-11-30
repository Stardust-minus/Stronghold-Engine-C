/* src/core/content_core.c — Stage Devices, Blackboard Generic Kit & Generic Talents
 * Pure C23 port of server/sim/content/{index,generic,devices,saltCannon}.js */

#include "stronghold/sh_content.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void sh_battle_kill_unit(ShBattle *b, int32_t unit_slot, int32_t killer_slot);

/* =========================================================================
 * Internal Utilities
 * ========================================================================= */

static inline bool is_valid_unit_slot(const ShBattle *b, int32_t slot) {
    return b != NULL && slot >= 0 && slot < b->unit_count;
}

static double clamp_d(double v, double lo, double hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static double attack_countdown_local(double cd, double dt) {
    double rem = cd - dt;
    return rem <= 1e-9 ? 0.0 : rem;
}

static bool enemy_in_tile_list(const ShUnit *e, const ShTilePos *tiles, int32_t count) {
    int32_t er = sh_js_round_i32(e->y);
    int32_t ec = sh_js_round_i32(e->x);
    for (int32_t i = 0; i < count; i++) {
        if (tiles[i].r == er && tiles[i].c == ec) return true;
    }
    return false;
}

static bool enemy_in_unit_range(const ShBattle *b, const ShUnit *u, const ShUnit *e) {
    if (!b || !u || !e || !e->alive || e->hidden) return false;
    if (u->ally_idx < 0 || !b->ally_ranges) return false;
    const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    int32_t er = sh_js_round_i32(e->y);
    int32_t ec = sh_js_round_i32(e->x);
    if (!sh_grid_in_bounds(er, ec)) return false;
    int32_t ek = er * SH_COLS + ec;
    return (ar->range_key_bits[ek >> 6] & (UINT64_C(1) << (ek & 63))) != 0u;
}

static int32_t find_primary_enemy_in_range(ShBattle *b, ShUnit *u) {
    int32_t best = -1;
    double best_d = INFINITY;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t eslot = b->enemy_slots[i];
        ShUnit *e = &b->units[eslot];
        if (!e->alive || e->hidden || e->kind == SH_KIND_DEVICE) continue;
        const ShUnitStats *es = sh_unit_stats_fast(b, e);
        if (es->flags & SH_FLAG_UNTARGETABLE) continue;
        if (!enemy_in_unit_range(b, u, e)) continue;
        double d = sh_hypot(e->x - u->x, e->y - u->y);
        if (d < best_d) {
            best_d = d;
            best = eslot;
        }
    }
    return best;
}

static bool unit_has_enemy_in_range(ShBattle *b, ShUnit *u) {
    return find_primary_enemy_in_range(b, u) >= 0;
}

static bool unit_has_injured_ally_in_range(ShBattle *b, ShUnit *u, double threshold) {
    if (!b || !u || u->ally_idx < 0 || !b->ally_ranges) return false;
    const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
    for (int32_t i = 0; i < b->ally_count; i++) {
        ShUnit *a = &b->units[b->ally_slots[i]];
        if (!a->alive || !a->deployed || a->kind == SH_KIND_DEVICE) continue;
        if (!sh_grid_in_bounds(a->tile_r, a->tile_c)) continue;
        int32_t ak = a->tile_r * SH_COLS + a->tile_c;
        if ((ar->range_key_bits[ak >> 6] & (UINT64_C(1) << (ak & 63))) == 0u) continue;
        const ShUnitStats *as = sh_unit_stats_fast(b, a);
        if (as->max_hp > 0.0 && (a->hp / as->max_hp) < threshold - 1e-9) return true;
    }
    return false;
}

static int32_t find_lowest_hp_ally(ShBattle *b, ShUnit *u, bool in_range_only, bool others_only) {
    int32_t best = -1;
    double best_ratio = 2.0;
    const ShAllyRange *ar = (u->ally_idx >= 0 && b->ally_ranges) ? &b->ally_ranges[u->ally_idx] : NULL;
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t aslot = b->ally_slots[i];
        ShUnit *a = &b->units[aslot];
        if (!a->alive || !a->deployed || a->kind == SH_KIND_DEVICE) continue;
        if (others_only && a == u) continue;
        const ShUnitStats *as = sh_unit_stats_fast(b, a);
        if (a != u && (as->flags & SH_FLAG_NO_HEAL)) continue;
        if (as->max_hp <= 0.0 || a->hp >= as->max_hp - 1e-9) continue;
        if (in_range_only) {
            if (!ar || !sh_grid_in_bounds(a->tile_r, a->tile_c)) continue;
            int32_t ak = a->tile_r * SH_COLS + a->tile_c;
            if ((ar->range_key_bits[ak >> 6] & (UINT64_C(1) << (ak & 63))) == 0u) continue;
        }
        double ratio = a->hp / as->max_hp;
        if (ratio < best_ratio - 1e-9) {
            best_ratio = ratio;
            best = aslot;
        }
    }
    return best;
}

/* =========================================================================
 * Part 1: Stage Devices System
 * ========================================================================= */

ShAirflowRelation sh_airflow_relation(ShDir unit_dir, ShDir flow_dir) {
    if (unit_dir == flow_dir) return SH_AIRFLOW_EQUAL;
    if (unit_dir == sh_opposite_dir(flow_dir)) return SH_AIRFLOW_OPPOSITE;
    return SH_AIRFLOW_VERTICAL;
}

void sh_device_spec_init(ShStageDeviceSpec *spec, ShDeviceType type, int32_t row, int32_t col, ShDir dir) {
    if (!spec) return;
    memset(spec, 0, sizeof(*spec));
    spec->type = type;
    spec->player_idx = 0;
    spec->row = row;
    spec->col = col;
    spec->dir = dir;
    spec->active = true;
    spec->lane_length = 4;

    /* Airflow defaults */
    spec->enemy_equal_move = 1.0;
    spec->enemy_opp_move = 1.0;

    /* Crate defaults */
    spec->crate_hp = 100.0;

    /* Turret defaults */
    spec->turret_hp = 100.0;
    spec->turret_atk = 200.0;
    spec->turret_bat = 1.0;
    spec->turret_aspd = 100.0;
    spec->turret_dmg_type = SH_DMG_ARTS;
    spec->turret_aspd_max = INFINITY;
    spec->turret_frag_max = INFINITY;

    /* Salt Cannon defaults */
    spec->cannon_hp = 1000.0;
    spec->cannon_atk = 500.0;
    spec->cannon_dmg_type = SH_DMG_PHYS;
    spec->cannon_sp_cost = 6.0;
    spec->cannon_init_sp = 0.0;
    spec->cannon_sp_recovery = 1.0;
    spec->cannon_distance = 3.0;
    spec->cannon_blast_radius = 1.5;
    spec->cannon_shot_speed = 5.0;
    spec->cannon_hit_allies = true;
    spec->cannon_hit_enemies = false;

    /* Mound defaults */
    spec->mound_blocks_ground = true;
}

void sh_devices_init(ShDeviceManager *mgr) {
    if (!mgr) return;
    memset(mgr, 0, sizeof(*mgr));
    mgr->enable_terrains = true;
    for (int32_t k = 0; k < SH_TILES; k++) mgr->flow_dev[k] = -1;
    for (int32_t i = 0; i < SH_MAX_UNITS; i++) {
        mgr->enemy_air_mul[i] = 1.0;
        mgr->unit_ids[i] = -1;
    }
    for (int32_t i = 0; i < SH_MAX_STAGE_DEVICES; i++) {
        mgr->devices[i].unit_slot = -1;
        mgr->devices[i].passenger_slot = -1;
    }
    for (int32_t i = 0; i < SH_MAX_CANNON_FLIGHTS; i++) {
        mgr->flights[i].dev_idx = -1;
        mgr->flights[i].passenger_slot = -1;
    }
}

static void populate_default_lane(ShStageDeviceSpec *spec) {
    if (spec->tile_count > 0 || spec->lane_length <= 0) return;
    int32_t dr = 0, dc = 0;
    sh_dir_vec(spec->dir, &dr, &dc);
    int32_t max_len = spec->lane_length;
    if (max_len > SH_MAX_DEVICE_TILES) max_len = SH_MAX_DEVICE_TILES;
    for (int32_t step = 0; step < max_len; step++) {
        int32_t r = spec->row + dr * step;
        int32_t c = spec->col + dc * step;
        if (!sh_grid_in_bounds(r, c)) break;
        spec->tiles[spec->tile_count++] = (ShTilePos){ (int16_t)r, (int16_t)c };
    }
}

int32_t sh_devices_add(ShDeviceManager *mgr, const ShStageDeviceSpec *spec) {
    if (!mgr || !spec || mgr->device_count >= SH_MAX_STAGE_DEVICES) return -1;
    if ((unsigned int)spec->type >= (unsigned int)SH_DEV_COUNT) return -1;

    int32_t idx = mgr->device_count++;
    ShDeviceRuntime *rt = &mgr->devices[idx];
    memset(rt, 0, sizeof(*rt));
    rt->spec = *spec;
    rt->unit_slot = -1;
    rt->passenger_slot = -1;
    rt->sp = (spec->cannon_init_sp > 0.0 && isfinite(spec->cannon_init_sp)) ? spec->cannon_init_sp : 0.0;

    if (rt->spec.type == SH_DEV_AIRFLOW || rt->spec.type == SH_DEV_TURRET) {
        populate_default_lane(&rt->spec);
    }
    return idx;
}

static void apply_mound(ShBattle *b, const ShStageDeviceSpec *spec) {
    if (!b || !spec || !sh_grid_in_bounds(spec->row, spec->col)) return;
    ShGrid *g = sh_battle_grid_mut(b);
    if (!g) return;
    int32_t k = spec->row * SH_COLS + spec->col;
    ShTile tile = g->tiles[k];
    if (spec->active) {
        tile.height = SH_HEIGHT_HIGH;
        if (tile.build == SH_BUILD_MELEE || tile.build == SH_BUILD_NONE) {
            tile.build = SH_BUILD_RANGED;
        }
        sh_grid_set_tile(g, spec->row, spec->col, tile);
        if (spec->mound_blocks_ground) {
            sh_grid_set_obstacle(g, spec->row, spec->col, true, false);
        }
    } else {
        tile.height = SH_HEIGHT_LOW;
        sh_grid_set_tile(g, spec->row, spec->col, tile);
        sh_grid_set_obstacle(g, spec->row, spec->col, false, false);
    }
    /* Elevate any non-device ally standing on the mound tile */
    for (int32_t i = 0; i < b->ally_count; i++) {
        ShUnit *u = &b->units[b->ally_slots[i]];
        if (u->kind == SH_KIND_DEVICE) continue;
        if (u->tile_r == spec->row && u->tile_c == spec->col) {
            u->ground = !spec->active;
        }
    }
}

static void spawn_turret_device(ShBattle *b, ShDeviceRuntime *rt) {
    const ShStageDeviceSpec *sp = &rt->spec;
    if (!sh_grid_in_bounds(sp->row, sp->col)) return;

    ShUnitBase ub;
    memset(&ub, 0, sizeof(ub));
    ub.max_hp = (sp->turret_hp > 0.0 && isfinite(sp->turret_hp)) ? sp->turret_hp : 100.0;
    ub.atk = (sp->turret_atk >= 0.0 && isfinite(sp->turret_atk)) ? sp->turret_atk : 200.0;
    ub.bat = (sp->turret_bat > 0.0 && isfinite(sp->turret_bat)) ? sp->turret_bat : 1.0;
    ub.aspd = (sp->turret_aspd > 0.0 && isfinite(sp->turret_aspd)) ? sp->turret_aspd : 100.0;
    ub.block_cnt = 0.0;

    ShAttackProfile prof;
    memset(&prof, 0, sizeof(prof));
    prof.ranged = true;
    prof.can_hit_fly = true;
    prof.no_attack = true; /* Driven by device manager tick */
    prof.dmg_type = (uint8_t)sp->turret_dmg_type;
    prof.max_targets = 1;
    prof.multi_hit = 1;
    prof.dmg_mul = 1.0;
    prof.splash_mul = 1.0;
    prof.elem_id = -1;

    int32_t slot = sh_battle_add_ally(b, sp->player_idx, SH_KIND_DEVICE,
                                      sp->row, sp->col, sp->dir, false,
                                      &ub, &prof, NULL, NULL, 0);
    if (slot < 0) return;

    ShUnit *u = &b->units[slot];
    u->tile_r = (int16_t)sp->row;
    u->tile_c = (int16_t)sp->col;
    u->home_r = (int16_t)sp->row;
    u->home_c = (int16_t)sp->col;
    u->x = (double)sp->col;
    u->y = (double)sp->row;
    u->alive = true;
    u->deployed = true;
    u->removed = false;
    u->hidden = false;
    u->deployed_at = b->time;
    u->deploy_seq = ++b->deploy_seq;
    u->aggro_seq = u->deploy_seq;
    u->hp = ub.max_hp;
    sh_unit_stats(b, u);

    rt->unit_slot = slot;
    rt->spawned = true;
    rt->cd = 0.0;
}

void sh_devices_activate(ShDeviceManager *mgr, ShBattle *b) {
    if (!mgr || !b || mgr->started) return;
    mgr->started = true;

    if (mgr->enable_terrains) {
        sh_battle_enable_terrains(b, true);
    }

    const ShGrid *g = sh_battle_grid_ro(b);
    for (int32_t i = 0; i < mgr->device_count; i++) {
        ShDeviceRuntime *rt = &mgr->devices[i];
        const ShStageDeviceSpec *sp = &rt->spec;

        if (sp->type == SH_DEV_MOUND) {
            apply_mound(b, sp);
            rt->spawned = sp->active;
            continue;
        }
        if (!sp->active) continue;

        if (sp->type == SH_DEV_AIRFLOW) {
            for (int32_t t = 0; t < sp->tile_count; t++) {
                int32_t r = sp->tiles[t].r;
                int32_t c = sp->tiles[t].c;
                if (sh_grid_in_bounds(r, c) && (!g || sh_grid_in_rect(g, r, c))) {
                    mgr->flow_dev[r * SH_COLS + c] = (int8_t)i;
                    mgr->has_airflow = true;
                }
            }
            rt->spawned = true;
        } else if (sp->type == SH_DEV_CRATE) {
            int32_t slot = sh_crate_spawn(b, sp->player_idx, sp->row, sp->col, sp->crate_hp);
            if (slot >= 0) {
                rt->unit_slot = slot;
                rt->spawned = true;
            }
        } else if (sp->type == SH_DEV_TURRET) {
            spawn_turret_device(b, rt);
        } else if (sp->type == SH_DEV_SALT_CANNON) {
            rt->sp = (sp->cannon_init_sp > 0.0 && isfinite(sp->cannon_init_sp)) ? sp->cannon_init_sp : 0.0;
            rt->passenger_slot = -1;
            rt->spawned = true;
        }
    }
}

static void tick_airflow(ShDeviceManager *mgr, ShBattle *b, double dt) {
    uint32_t k_air = sh_key_hash("terrain:airflow");

    /* 1. Allies on wind lane tiles get directional ATK% buff */
    for (int32_t i = 0; i < b->ally_count; i++) {
        int32_t slot = b->ally_slots[i];
        ShUnit *u = &b->units[slot];
        if (!u->alive || !u->deployed || u->kind == SH_KIND_DEVICE) continue;
        if (slot < 0 || slot >= SH_MAX_UNITS) continue;
        if (mgr->unit_ids[slot] != u->id) {
            mgr->unit_ids[slot] = u->id;
            mgr->ally_air_atk[slot] = 0.0;
        }

        double atk = 0.0;
        if (u->motion != SH_MOTION_FLY && sh_grid_in_bounds(u->tile_r, u->tile_c)) {
            int8_t didx = mgr->flow_dev[u->tile_r * SH_COLS + u->tile_c];
            if (didx >= 0 && didx < mgr->device_count) {
                const ShStageDeviceSpec *sp = &mgr->devices[didx].spec;
                ShAirflowRelation rel = sh_airflow_relation((ShDir)u->dir, sp->dir);
                if (rel == SH_AIRFLOW_EQUAL) atk = sp->char_equal_atk;
                else if (rel == SH_AIRFLOW_OPPOSITE) atk = sp->char_opp_atk;
                else atk = sp->char_vert_atk;
            }
        }
        if (fabs(atk - mgr->ally_air_atk[slot]) > 1e-12) {
            mgr->ally_air_atk[slot] = atk;
            if (atk != 0.0) {
                ShBuff bf;
                memset(&bf, 0, sizeof(bf));
                bf.key_hash = k_air;
                bf.source_uid = -1;
                bf.duration = INFINITY;
                bf.stacks = 1;
                bf.max_stacks = 1;
                bf.refresh = SH_REFRESH_REPLACE;
                bf.add_mask |= (1u << SH_ADD_ATK_PCT);
                bf.add_vals[SH_ADD_ATK_PCT] = atk;
                sh_unit_add_buff(b, u, &bf);
            } else {
                int32_t bidx = sh_unit_find_buff(b, u, k_air);
                if (bidx >= 0) sh_unit_remove_buff_idx(b, u, bidx);
            }
        }
    }

    /* 2. Enemies on wind lane tiles get directional move speed multiplier */
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t slot = b->enemy_slots[i];
        ShUnit *e = &b->units[slot];
        if (!e->alive || !e->deployed || e->kind == SH_KIND_DEVICE) continue;
        if (slot < 0 || slot >= SH_MAX_UNITS) continue;

        if (mgr->unit_ids[slot] != e->id) {
            mgr->unit_ids[slot] = e->id;
            mgr->enemy_air_mul[slot] = 1.0;
            mgr->enemy_air_has_prev[slot] = false;
        }
        double px = mgr->enemy_air_px[slot];
        double py = mgr->enemy_air_py[slot];
        bool has_prev = mgr->enemy_air_has_prev[slot];
        mgr->enemy_air_px[slot] = e->x;
        mgr->enemy_air_py[slot] = e->y;
        mgr->enemy_air_has_prev[slot] = true;

        double mul = 1.0;
        if (!e->hidden && has_prev) {
            int32_t r = sh_js_round_i32(e->y);
            int32_t c = sh_js_round_i32(e->x);
            if (sh_grid_in_bounds(r, c)) {
                int8_t didx = mgr->flow_dev[r * SH_COLS + c];
                if (didx >= 0 && didx < mgr->device_count) {
                    const ShStageDeviceSpec *sp = &mgr->devices[didx].spec;
                    int32_t dr = 0, dc = 0;
                    sh_dir_vec(sp->dir, &dr, &dc);
                    double fx = (double)dc, fy = (double)dr;
                    double vx = e->x - px, vy = e->y - py;
                    double v = (vx == 0.0) ? fabs(vy) : (vy == 0.0 ? fabs(vx) : sh_hypot(vx, vy));
                    if (v > 1e-6) {
                        double dot = (vx * fx + vy * fy) / v;
                        if (dot > 0.7) {
                            mul = (sp->enemy_equal_move > 0.0) ? sp->enemy_equal_move : 1.0;
                        } else if (dot < -0.7) {
                            mul = (sp->enemy_opp_move > 0.0) ? sp->enemy_opp_move : 1.0;
                        }
                    } else {
                        mul = mgr->enemy_air_mul[slot];
                    }
                }
            }
        }
        if (mul < 0.0) mul = 0.0;
        if (fabs(mul - mgr->enemy_air_mul[slot]) > 1e-12) {
            mgr->enemy_air_mul[slot] = mul;
            if (fabs(mul - 1.0) > 1e-12) {
                ShBuff bf;
                memset(&bf, 0, sizeof(bf));
                bf.key_hash = k_air;
                bf.source_uid = -1;
                bf.duration = INFINITY;
                bf.stacks = 1;
                bf.max_stacks = 1;
                bf.refresh = SH_REFRESH_REPLACE;
                bf.mul_mask |= (1u << SH_MUL_MOVE);
                bf.mul_vals[SH_MUL_MOVE] = mul;
                sh_unit_add_buff(b, e, &bf);
            } else {
                int32_t bidx = sh_unit_find_buff(b, e, k_air);
                if (bidx >= 0) sh_unit_remove_buff_idx(b, e, bidx);
            }
        }
    }

    /* 3. Periodic directional wind push gusts along wind lane tiles */
    for (int32_t d = 0; d < mgr->device_count; d++) {
        ShDeviceRuntime *rt = &mgr->devices[d];
        const ShStageDeviceSpec *sp = &rt->spec;
        if (sp->type != SH_DEV_AIRFLOW || !rt->spawned || !sp->active) continue;
        if (!(sp->push_interval > 0.0) || !isfinite(sp->push_interval)) continue;

        rt->gust_acc += dt;
        while (rt->gust_acc + 1e-9 >= sp->push_interval) {
            rt->gust_acc -= sp->push_interval;
            rt->gusts_fired++;
            int32_t dr = 0, dc = 0;
            sh_dir_vec(sp->dir, &dr, &dc);

            ShDisplaceOpts dopts;
            memset(&dopts, 0, sizeof(dopts));
            dopts.mode = SH_DISPLACE_PUSH;
            dopts.strength = sp->push_force;
            dopts.has_from = true;
            dopts.from_x = (double)sp->col;
            dopts.from_y = (double)sp->row;
            dopts.has_dir = true;
            dopts.dir_x = (double)dc;
            dopts.dir_y = (double)dr;
            dopts.fixed = true;
            dopts.effect = sp->push_effect;

            for (int32_t i = 0; i < b->enemy_count; i++) {
                int32_t eslot = b->enemy_slots[i];
                ShUnit *e = &b->units[eslot];
                if (!e->alive || e->hidden || e->kind == SH_KIND_DEVICE) continue;
                if (!enemy_in_tile_list(e, sp->tiles, sp->tile_count)) continue;
                double moved = sh_displace_unit(b, -1, eslot, &dopts);
                if (moved > 0.0) rt->total_pushed++;
            }
        }
    }
}

static void tick_turret(ShDeviceManager *mgr, ShBattle *b, ShDeviceRuntime *rt, double dt) {
    if (!rt->spawned || rt->unit_slot < 0 || !is_valid_unit_slot(b, rt->unit_slot)) return;
    ShUnit *u = &b->units[rt->unit_slot];
    if (!u->alive || !u->deployed) return;

    rt->cd = attack_countdown_local(rt->cd, dt);
    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    if (rt->cd > 0.0 || (us->flags & SH_FLAG_STUN)) return;

    const ShStageDeviceSpec *sp = &rt->spec;
    /* Live bond layer ASPD scaling (devices.js双眼皮 turret) */
    if (sp->turret_aspd_per_layer > 0.0 && u->ally_idx >= 0 && b->ally_ranges) {
        double bonus = (double)sp->turret_bond_layers * sp->turret_aspd_per_layer;
        if (bonus > sp->turret_aspd_max) bonus = sp->turret_aspd_max;
        double target_aspd = sp->turret_aspd + bonus;
        if (fabs(b->ally_ranges[u->ally_idx].base.aspd - target_aspd) > 1e-9) {
            b->ally_ranges[u->ally_idx].base.aspd = target_aspd;
            sh_unit_mark_dirty(u);
            us = sh_unit_stats(b, u);
        }
    }

    /* Select target enemy inside turret range tiles */
    int32_t target_slot = -1;
    double best_dist = INFINITY;
    for (int32_t i = 0; i < b->enemy_count; i++) {
        int32_t eslot = b->enemy_slots[i];
        ShUnit *e = &b->units[eslot];
        if (!e->alive || e->hidden || e->kind == SH_KIND_DEVICE) continue;
        const ShUnitStats *es = sh_unit_stats_fast(b, e);
        if (es->flags & (SH_FLAG_UNTARGETABLE | SH_FLAG_STEALTH)) continue;
        if (!enemy_in_tile_list(e, sp->tiles, sp->tile_count)) continue;
        double d = sh_hypot(e->x - u->x, e->y - u->y);
        if (d < best_dist) {
            best_dist = d;
            target_slot = eslot;
        }
    }

    if (target_slot < 0) {
        rt->cd = 0.0;
        return;
    }

    double dealt = sh_deal_damage(b, u->slot, target_slot, us->atk, sp->turret_dmg_type,
                                  1.0, 0.0, 0.0, 0.0, 0.0, false);
    rt->shots_fired++;
    rt->total_damage += dealt;
    rt->cd = us->interval;

    /* Apply fragile on hit if configured */
    ShUnit *tgt = &b->units[target_slot];
    if (tgt->alive && sp->turret_fragile_dur > 0.0) {
        double frag = sp->turret_fragile_val;
        if (sp->turret_frag_per_layer > 0.0 && sp->turret_bond_layers > 0) {
            double mul = 1.0 + (double)sp->turret_bond_layers * sp->turret_frag_per_layer;
            if (mul > sp->turret_frag_max) mul = sp->turret_frag_max;
            frag = mul - 1.0;
        }
        if (frag > 0.0) {
            sh_unit_apply_status(b, tgt, SH_STATUS_FRAGILE, sp->turret_fragile_dur, frag, u->slot);
        }
    }

    if (mgr->bus && sh_hooks_has(mgr->bus, SH_HOOK_HIT)) {
        ShHookCtx hctx;
        sh_hook_ctx_init(&hctx);
        hctx.source_slot = u->slot;
        hctx.target_slot = target_slot;
        hctx.unit_slot = u->slot;
        hctx.amount = dealt;
        hctx.dmg_type = sp->turret_dmg_type;
        sh_hooks_emit(mgr->bus, b, SH_HOOK_HIT, &hctx);
    }
}

static void salt_cannon_impact(ShBattle *b, ShDeviceRuntime *rt, double tx, double ty, int32_t passenger_slot) {
    const ShStageDeviceSpec *sp = &rt->spec;
    int32_t tr = sh_js_round_i32(ty);
    int32_t tc = sh_js_round_i32(tx);
    double r2 = sp->cannon_blast_radius * sp->cannon_blast_radius + 1e-9;

    if (sp->cannon_hit_allies) {
        for (int32_t i = 0; i < b->ally_count; i++) {
            int32_t aslot = b->ally_slots[i];
            ShUnit *a = &b->units[aslot];
            if (!a->alive || !a->deployed || a->kind == SH_KIND_DEVICE) continue;
            const ShUnitStats *as = sh_unit_stats_fast(b, a);
            if (as->flags & (SH_FLAG_UNTARGETABLE | SH_FLAG_STEALTH)) continue;
            bool in_blast = (abs(a->tile_c - tc) <= 1 && abs(a->tile_r - tr) <= 1);
            if (!in_blast) {
                double dx = a->x - tx, dy = a->y - ty;
                in_blast = (dx * dx + dy * dy <= r2);
            }
            if (in_blast) {
                double dealt = sh_deal_damage(b, -1, aslot, sp->cannon_atk, sp->cannon_dmg_type,
                                              1.0, 0.0, 0.0, 0.0, 0.0, true);
                rt->total_damage += dealt;
            }
        }
    }

    if (sp->cannon_hit_enemies) {
        for (int32_t i = 0; i < b->enemy_count; i++) {
            int32_t eslot = b->enemy_slots[i];
            ShUnit *e = &b->units[eslot];
            if (!e->alive || e->hidden || e->kind == SH_KIND_DEVICE) continue;
            double dx = e->x - tx, dy = e->y - ty;
            if (dx * dx + dy * dy <= r2) {
                double dealt = sh_deal_damage(b, -1, eslot, sp->cannon_atk, sp->cannon_dmg_type,
                                              1.0, 0.0, 0.0, 0.0, 0.0, true);
                rt->total_damage += dealt;
            }
        }
    }

    /* Release boarded passenger at impact site */
    if (passenger_slot >= 0 && is_valid_unit_slot(b, passenger_slot)) {
        ShUnit *p = &b->units[passenger_slot];
        if (p->alive) {
            p->x = tx + sh_rng_range(&b->rng, -0.2, 0.2);
            p->y = ty + sh_rng_range(&b->rng, -0.2, 0.2);
            p->tile_r = (int16_t)sh_js_round_i32(p->y);
            p->tile_c = (int16_t)sh_js_round_i32(p->x);
            p->hidden = false;
            p->unbalance_until = -INFINITY;
            p->fast_walk_ready = false;
            p->rem_dist_valid = false;
            b->enemy_index_dirty = true;
            b->ws_gen++;
        }
        if (rt->passenger_slot == passenger_slot) rt->passenger_slot = -1;
    }

    rt->impacts++;
}

static void tick_salt_cannon(ShDeviceManager *mgr, ShBattle *b, int32_t dev_idx, double dt) {
    ShDeviceRuntime *rt = &mgr->devices[dev_idx];
    const ShStageDeviceSpec *sp = &rt->spec;
    if (!rt->spawned || !sp->active || rt->destroyed) return;

    /* Advance in-flight shells for this cannon */
    for (int32_t f = 0; f < SH_MAX_CANNON_FLIGHTS; f++) {
        ShCannonFlight *fl = &mgr->flights[f];
        if (!fl->active || fl->dev_idx != dev_idx) continue;
        fl->time_left -= dt;
        if (fl->time_left <= 1e-9) {
            fl->active = false;
            salt_cannon_impact(b, rt, fl->target_x, fl->target_y, fl->passenger_slot);
        }
    }

    /* Keep boarded passenger hidden at cannon coordinates */
    if (rt->passenger_slot >= 0) {
        if (!is_valid_unit_slot(b, rt->passenger_slot) || !b->units[rt->passenger_slot].alive) {
            rt->passenger_slot = -1;
        } else {
            ShUnit *p = &b->units[rt->passenger_slot];
            p->x = (double)sp->col;
            p->y = (double)sp->row;
            p->moving = false;
        }
    } else if (sp->cannon_enable_boarding) {
        for (int32_t i = 0; i < b->enemy_count; i++) {
            int32_t eslot = b->enemy_slots[i];
            ShUnit *e = &b->units[eslot];
            if (!e->alive || e->hidden || e->kind != SH_KIND_ENEMY) continue;
            if (sh_unit_is_flying_fast(b, e)) continue;
            if (sh_unit_stats_fast(b, e)->mass_level > 3.0) continue;
            double d = sh_hypot(e->x - (double)sp->col, e->y - (double)sp->row);
            if (d <= 1.1 + 1e-9) {
                rt->passenger_slot = eslot;
                e->hidden = true;
                e->moving = false;
                break;
            }
        }
    }

    double cost = (sp->cannon_sp_cost > 0.0 && isfinite(sp->cannon_sp_cost)) ? sp->cannon_sp_cost : 6.0;
    double rec = (sp->cannon_sp_recovery > 0.0 && isfinite(sp->cannon_sp_recovery)) ? sp->cannon_sp_recovery : 1.0;
    rt->sp += dt * rec;
    if (rt->sp + 1e-9 >= cost) {
        rt->sp = 0.0;
        rt->shots_fired++;

        double tx, ty;
        if (sp->cannon_has_target_tile) {
            tx = (double)sp->cannon_target_c;
            ty = (double)sp->cannon_target_r;
        } else {
            int32_t dr = 0, dc = 0;
            sh_dir_vec(sp->dir, &dr, &dc);
            tx = (double)sp->col + (double)dc * sp->cannon_distance;
            ty = (double)sp->row + (double)dr * sp->cannon_distance;
        }

        int32_t pax = rt->passenger_slot;
        rt->passenger_slot = -1;

        if (!(sp->cannon_shot_speed > 0.0) || !isfinite(sp->cannon_shot_speed)) {
            salt_cannon_impact(b, rt, tx, ty, pax);
        } else {
            double dist = sh_hypot(tx - (double)sp->col, ty - (double)sp->row);
            double flight_time = dist / sp->cannon_shot_speed;
            if (flight_time <= 1e-9) {
                salt_cannon_impact(b, rt, tx, ty, pax);
            } else {
                for (int32_t f = 0; f < SH_MAX_CANNON_FLIGHTS; f++) {
                    if (!mgr->flights[f].active) {
                        mgr->flights[f].active = true;
                        mgr->flights[f].dev_idx = dev_idx;
                        mgr->flights[f].time_left = flight_time;
                        mgr->flights[f].target_x = tx;
                        mgr->flights[f].target_y = ty;
                        mgr->flights[f].passenger_slot = pax;
                        break;
                    }
                }
            }
        }
    }
}

typedef struct ShCrateBreakPayload {
    int32_t crate_slot;
    int32_t enemy_slot;
} ShCrateBreakPayload;

static void crate_break_sched_cb(ShBattle *b, uint32_t sched_id, int32_t fire_count, void *user_ctx) {
    (void)sched_id;
    (void)fire_count;
    ShCrateBreakPayload *p = (ShCrateBreakPayload *)user_ctx;
    if (!p) return;
    if (b && is_valid_unit_slot(b, p->crate_slot) && is_valid_unit_slot(b, p->enemy_slot)) {
        ShUnit *crate = &b->units[p->crate_slot];
        ShUnit *enemy = &b->units[p->enemy_slot];
        if (crate->alive && enemy->alive && enemy->blocked_by == p->crate_slot) {
            sh_crate_damage_blocked(b, p->crate_slot, p->enemy_slot, crate->hp);
        }
    }
    free(p);
}

static void devices_on_battle_start(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    (void)ctx;
    ShDeviceManager *mgr = (ShDeviceManager *)user_ctx;
    sh_devices_activate(mgr, b);
}

static void devices_on_blocked(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShDeviceManager *mgr = (ShDeviceManager *)user_ctx;
    if (!mgr || !b || !ctx || !mgr->bus) return;
    int32_t bslot = ctx->source_slot >= 0 ? ctx->source_slot : ctx->unit_slot;
    int32_t eslot = ctx->target_slot;
    if (!is_valid_unit_slot(b, bslot) || !is_valid_unit_slot(b, eslot)) return;

    bool is_crate = false;
    for (int32_t i = 0; i < mgr->device_count; i++) {
        if (mgr->devices[i].spec.type == SH_DEV_CRATE && mgr->devices[i].unit_slot == bslot) {
            is_crate = true;
            break;
        }
    }
    if (!is_crate) return;

    ShUnit *enemy = &b->units[eslot];
    double delay = clamp_d(sh_unit_stats_fast(b, enemy)->interval, 0.1, 10.0);
    ShCrateBreakPayload *payload = (ShCrateBreakPayload *)malloc(sizeof(*payload));
    if (!payload) return;
    payload->crate_slot = bslot;
    payload->enemy_slot = eslot;
    sh_sched_after(mgr->bus, b->time, delay, crate_break_sched_cb, payload, bslot, false);
}

static void devices_on_tick(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShDeviceManager *mgr = (ShDeviceManager *)user_ctx;
    if (!mgr || !b || b->finished) return;
    double dt = (ctx && ctx->dt > 0.0) ? ctx->dt : b->dt;

    if (!mgr->started) {
        sh_devices_activate(mgr, b);
    }

    if (mgr->has_airflow) {
        tick_airflow(mgr, b, dt);
    }

    for (int32_t i = 0; i < mgr->device_count; i++) {
        ShDeviceRuntime *rt = &mgr->devices[i];
        if (!rt->spawned) continue;

        if (rt->spec.type == SH_DEV_CRATE) {
            if (rt->unit_slot >= 0 && is_valid_unit_slot(b, rt->unit_slot)) {
                ShUnit *crate = &b->units[rt->unit_slot];
                if (!crate->alive && !rt->destroyed) {
                    rt->destroyed = true;
                    ShGrid *g = sh_battle_grid_mut(b);
                    if (g) sh_grid_set_obstacle(g, rt->spec.row, rt->spec.col, false, true);
                }
            }
        } else if (rt->spec.type == SH_DEV_TURRET) {
            tick_turret(mgr, b, rt, dt);
        } else if (rt->spec.type == SH_DEV_SALT_CANNON) {
            tick_salt_cannon(mgr, b, i, dt);
        }
    }
}

bool sh_devices_install(ShDeviceManager *mgr, ShBattle *b, ShHookBus *bus) {
    if (!mgr || !b || !bus) return false;
    mgr->battle = b;
    mgr->bus = bus;

    /* Apply mounds immediately so tiles are high ground even before battleStart */
    for (int32_t i = 0; i < mgr->device_count; i++) {
        if (mgr->devices[i].spec.type == SH_DEV_MOUND) {
            apply_mound(b, &mgr->devices[i].spec);
        }
    }

    mgr->h_battle_start = sh_hooks_on(bus, SH_HOOK_BATTLE_START, devices_on_battle_start, mgr, 50, -1, false);
    mgr->h_tick = sh_hooks_on(bus, SH_HOOK_TICK, devices_on_tick, mgr, 0, -1, false);
    mgr->h_blocked = sh_hooks_on(bus, SH_HOOK_BLOCKED, devices_on_blocked, mgr, 0, -1, false);
    return mgr->h_battle_start != 0u && mgr->h_tick != 0u && mgr->h_blocked != 0u;
}

void sh_devices_uninstall(ShDeviceManager *mgr) {
    if (!mgr) return;
    if (mgr->bus) {
        if (mgr->h_battle_start) sh_hooks_off(mgr->bus, mgr->h_battle_start);
        if (mgr->h_tick) sh_hooks_off(mgr->bus, mgr->h_tick);
        if (mgr->h_blocked) sh_hooks_off(mgr->bus, mgr->h_blocked);
    }
    mgr->h_battle_start = 0u;
    mgr->h_tick = 0u;
    mgr->h_blocked = 0u;
    mgr->bus = NULL;
    mgr->battle = NULL;
}

/* =========================================================================
 * Part 2: Blackboard, genericKit & genericTalents
 * ========================================================================= */

void sh_bb_init(ShBlackboard *bb) {
    if (!bb) return;
    memset(bb, 0, sizeof(*bb));
}

bool sh_bb_set(ShBlackboard *bb, const char *key, double value) {
    if (!bb || !key || !key[0] || !isfinite(value)) return false;
    for (int32_t i = 0; i < bb->count; i++) {
        if (bb->entries[i].key && strcmp(bb->entries[i].key, key) == 0) {
            bb->entries[i].value = value;
            return true;
        }
    }
    if (bb->count >= SH_MAX_BB_ENTRIES) return false;
    bb->entries[bb->count].key = key;
    bb->entries[bb->count].value = value;
    bb->count++;
    return true;
}

bool sh_bb_get(const ShBlackboard *bb, const char *key, double *out_val) {
    if (!bb || !key || !key[0]) return false;
    for (int32_t i = 0; i < bb->count; i++) {
        if (bb->entries[i].key && strcmp(bb->entries[i].key, key) == 0) {
            if (out_val) *out_val = bb->entries[i].value;
            return true;
        }
    }
    return false;
}

double sh_bb_get_or(const ShBlackboard *bb, const char *key, double fallback) {
    double v = fallback;
    sh_bb_get(bb, key, &v);
    return v;
}

static bool bb_get_prefixed(const ShBlackboard *bb, const char *prefix, const char *key, double *out_val) {
    char buf[96];
    int n = snprintf(buf, sizeof(buf), "%s%s", prefix, key);
    if (n <= 0 || (size_t)n >= sizeof(buf)) return false;
    return sh_bb_get(bb, buf, out_val);
}

bool sh_bb_get_stat(const ShBlackboard *bb, const char *key, double *out_val) {
    if (!bb || !key) return false;
    if (sh_bb_get(bb, key, out_val)) return true;
    if (bb_get_prefixed(bb, "attack@", key, out_val)) return true;
    if (bb_get_prefixed(bb, "skill@", key, out_val)) return true;
    return false;
}

bool sh_bb_get_attack(const ShBlackboard *bb, const char *key, double *out_val) {
    if (!bb || !key) return false;
    if (bb_get_prefixed(bb, "attack@", key, out_val)) return true;
    if (sh_bb_get(bb, key, out_val)) return true;
    if (bb_get_prefixed(bb, "skill@", key, out_val)) return true;
    return false;
}

static const char *const k_subprof_names[SH_SUBPROF_COUNT] = {
    "none", "boomerang", "chain", "chain_medic", "medic", "drone",
    "mystic", "dollkeeper", "musha", "reaper", "merchant", "bard",
    "fortress", "pusher", "hookmaster"
};

ShSubProf sh_subprof_from_name(const char *name) {
    if (!name || !name[0]) return SH_SUBPROF_NONE;
    for (int32_t i = 0; i < SH_SUBPROF_COUNT; i++) {
        if (strcmp(name, k_subprof_names[i]) == 0) return (ShSubProf)i;
    }
    if (strcmp(name, "loopshooter") == 0) return SH_SUBPROF_BOOMERANG;
    if (strcmp(name, "funnel") == 0) return SH_SUBPROF_DRONE;
    return SH_SUBPROF_NONE;
}

const char *sh_subprof_name(ShSubProf sp) {
    if ((unsigned int)sp >= (unsigned int)SH_SUBPROF_COUNT) return "none";
    return k_subprof_names[sp];
}

void sh_generic_meta_init(ShGenericSkillMeta *meta) {
    if (!meta) return;
    memset(meta, 0, sizeof(*meta));
    meta->kind_override = SH_GSK_AUTO;
    meta->trigger = SH_TRIG_DEFAULT;
    meta->sp_type = SH_SP_TIME;
    meta->dmg_type_override = -1;
    meta->elem_id = -1;
    meta->max_charges = 1;
}

ShGenericSkillKind sh_generic_infer_kind(const ShBlackboard *bb, const ShGenericSkillMeta *meta) {
    if (meta && meta->kind_override != SH_GSK_AUTO) return meta->kind_override;
    if (meta && meta->is_passive) return SH_GSK_PASSIVE;

    double sp_cost = meta ? meta->sp_cost : 0.0;
    sh_bb_get_stat(bb, "sp_cost", &sp_cost);
    double dur = meta ? meta->duration : 0.0;
    sh_bb_get_stat(bb, "duration", &dur);
    double ammo_v = 0.0;
    bool has_ammo = sh_bb_get_stat(bb, "ammo", &ammo_v) || sh_bb_get_stat(bb, "trigger_time", &ammo_v);
    double charges_v = (meta && meta->max_charges > 1) ? (double)meta->max_charges : 1.0;
    if (!sh_bb_get_stat(bb, "charges", &charges_v)) {
        sh_bb_get_stat(bb, "max_charges", &charges_v);
    }

    if ((meta && meta->is_ammo) || (has_ammo && ammo_v > 0.0)) return SH_GSK_AMMO;
    if ((meta && meta->is_toggle) || (dur < 0.0 && !has_ammo)) return SH_GSK_TOGGLE;
    if (!(sp_cost > 0.0) && !(dur > 0.0) && !(has_ammo && ammo_v > 0.0) && !(charges_v > 1.0)) {
        return SH_GSK_PASSIVE;
    }
    if (dur > 0.0) return SH_GSK_DURATION;
    if (charges_v > 1.0) return SH_GSK_CHARGES;
    return SH_GSK_INSTANT;
}

static void add_pct_or_flat(ShBuff *bf, double v, ShAddMod pct_mod, ShAddMod flat_mod) {
    if (!isfinite(v) || v == 0.0) return;
    if (fabs(v) > 5.0) {
        bf->add_mask |= (1u << flat_mod);
        bf->add_vals[flat_mod] += v;
    } else {
        bf->add_mask |= (1u << pct_mod);
        bf->add_vals[pct_mod] += v;
    }
}

static void generic_apply_hit_effects(ShGenericKit *kit, ShBattle *b, ShUnit *u, int32_t target_slot, double dealt) {
    if (!kit || !b || !u) return;

    /* Non-medic ally heal on hit */
    if (kit->heal_scale > 0.0 && (kit->meta.ally_heal || kit->subprof != SH_SUBPROF_MEDIC)) {
        double heal_amt = sh_unit_stats_fast(b, u)->atk * kit->heal_scale;
        if (heal_amt > 0.0) {
            if (kit->meta.ally_heal_all && u->ally_idx >= 0 && b->ally_ranges) {
                const ShAllyRange *ar = &b->ally_ranges[u->ally_idx];
                for (int32_t i = 0; i < b->ally_count; i++) {
                    int32_t aslot = b->ally_slots[i];
                    ShUnit *a = &b->units[aslot];
                    if (!a->alive || !a->deployed || a->kind == SH_KIND_DEVICE) continue;
                    if (kit->meta.ally_heal_others_only && a == u) continue;
                    if (!sh_grid_in_bounds(a->tile_r, a->tile_c)) continue;
                    int32_t ak = a->tile_r * SH_COLS + a->tile_c;
                    if ((ar->range_key_bits[ak >> 6] & (UINT64_C(1) << (ak & 63))) == 0u) continue;
                    sh_heal_unit(b, u->slot, aslot, heal_amt, false);
                }
            } else if (kit->meta.ally_heal) {
                int32_t best = find_lowest_hp_ally(b, u, true, kit->meta.ally_heal_others_only);
                if (best < 0) best = find_lowest_hp_ally(b, u, false, kit->meta.ally_heal_others_only);
                if (best >= 0) sh_heal_unit(b, u->slot, best, heal_amt, false);
            }
        }
    }

    if (!is_valid_unit_slot(b, target_slot)) return;
    ShUnit *tgt = &b->units[target_slot];
    if (!tgt->alive) return;

    /* Element damage on hit */
    if (kit->elem_ratio > 0.0 && kit->elem_id >= 0 && kit->elem_id < SH_ELEM_COUNT) {
        double eamt = kit->meta.elem_of_damage
            ? (dealt * kit->elem_ratio)
            : (sh_unit_stats_fast(b, u)->atk * kit->elem_ratio);
        if (eamt > 0.0) {
            sh_apply_element(b, u->slot, target_slot, (ShElemId)kit->elem_id, eamt);
        }
    }

    /* Status on hit */
    if (kit->meta.hit_status != SH_STATUS_NONE && kit->meta.hit_status_dur > 0.0 && tgt->alive) {
        bool ok = true;
        if (kit->meta.hit_status_prob > 0.0 && kit->meta.hit_status_prob < 1.0) {
            ok = sh_rng_chance(&b->rng, kit->meta.hit_status_prob);
        }
        if (ok) {
            sh_unit_apply_status(b, tgt, kit->meta.hit_status, kit->meta.hit_status_dur, 0.0, u->slot);
        }
    }

    /* Displacement push / pull on hit */
    if (kit->has_force && tgt->alive && tgt->side == SH_SIDE_ENEMY) {
        if (kit->is_pull) {
            sh_pull_to_front(b, u->slot, target_slot, kit->force_level);
        } else {
            sh_push_unit(b, u->slot, target_slot, kit->force_level,
                         kit->is_directional_push, kit->push_effect);
        }
    }
}

static void generic_skill_on_start(ShSkillRuntime *rt, ShBattle *b, ShUnit *u, void *user_data) {
    (void)rt;
    ShGenericKit *kit = (ShGenericKit *)user_data;
    if (!kit || !b || !u) return;

    /* Apply attack profile overrides while skill is active */
    if (u->ally_idx >= 0 && b->ally_ranges && kit->generic_kind != SH_GSK_PASSIVE) {
        ShAttackProfile *prof = &b->ally_ranges[u->ally_idx].profile;
        if (!kit->saved_profile_valid) {
            kit->saved_profile = *prof;
            kit->saved_profile_valid = true;
        }
        if (kit->has_dmg_type) {
            prof->dmg_type = (uint8_t)kit->dmg_type;
            if (kit->dmg_type == SH_DMG_HEAL) prof->is_heal = true;
        }
        if (kit->splash_radius > 0.0) {
            prof->splash_radius = kit->splash_radius;
            if (prof->splash_mul <= 0.0) prof->splash_mul = 1.0;
        }
        if (kit->max_targets > 0) prof->max_targets = kit->max_targets;
        if (kit->multi_hit > 1) prof->multi_hit = kit->multi_hit;
        if (kit->no_attack) prof->no_attack = true;
        if (kit->atk_scale > 0.0) prof->dmg_mul = kit->atk_scale;
        if (kit->heal_scale > 0.0 && prof->is_heal) prof->dmg_mul = kit->heal_scale;
        if (kit->def_ignore_flat > 0.0) prof->def_ignore_flat += kit->def_ignore_flat;
        if (kit->def_ignore_pct > 0.0) prof->def_ignore_pct += kit->def_ignore_pct;
        if (kit->res_ignore_flat > 0.0) prof->res_ignore_flat += kit->res_ignore_flat;
        if (kit->res_ignore_pct > 0.0) prof->res_ignore_pct += kit->res_ignore_pct;
        if (kit->elem_ratio > 0.0 && kit->elem_id >= 0) {
            prof->elem_id = kit->elem_id;
            prof->elem_ratio = kit->elem_ratio;
        }
    }

    /* DP gain on start */
    if (kit->dp_gain > 0.0 && u->player_idx >= 0 && u->player_idx < b->player_count) {
        double next = b->players[u->player_idx].dp + kit->dp_gain;
        if (next > b->cfg.dp_max) next = b->cfg.dp_max;
        b->players[u->player_idx].dp = next;
    }

    /* Self HP loss or self heal on start */
    if (kit->meta.self_hp_loss_ratio > 0.0 && kit->meta.self_hp_loss_ratio <= 1.0) {
        double loss = u->hp * kit->meta.self_hp_loss_ratio;
        if (loss > 0.0 && u->hp - loss >= 1.0) {
            sh_deal_hp_lose(b, u->slot, u->slot, loss);
        }
    } else if (kit->meta.self_heal_ratio > 0.0 && kit->meta.self_heal_ratio <= 1.0) {
        double amt = sh_unit_stats_fast(b, u)->max_hp * kit->meta.self_heal_ratio;
        if (amt > 0.0) sh_heal_unit(b, u->slot, u->slot, amt, true);
    }

    /* Shield on start */
    if (kit->shield_val > 0.0) {
        double total = kit->shield_is_ratio
            ? (sh_unit_stats_fast(b, u)->max_hp * kit->shield_val)
            : kit->shield_val;
        if (total > 0.0) {
            ShBuff sb;
            memset(&sb, 0, sizeof(sb));
            sb.key_hash = sh_key_hash("generic:shield") ^ (uint32_t)(u->id + 1);
            sb.source_uid = u->slot;
            sb.duration = (kit->shield_duration > 0.0) ? kit->shield_duration : INFINITY;
            sb.stacks = 1;
            sb.max_stacks = 1;
            sb.refresh = SH_REFRESH_REPLACE;
            sb.shield = total;
            sb.visible = true;
            sh_unit_add_buff(b, u, &sb);
            kit->shield_decay_total = total;
            kit->shield_decay_acc = 0.0;
        }
    }

    /* Start AoE status on enemies in range */
    if (kit->meta.start_status != SH_STATUS_NONE && kit->meta.start_status_dur > 0.0) {
        int32_t limit = kit->max_targets > 0 ? kit->max_targets : SH_MAX_ENEMIES;
        int32_t applied = 0;
        for (int32_t i = 0; i < b->enemy_count && applied < limit; i++) {
            ShUnit *e = &b->units[b->enemy_slots[i]];
            if (!enemy_in_unit_range(b, u, e)) continue;
            sh_unit_apply_status(b, e, kit->meta.start_status, kit->meta.start_status_dur, 0.0, u->slot);
            applied++;
        }
    }

    /* Emit SH_HOOK_SKILL_START on bus if listeners exist */
    if (kit->bus && sh_hooks_has(kit->bus, SH_HOOK_SKILL_START)) {
        ShHookCtx sctx;
        sh_hook_ctx_init(&sctx);
        sctx.unit_slot = u->slot;
        sctx.source_slot = u->slot;
        sh_hooks_emit(kit->bus, b, SH_HOOK_SKILL_START, &sctx);
    }
}

static void generic_skill_on_end(ShSkillRuntime *rt, ShBattle *b, ShUnit *u,
                                 ShSkillEndReason reason, void *user_data) {
    (void)rt;
    ShGenericKit *kit = (ShGenericKit *)user_data;
    if (!kit || !b || !u) return;

    /* Restore base attack profile */
    if (kit->saved_profile_valid && u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].profile = kit->saved_profile;
        kit->saved_profile_valid = false;
    }

    if (reason != SH_SK_END_DEATH && u->alive && kit->meta.self_stun_on_end > 0.0) {
        sh_unit_apply_status(b, u, SH_STATUS_STUN, kit->meta.self_stun_on_end, 0.0, u->slot);
    }

    if (kit->bus && sh_hooks_has(kit->bus, SH_HOOK_SKILL_END)) {
        ShHookCtx sctx;
        sh_hook_ctx_init(&sctx);
        sctx.unit_slot = u->slot;
        sctx.source_slot = u->slot;
        sh_hooks_emit(kit->bus, b, SH_HOOK_SKILL_END, &sctx);
    }
}

static void generic_skill_on_hit(ShSkillRuntime *rt, ShBattle *b, ShUnit *u,
                                 int32_t target_slot, double dealt, void *user_data) {
    (void)rt;
    ShGenericKit *kit = (ShGenericKit *)user_data;
    generic_apply_hit_effects(kit, b, u, target_slot, dealt);
}

bool sh_generic_kit_build(ShGenericKit *kit, ShSubProf subprof,
                          const ShBlackboard *bb, const ShGenericSkillMeta *meta) {
    if (!kit) return false;
    memset(kit, 0, sizeof(*kit));
    kit->subprof = subprof;
    kit->unit_slot = -1;
    kit->counter_ready_at = -INFINITY;
    kit->elem_id = -1;
    if (bb) kit->bb = *bb;
    if (meta) kit->meta = *meta;
    else sh_generic_meta_init(&kit->meta);

    kit->generic_kind = sh_generic_infer_kind(&kit->bb, &kit->meta);
    bool is_passive = (kit->generic_kind == SH_GSK_PASSIVE);

    double sp_cost = kit->meta.sp_cost;
    sh_bb_get_stat(&kit->bb, "sp_cost", &sp_cost);
    double init_sp = kit->meta.init_sp;
    sh_bb_get_stat(&kit->bb, "init_sp", &init_sp);
    double duration = kit->meta.duration;
    sh_bb_get_stat(&kit->bb, "duration", &duration);

    int32_t ammo_max = 0;
    if (kit->generic_kind == SH_GSK_AMMO) {
        double av = 8.0;
        if (!sh_bb_get_stat(&kit->bb, "trigger_time", &av)) {
            if (!sh_bb_get_stat(&kit->bb, "ammo", &av)) {
                sh_bb_get_stat(&kit->bb, "cnt", &av);
            }
        }
        ammo_max = (int32_t)floor(av);
        if (ammo_max < 1) ammo_max = 1;
    }

    int32_t max_charges = kit->meta.max_charges > 1 ? kit->meta.max_charges : 1;
    double cv = 0.0;
    if (sh_bb_get_stat(&kit->bb, "charges", &cv) || sh_bb_get_stat(&kit->bb, "max_charges", &cv)) {
        int32_t ci = (int32_t)floor(cv);
        if (ci > 1) max_charges = ci;
    }

    ShSkillKind rt_kind = SH_SK_INSTANT;
    switch (kit->generic_kind) {
        case SH_GSK_DURATION: rt_kind = SH_SK_DURATION; break;
        case SH_GSK_AMMO:     rt_kind = SH_SK_AMMO;     break;
        case SH_GSK_TOGGLE:   rt_kind = SH_SK_TOGGLE;   break;
        case SH_GSK_PASSIVE:  rt_kind = SH_SK_PASSIVE;  break;
        case SH_GSK_CHARGES:
        case SH_GSK_INSTANT:
        default:              rt_kind = SH_SK_INSTANT;  break;
    }

    sh_skill_rt_init(&kit->skill_rt, rt_kind, kit->meta.trigger, kit->meta.sp_type,
                     sp_cost, init_sp, duration > 0.0 ? duration : 0.0,
                     ammo_max, max_charges);

    /* Synthesize skill buff modifiers from blackboard */
    ShBuff sb;
    memset(&sb, 0, sizeof(sb));
    sb.duration = INFINITY;
    sb.stacks = 1;
    sb.max_stacks = 1;
    sb.refresh = SH_REFRESH_REPLACE;

    double v = 0.0;
    if (sh_bb_get_stat(&kit->bb, "atk", &v)) add_pct_or_flat(&sb, v, SH_ADD_ATK_PCT, SH_ADD_ATK_FLAT);
    if (sh_bb_get_stat(&kit->bb, "def", &v)) add_pct_or_flat(&sb, v, SH_ADD_DEF_PCT, SH_ADD_DEF_FLAT);
    if (sh_bb_get_stat(&kit->bb, "max_hp", &v)) add_pct_or_flat(&sb, v, SH_ADD_HP_PCT, SH_ADD_HP_FLAT);
    if (sh_bb_get_stat(&kit->bb, "attack_speed", &v) && v != 0.0) {
        sb.add_mask |= (1u << SH_ADD_ASPD);
        sb.add_vals[SH_ADD_ASPD] += v;
    }
    if (sh_bb_get_stat(&kit->bb, "base_attack_time", &v) && v != 0.0) {
        sb.add_mask |= (1u << SH_ADD_BAT_PCT);
        sb.add_vals[SH_ADD_BAT_PCT] = (v < -0.9) ? -0.9 : v;
    }
    if (sh_bb_get_stat(&kit->bb, "magic_resistance", &v) && v != 0.0) {
        if (fabs(v) < 1.0) {
            sb.mul_mask |= (1u << SH_MUL_RES);
            double rm = 1.0 + v;
            sb.mul_vals[SH_MUL_RES] = rm > 0.0 ? rm : 0.0;
        } else {
            sb.add_mask |= (1u << SH_ADD_RES_FLAT);
            sb.add_vals[SH_ADD_RES_FLAT] += v;
        }
    }
    if (sh_bb_get_stat(&kit->bb, "damage_scale", &v) && v > 0.0) {
        sb.mul_mask |= (1u << SH_MUL_DMG_DEALT);
        sb.mul_vals[SH_MUL_DMG_DEALT] = v;
    }
    if (sh_bb_get_stat(&kit->bb, "damage_resistance", &v) && v > 0.0 && v < 1.0) {
        sb.mul_mask |= (1u << SH_MUL_DMG_TAKEN);
        sb.mul_vals[SH_MUL_DMG_TAKEN] = 1.0 - v;
    }
    if (sh_bb_get_stat(&kit->bb, "block_cnt", &v) && v != 0.0) {
        sb.add_mask |= (1u << SH_ADD_BLOCK_CNT);
        sb.add_vals[SH_ADD_BLOCK_CNT] += v;
    }
    if (sh_bb_get_stat(&kit->bb, "taunt_level", &v) && v != 0.0) {
        sb.add_mask |= (1u << SH_ADD_TAUNT);
        sb.add_vals[SH_ADD_TAUNT] += v;
    }
    if (sh_bb_get_stat(&kit->bb, "hp_recovery_per_sec", &v) && v > 0.0) {
        sb.add_mask |= (1u << SH_ADD_HP_REGEN);
        sb.add_vals[SH_ADD_HP_REGEN] += v;
    }
    if (sh_bb_get_stat(&kit->bb, "hp_recovery_per_sec_by_max_hp_ratio", &v) && v > 0.0) {
        sb.add_mask |= (1u << SH_ADD_HP_REGEN_RATIO);
        sb.add_vals[SH_ADD_HP_REGEN_RATIO] += v;
    }
    if (sh_bb_get_stat(&kit->bb, "sp_recovery_per_sec", &v) && v != 0.0) {
        sb.add_mask |= (1u << SH_ADD_SP_RECOVERY_FLAT);
        sb.add_vals[SH_ADD_SP_RECOVERY_FLAT] += v;
    }

    /* Defense / Resistance ignore */
    if (sh_bb_get_stat(&kit->bb, "def_penetrate_fixed", &v) && v > 0.0) {
        kit->def_ignore_flat = v;
        sb.add_mask |= (1u << SH_ADD_DEF_IGNORE_FLAT);
        sb.add_vals[SH_ADD_DEF_IGNORE_FLAT] += v;
    }
    if (sh_bb_get_stat(&kit->bb, "def_ignore", &v) && v > 0.0) {
        if (v < 1.0) {
            kit->def_ignore_pct = v;
            sb.add_mask |= (1u << SH_ADD_DEF_IGNORE_PCT);
            sb.add_vals[SH_ADD_DEF_IGNORE_PCT] += v;
        } else {
            kit->def_ignore_flat += v;
            sb.add_mask |= (1u << SH_ADD_DEF_IGNORE_FLAT);
            sb.add_vals[SH_ADD_DEF_IGNORE_FLAT] += v;
        }
    }
    if (sh_bb_get_stat(&kit->bb, "magic_resist_penetrate_fixed", &v) && v > 0.0) {
        kit->res_ignore_flat = v;
        sb.add_mask |= (1u << SH_ADD_RES_IGNORE_FLAT);
        sb.add_vals[SH_ADD_RES_IGNORE_FLAT] += v;
    }
    if (sh_bb_get_stat(&kit->bb, "res_ignore", &v) && v > 0.0) {
        if (v < 1.0) {
            kit->res_ignore_pct = v;
            sb.add_mask |= (1u << SH_ADD_RES_IGNORE_PCT);
            sb.add_vals[SH_ADD_RES_IGNORE_PCT] += v;
        } else {
            kit->res_ignore_flat += v;
            sb.add_mask |= (1u << SH_ADD_RES_IGNORE_FLAT);
            sb.add_vals[SH_ADD_RES_IGNORE_FLAT] += v;
        }
    }

    /* Range extend */
    if (!is_passive) {
        if (sh_bb_get_stat(&kit->bb, "range_extend", &v) ||
            sh_bb_get_stat(&kit->bb, "ability_range_forward_extend", &v)) {
            int32_t ext = sh_js_round_i32(v);
            if (ext > 0) {
                kit->range_extend = ext;
                sb.add_mask |= (1u << SH_ADD_RANGE_EXTEND);
                sb.add_vals[SH_ADD_RANGE_EXTEND] = (double)ext;
            }
        }
        if (sh_bb_get_attack(&kit->bb, "max_target", &v) && v > 0.0) {
            kit->max_targets = (int32_t)floor(v);
        }
        if (sh_bb_get_attack(&kit->bb, "atk_scale", &v) && v > 0.0) {
            kit->atk_scale = v;
        }
        if (sh_bb_get_attack(&kit->bb, "heal_scale", &v) && v > 0.0) {
            kit->heal_scale = v;
        }
        if (sh_bb_get_attack(&kit->bb, "times", &v) && v > 1.0) {
            int32_t t = (int32_t)floor(v);
            kit->multi_hit = t > 10 ? 10 : t;
        }
        if (sh_bb_get_attack(&kit->bb, "splash_radius", &v) ||
            sh_bb_get(&kit->bb, "attack@range_radius", &v)) {
            if (v > 0.0 && v < 5.0) kit->splash_radius = v;
        }
        if (kit->meta.dmg_type_override >= 0 && kit->meta.dmg_type_override <= SH_DMG_HEAL) {
            kit->has_dmg_type = true;
            kit->dmg_type = (ShDmgType)kit->meta.dmg_type_override;
        } else if (sh_bb_get_stat(&kit->bb, "dmg_type", &v)) {
            int32_t dt_i = (int32_t)floor(v);
            if (dt_i >= 0 && dt_i <= SH_DMG_HEAL) {
                kit->has_dmg_type = true;
                kit->dmg_type = (ShDmgType)dt_i;
            }
        }
        if (kit->meta.stop_attack && kit->generic_kind == SH_GSK_DURATION) {
            kit->no_attack = true;
        }
        if (sh_bb_get_stat(&kit->bb, "elem_ratio", &v) ||
            sh_bb_get_stat(&kit->bb, "ep_damage_ratio", &v)) {
            if (v > 0.0) {
                kit->elem_ratio = v;
                kit->elem_id = (kit->meta.elem_id >= 0 && kit->meta.elem_id < SH_ELEM_COUNT)
                    ? kit->meta.elem_id : (int32_t)SH_ELEM_BURN;
            }
        }
        if (sh_bb_get_stat(&kit->bb, "force_level", &v) ||
            sh_bb_get_stat(&kit->bb, "force", &v)) {
            kit->has_force = true;
            kit->force_level = sh_js_round_i32(v);
            kit->is_pull = kit->meta.is_pull || (subprof == SH_SUBPROF_HOOKMASTER);
            kit->is_directional_push = !kit->is_pull && (kit->meta.is_directional_push || subprof == SH_SUBPROF_PUSHER);
            kit->push_effect = kit->meta.push_effect;
        }
        if (sh_bb_get_stat(&kit->bb, "cost", &v) && v > 0.0) {
            kit->dp_gain = v;
        }
    }

    /* Shield key (flat if > 5.0, ratio of max_hp if <= 5.0 or shield_max_hp_ratio) */
    if (sh_bb_get_stat(&kit->bb, "shield_max_hp_ratio", &v) && v > 0.0) {
        kit->shield_val = v;
        kit->shield_is_ratio = true;
    } else if (sh_bb_get_stat(&kit->bb, "shield", &v) && v > 0.0) {
        kit->shield_val = v;
        kit->shield_is_ratio = (v <= 5.0);
    }
    if (kit->shield_val > 0.0) {
        double sd = duration > 0.0 ? duration : 0.0;
        sh_bb_get_stat(&kit->bb, "shield_max_duration", &sd);
        kit->shield_duration = sd;
    }

    if (sb.add_mask != 0u || sb.mul_mask != 0u || sb.flags != 0u) {
        kit->skill_rt.has_skill_buff = true;
        kit->skill_rt.skill_buff = sb;
    }

    /* Instant / charges skills queue a pending attack override when they modify attack/targeting/mods */
    if (rt_kind == SH_SK_INSTANT &&
        (kit->atk_scale > 0.0 || kit->heal_scale > 0.0 || kit->splash_radius > 0.0 ||
         kit->has_force || kit->elem_ratio > 0.0 || kit->max_targets > 0 ||
         kit->skill_rt.has_skill_buff)) {
        kit->skill_rt.has_attack_override = true;
    }

    /* Initialize profession state */
    switch (subprof) {
        case SH_SUBPROF_BOOMERANG:
            sh_boomerang_pool_init(&kit->prof_state.boomerang);
            break;
        case SH_SUBPROF_CHAIN:
        case SH_SUBPROF_CHAIN_MEDIC:
            memset(&kit->prof_state.chain, 0, sizeof(kit->prof_state.chain));
            kit->prof_state.chain.max_targets = kit->meta.chain_max_targets > 0 ? kit->meta.chain_max_targets : 3;
            kit->prof_state.chain.bounce_mul = kit->meta.chain_bounce_mul > 0.0
                ? kit->meta.chain_bounce_mul : (subprof == SH_SUBPROF_CHAIN_MEDIC ? 0.75 : 0.85);
            kit->prof_state.chain.radius = SH_CHAIN_RADIUS;
            kit->prof_state.chain.sluggish_dur = (subprof == SH_SUBPROF_CHAIN) ? 0.5 : 0.0;
            kit->prof_state.chain.slow_status = SH_STATUS_SLUGGISH;
            kit->prof_state.chain.can_hit_fly = true;
            break;
        case SH_SUBPROF_MEDIC:
            memset(&kit->prof_state.medic, 0, sizeof(kit->prof_state.medic));
            kit->prof_state.medic.mode = (kit->meta.medic_multi_count > 1) ? SH_HEAL_MULTI : SH_HEAL_SINGLE;
            kit->prof_state.medic.count = kit->meta.medic_multi_count > 1 ? kit->meta.medic_multi_count : 1;
            kit->prof_state.medic.bounce_mul = 0.75;
            kit->prof_state.medic.far_mul = kit->meta.medic_far_mul > 0.0 ? kit->meta.medic_far_mul : 1.0;
            kit->prof_state.medic.near_dist = 2;
            kit->prof_state.medic.element_heal_ratio = kit->meta.medic_elem_heal_ratio;
            break;
        case SH_SUBPROF_DRONE:
            sh_funnel_init(&kit->prof_state.drone,
                           kit->meta.funnel_init_scale > 0.0 ? kit->meta.funnel_init_scale : SH_FUNNEL_INIT_DEFAULT,
                           kit->meta.funnel_delta_scale > 0.0 ? kit->meta.funnel_delta_scale : SH_FUNNEL_DELTA_DEFAULT,
                           kit->meta.funnel_max_scale > 0.0 ? kit->meta.funnel_max_scale : SH_FUNNEL_MAX_DEFAULT);
            break;
        case SH_SUBPROF_MYSTIC:
            sh_mystic_init(&kit->prof_state.mystic,
                           kit->meta.mystic_store_max > 0 ? kit->meta.mystic_store_max : 3);
            break;
        case SH_SUBPROF_DOLLKEEPER:
            sh_doll_init(&kit->prof_state.doll,
                         kit->meta.doll_swap_dur,
                         kit->meta.doll_hp_mul,
                         kit->meta.doll_no_attack);
            break;
        case SH_SUBPROF_REAPER:
            sh_reaper_queue_init(&kit->prof_state.reaper);
            break;
        case SH_SUBPROF_MERCHANT:
            sh_merchant_init(&kit->prof_state.merchant,
                             kit->meta.merchant_interval > 0.0 ? kit->meta.merchant_interval : SH_MERCHANT_INTERVAL_DEFAULT,
                             kit->meta.merchant_cost > 0.0 ? kit->meta.merchant_cost : SH_MERCHANT_COST_DEFAULT);
            break;
        case SH_SUBPROF_BARD:
            sh_bard_init(&kit->prof_state.bard, kit->meta.bard_aura_ratio);
            break;
        case SH_SUBPROF_FORTRESS:
            kit->fortress_mode = SH_FORTRESS_RANGED_ARTILLERY;
            break;
        default:
            break;
    }

    return true;
}

static void generic_on_tick(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShGenericKit *kit = (ShGenericKit *)user_ctx;
    if (!kit || !b || b->finished || !is_valid_unit_slot(b, kit->unit_slot)) return;
    ShUnit *u = &b->units[kit->unit_slot];
    if (!u->alive || !u->deployed) return;

    double dt = (ctx && ctx->dt > 0.0) ? ctx->dt : b->dt;

    /* Activate passive buff once alive */
    if (kit->generic_kind == SH_GSK_PASSIVE && !kit->passive_applied) {
        kit->passive_applied = true;
        sh_skill_rt_reset(&kit->skill_rt, b, u, 0.0);
    }

    /* Detect native battle.c attacks to drive ammo / instant / charges / on-attack SP */
    if (u->stat_attacks > kit->last_stat_attacks) {
        int32_t delta = u->stat_attacks - kit->last_stat_attacks;
        kit->last_stat_attacks = u->stat_attacks;
        for (int32_t k = 0; k < delta && u->alive; k++) {
            bool was_active = kit->skill_rt.active || kit->skill_rt.pending_attack;
            int32_t primary = find_primary_enemy_in_range(b, u);
            sh_skill_rt_on_attack(&kit->skill_rt, b, u);
            if (was_active && primary >= 0) {
                generic_apply_hit_effects(kit, b, u, primary, sh_unit_stats_fast(b, u)->atk);
            }
        }
    }

    /* Tick ShSkillRuntime and auto-cast when ready */
    sh_skill_rt_tick(&kit->skill_rt, b, u, dt);
    if (kit->generic_kind != SH_GSK_PASSIVE && !kit->skill_rt.active) {
        bool is_healer = (kit->subprof == SH_SUBPROF_MEDIC || kit->subprof == SH_SUBPROF_CHAIN_MEDIC ||
                          (u->ally_idx >= 0 && b->ally_ranges && b->ally_ranges[u->ally_idx].profile.is_heal));
        bool has_target = is_healer
            ? unit_has_injured_ally_in_range(b, u, kit->skill_rt.ally_hp_threshold)
            : unit_has_enemy_in_range(b, u);
        bool ally_low = unit_has_injured_ally_in_range(b, u, kit->skill_rt.ally_hp_threshold);
        if (sh_skill_rt_can_cast(&kit->skill_rt, b, u, has_target, ally_low)) {
            sh_skill_rt_cast(&kit->skill_rt, b, u);
        }
    }

    /* Shield linear decay if configured */
    if (kit->meta.shield_decays && kit->shield_decay_total > 0.0 && kit->shield_duration > 0.0) {
        kit->shield_decay_acc += dt;
        while (kit->shield_decay_acc + 1e-9 >= 0.5) {
            kit->shield_decay_acc -= 0.5;
            uint32_t sk = sh_key_hash("generic:shield") ^ (uint32_t)(u->id + 1);
            int32_t bidx = sh_unit_find_buff(b, u, sk);
            if (bidx >= 0) {
                ShBuff *bf = &b->buff_pool[u->buff_ids[bidx]];
                double drop = kit->shield_decay_total * 0.5 / kit->shield_duration;
                bf->shield = (bf->shield > drop) ? (bf->shield - drop) : 0.0;
                sh_unit_mark_dirty(u);
            }
        }
    }

    /* Profession tick drivers */
    switch (kit->subprof) {
        case SH_SUBPROF_BOOMERANG:
            sh_boomerang_tick(&kit->prof_state.boomerang, b, dt);
            break;
        case SH_SUBPROF_DOLLKEEPER:
            sh_doll_tick(&kit->prof_state.doll, b, u, dt);
            break;
        case SH_SUBPROF_REAPER:
            sh_reaper_queue_tick(&kit->prof_state.reaper, b, u);
            break;
        case SH_SUBPROF_MERCHANT:
            sh_prof_merchant_tick(&kit->prof_state.merchant, b, u, dt);
            break;
        case SH_SUBPROF_BARD:
            sh_prof_bard_tick(&kit->prof_state.bard, b, u, dt);
            break;
        case SH_SUBPROF_FORTRESS:
            if (u->ally_idx >= 0 && b->ally_ranges) {
                ShAttackProfile eff;
                const ShAttackProfile *base = kit->saved_profile_valid ? &kit->saved_profile : &b->ally_ranges[u->ally_idx].profile;
                sh_prof_fortress_effective_profile(b, u, base, &eff, &kit->fortress_mode);
            }
            break;
        default:
            break;
    }
}

static void generic_on_attack(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShGenericKit *kit = (ShGenericKit *)user_ctx;
    if (!kit || !b || !ctx) return;
    int32_t src = ctx->source_slot >= 0 ? ctx->source_slot : ctx->unit_slot;
    if (src != kit->unit_slot || !is_valid_unit_slot(b, src)) return;
    ShUnit *u = &b->units[src];
    if (!u->alive || !u->deployed) return;

    kit->last_stat_attacks = u->stat_attacks;
    sh_skill_rt_on_attack(&kit->skill_rt, b, u);

    const ShUnitStats *us = sh_unit_stats_fast(b, u);
    int32_t tgt = ctx->target_slot;
    ShDmgType dt_type = (u->ally_idx >= 0 && b->ally_ranges)
        ? (ShDmgType)b->ally_ranges[u->ally_idx].profile.dmg_type : SH_DMG_PHYS;

    switch (kit->subprof) {
        case SH_SUBPROF_BOOMERANG:
            if (tgt >= 0 && sh_boomerang_can_attack(&kit->prof_state.boomerang, src)) {
                sh_boomerang_throw(&kit->prof_state.boomerang, b, src, tgt, us->atk, dt_type, 1.0, SH_BOOMERANG_OUT_SPEED);
            }
            break;
        case SH_SUBPROF_CHAIN:
            if (tgt >= 0) {
                sh_prof_chain_attack(b, src, tgt, us->atk, SH_DMG_ARTS, &kit->prof_state.chain, NULL, NULL);
            }
            break;
        case SH_SUBPROF_CHAIN_MEDIC:
            if (tgt >= 0) {
                sh_prof_chain_heal(b, src, tgt, us->atk, kit->prof_state.chain.max_targets,
                                   kit->prof_state.chain.bounce_mul, NULL, NULL, NULL, NULL);
            }
            break;
        case SH_SUBPROF_MEDIC:
            if (tgt >= 0) {
                double scale = (kit->skill_rt.active && kit->heal_scale > 0.0) ? kit->heal_scale : 1.0;
                sh_prof_heal_execute(b, src, tgt, us->atk * scale, &kit->prof_state.medic, NULL, NULL);
            }
            break;
        case SH_SUBPROF_DRONE:
            if (tgt >= 0 && is_valid_unit_slot(b, tgt)) {
                double scale = sh_funnel_step(&kit->prof_state.drone, b->units[tgt].id);
                sh_deal_damage(b, src, tgt, us->atk * scale, SH_DMG_ARTS, 1.0, 0.0, 0.0, 0.0, 0.0, false);
            }
            break;
        case SH_SUBPROF_MYSTIC:
            if (tgt >= 0) {
                sh_prof_mystic_attack(&kit->prof_state.mystic, b, src, tgt, us->atk, SH_DMG_ARTS, NULL);
            } else {
                sh_mystic_store(&kit->prof_state.mystic);
            }
            break;
        default:
            break;
    }
}

static void generic_on_hit(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShGenericKit *kit = (ShGenericKit *)user_ctx;
    if (!kit || !b || !ctx) return;
    if (ctx->source_slot != kit->unit_slot || !is_valid_unit_slot(b, kit->unit_slot)) return;
    ShUnit *u = &b->units[kit->unit_slot];
    if (!u->alive || !u->deployed) return;

    sh_skill_rt_on_hit_dealt(&kit->skill_rt, b, u, ctx->target_slot, ctx->amount);

    /* Profession on-hit self-heal (musha / reaper) */
    if (kit->subprof == SH_SUBPROF_MUSHA) {
        double h = kit->meta.musha_self_heal > 0.0 ? kit->meta.musha_self_heal : 70.0;
        sh_prof_musha_on_hit(b, u->slot, h);
    } else if (kit->subprof == SH_SUBPROF_REAPER) {
        double h = kit->meta.reaper_self_heal > 0.0 ? kit->meta.reaper_self_heal : 50.0;
        sh_reaper_queue_record_hit(&kit->prof_state.reaper, b, u, h);
    }
}

static void generic_on_damaged(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShGenericKit *kit = (ShGenericKit *)user_ctx;
    if (!kit || !b || !ctx) return;
    if (ctx->target_slot != kit->unit_slot || !is_valid_unit_slot(b, kit->unit_slot)) return;
    ShUnit *u = &b->units[kit->unit_slot];
    if (!u->alive || !u->deployed) return;

    sh_skill_rt_on_hit_taken(&kit->skill_rt, b, u);

    /* Counter-damage while skill is active */
    if (kit->meta.has_counter && kit->skill_rt.active && b->time >= kit->counter_ready_at - 1e-9) {
        int32_t src = ctx->source_slot;
        if (!is_valid_unit_slot(b, src)) return;
        ShUnit *attacker = &b->units[src];
        if (attacker->side != SH_SIDE_ENEMY) return;

        kit->counter_ready_at = b->time + kit->meta.counter_cd;
        const ShUnitStats *us = sh_unit_stats_fast(b, u);
        double amt = (kit->meta.counter_use_def ? us->def : us->atk) * kit->meta.counter_scale;
        if (amt > 0.0) {
            if (kit->meta.counter_around) {
                for (int32_t i = 0; i < b->enemy_count; i++) {
                    int32_t eslot = b->enemy_slots[i];
                    ShUnit *e = &b->units[eslot];
                    if (!e->alive || e->hidden) continue;
                    if (kit->meta.counter_ground_only && sh_unit_is_flying_fast(b, e)) continue;
                    if (sh_hypot(e->x - u->x, e->y - u->y) <= 1.5 + 1e-9) {
                        sh_deal_damage(b, u->slot, eslot, amt, kit->meta.counter_dmg_type,
                                       1.0, 0.0, 0.0, 0.0, 0.0, false);
                    }
                }
            } else if (attacker->alive) {
                sh_deal_damage(b, u->slot, src, amt, kit->meta.counter_dmg_type,
                               1.0, 0.0, 0.0, 0.0, 0.0, false);
            }
        }
    }
}

static void generic_on_fatal(ShBattle *b, ShHookCtx *ctx, void *user_ctx) {
    ShGenericKit *kit = (ShGenericKit *)user_ctx;
    if (!kit || !b || !ctx || kit->subprof != SH_SUBPROF_DOLLKEEPER) return;
    int32_t uslot = ctx->unit_slot >= 0 ? ctx->unit_slot : ctx->target_slot;
    if (uslot != kit->unit_slot || !is_valid_unit_slot(b, uslot)) return;
    ShUnit *u = &b->units[uslot];
    if (sh_doll_on_fatal(&kit->prof_state.doll, b, u)) {
        ctx->prevented = true;
    }
}

bool sh_generic_kit_install(ShGenericKit *kit, ShBattle *b, ShHookBus *bus, int32_t unit_slot) {
    if (!kit || !b || !bus || !is_valid_unit_slot(b, unit_slot)) return false;
    ShUnit *u = &b->units[unit_slot];

    kit->battle = b;
    kit->bus = bus;
    kit->unit_slot = unit_slot;
    kit->last_stat_attacks = u->stat_attacks;
    kit->passive_applied = false;
    kit->saved_profile_valid = false;

    /* Disable legacy inline ShSkill so ShSkillRuntime is authoritative */
    if (u->ally_idx >= 0 && b->ally_ranges) {
        b->ally_ranges[u->ally_idx].skill.enabled = false;
        u->has_skill = false;
        if (kit->subprof == SH_SUBPROF_MEDIC || kit->subprof == SH_SUBPROF_CHAIN_MEDIC) {
            b->ally_ranges[u->ally_idx].profile.is_heal = true;
            b->ally_ranges[u->ally_idx].profile.dmg_type = SH_DMG_HEAL;
        }
    }

    kit->skill_rt.on_start = generic_skill_on_start;
    kit->skill_rt.on_end = generic_skill_on_end;
    kit->skill_rt.on_hit = generic_skill_on_hit;
    kit->skill_rt.user_data = kit;

    if (kit->generic_kind == SH_GSK_PASSIVE && u->alive && u->deployed) {
        kit->passive_applied = true;
        sh_skill_rt_reset(&kit->skill_rt, b, u, 0.0);
    }

    kit->h_tick = sh_hooks_on(bus, SH_HOOK_TICK, generic_on_tick, kit, 0, unit_slot, false);
    kit->h_attack = sh_hooks_on(bus, SH_HOOK_ATTACK, generic_on_attack, kit, 0, unit_slot, false);
    kit->h_hit = sh_hooks_on(bus, SH_HOOK_HIT, generic_on_hit, kit, 0, unit_slot, false);
    kit->h_damaged = sh_hooks_on(bus, SH_HOOK_DAMAGED, generic_on_damaged, kit, 0, unit_slot, false);
    if (kit->subprof == SH_SUBPROF_DOLLKEEPER) {
        kit->h_fatal = sh_hooks_on(bus, SH_HOOK_FATAL, generic_on_fatal, kit, 100, unit_slot, false);
    }
    kit->installed = true;
    return kit->h_tick != 0u;
}

void sh_generic_kit_uninstall(ShGenericKit *kit) {
    if (!kit || !kit->installed) return;
    if (kit->bus) {
        if (kit->h_tick) sh_hooks_off(kit->bus, kit->h_tick);
        if (kit->h_attack) sh_hooks_off(kit->bus, kit->h_attack);
        if (kit->h_hit) sh_hooks_off(kit->bus, kit->h_hit);
        if (kit->h_damaged) sh_hooks_off(kit->bus, kit->h_damaged);
        if (kit->h_fatal) sh_hooks_off(kit->bus, kit->h_fatal);
    }
    kit->h_tick = kit->h_attack = kit->h_hit = kit->h_damaged = kit->h_fatal = 0u;
    kit->installed = false;
    kit->bus = NULL;
    kit->battle = NULL;
}

/* =========================================================================
 * genericTalents (exact port of generic.js statTalentMods & genericTalents)
 * ========================================================================= */

bool sh_generic_talent_from_bb(const ShBlackboard *bb, int32_t talent_idx, ShBuff *out_buff) {
    if (!bb || !out_buff || bb->count <= 0) return false;
    ShBuff bf;
    memset(&bf, 0, sizeof(bf));
    char key_buf[48];
    snprintf(key_buf, sizeof(key_buf), "talent:generic:%d", talent_idx);
    bf.key_hash = sh_key_hash(key_buf);
    bf.source_uid = -1;
    bf.duration = INFINITY;
    bf.stacks = 1;
    bf.max_stacks = 1;
    bf.refresh = SH_REFRESH_REPLACE;
    bf.persist = true;

    bool any = false;
    for (int32_t i = 0; i < bb->count; i++) {
        const char *k = bb->entries[i].key;
        double v = bb->entries[i].value;
        if (!k || !isfinite(v)) return false;
        if (v == 0.0) continue;

        if (strcmp(k, "atk") == 0) {
            add_pct_or_flat(&bf, v, SH_ADD_ATK_PCT, SH_ADD_ATK_FLAT);
            any = true;
        } else if (strcmp(k, "def") == 0) {
            add_pct_or_flat(&bf, v, SH_ADD_DEF_PCT, SH_ADD_DEF_FLAT);
            any = true;
        } else if (strcmp(k, "max_hp") == 0) {
            add_pct_or_flat(&bf, v, SH_ADD_HP_PCT, SH_ADD_HP_FLAT);
            any = true;
        } else if (strcmp(k, "attack_speed") == 0) {
            bf.add_mask |= (1u << SH_ADD_ASPD);
            bf.add_vals[SH_ADD_ASPD] += v;
            any = true;
        } else {
            /* Unknown non-zero blackboard key -> needs hand-authored kit, never half-applied */
            return false;
        }
    }
    if (!any) return false;
    *out_buff = bf;
    return true;
}

int32_t sh_generic_talents_install(ShBattle *b, int32_t unit_slot,
                                   const ShBlackboard *talents, int32_t talent_count) {
    if (!b || !talents || talent_count <= 0 || !is_valid_unit_slot(b, unit_slot)) return 0;
    ShUnit *u = &b->units[unit_slot];
    int32_t installed = 0;
    for (int32_t i = 0; i < talent_count; i++) {
        ShBuff bf;
        if (!sh_generic_talent_from_bb(&talents[i], i, &bf)) continue;
        bf.source_uid = unit_slot;
        if (sh_unit_add_buff(b, u, &bf)) installed++;
    }
    return installed;
}
