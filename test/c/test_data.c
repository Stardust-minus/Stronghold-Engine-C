/* test/c/test_data.c — Verification suite for pure-C23 ShDataStore GameData Loader */

#define _POSIX_C_SOURCE 200809L

#include "stronghold/sh_data.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg); \
        return 1; \
    } \
} while (0)

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static double current_rss_mb(void) {
    FILE *fp = fopen("/proc/self/statm", "r");
    if (!fp) return 0.0;
    long total_pages = 0, rss_pages = 0;
    int ok = fscanf(fp, "%ld %ld", &total_pages, &rss_pages);
    fclose(fp);
    if (ok != 2) return 0.0;
    return ((double)rss_pages * 4096.0) / (1024.0 * 1024.0);
}

int main(int argc, char **argv) {
    /* Unit test null/invalid handling without external data dir */
    CHECK(sh_data_load_dir(NULL) == NULL, "sh_data_load_dir(NULL) must return NULL");
    CHECK(sh_data_load_dir("") == NULL, "sh_data_load_dir(\"\") must return NULL");
    CHECK(sh_data_find_stage(NULL, "x") == -1, "find_stage(NULL) must return -1");
    CHECK(sh_data_bb_get(NULL, 0, "atk", 42.0) == 42.0, "bb_get(NULL) returns default");

    ShBbEntry sample_bb[2] = {
        { "atk", 0.8 },
        { "duration", 15.0 }
    };
    CHECK(fabs(sh_data_bb_get(sample_bb, 2, "atk", 0.0) - 0.8) < 1e-12, "bb_get finds atk");
    CHECK(fabs(sh_data_bb_get(sample_bb, 2, "missing", -1.0) - (-1.0)) < 1e-12, "bb_get default on miss");

    const char *data_dir = getenv("SP_DATA_DIR");
    if ((!data_dir || !*data_dir) && argc > 1 && argv[1] && *argv[1]) {
        data_dir = argv[1];
    }
    if (!data_dir || !*data_dir) {
        printf("test_data: SP_DATA_DIR not set; skipping data directory load test (basic checks PASSED).\n");
        return 0;
    }

    double t0 = now_ms();
    ShDataStore *ds = sh_data_load_dir(data_dir);
    double load_ms = now_ms() - t0;
    double rss_mb = current_rss_mb();
    CHECK(ds != NULL, "sh_data_load_dir succeeded");

    /* 1. Exact loaded counts */
    CHECK(ds->stage_count == 13, "stages == 13");
    CHECK(ds->wave_count == 38, "waves == 38");
    CHECK(ds->enemy_count == 249, "enemies == 249");
    CHECK(ds->chess_count == 282, "chess == 282");
    CHECK(ds->bond_count == 23, "bonds == 23");
    CHECK(ds->item_count == 115, "items == 115");
    CHECK(ds->band_count == 40, "bands == 40");
    CHECK(ds->boss_count == 10, "bosses == 10");
    CHECK(ds->token_count == 22, "tokens == 22");
    CHECK(ds->garrison_count == 249, "garrisons == 249");

    /* 2. Exhaustive O(1) FNV-1a lookup verification for every loaded record */
    for (int32_t i = 0; i < ds->stage_count; i++) {
        CHECK(sh_data_find_stage(ds, ds->stages[i].id) == i, "find_stage exact");
    }
    for (int32_t i = 0; i < ds->enemy_count; i++) {
        CHECK(sh_data_find_enemy(ds, ds->enemies[i].key) == i, "find_enemy exact");
    }
    for (int32_t i = 0; i < ds->wave_count; i++) {
        CHECK(sh_data_find_wave(ds, ds->waves[i].id) == i, "find_wave exact");
    }
    for (int32_t i = 0; i < ds->chess_count; i++) {
        CHECK(sh_data_find_chess(ds, ds->chess[i].chess_id) == i, "find_chess exact");
    }
    for (int32_t i = 0; i < ds->bond_count; i++) {
        CHECK(sh_data_find_bond(ds, ds->bonds[i].bond_id) == i, "find_bond exact");
    }
    for (int32_t i = 0; i < ds->item_count; i++) {
        CHECK(sh_data_find_item(ds, ds->items[i].id) == i, "find_item exact");
    }
    for (int32_t i = 0; i < ds->band_count; i++) {
        CHECK(sh_data_find_band(ds, ds->bands[i].band_id) == i, "find_band exact");
    }
    for (int32_t i = 0; i < ds->boss_count; i++) {
        CHECK(sh_data_find_boss(ds, ds->bosses[i].boss_id) == i, "find_boss exact");
        CHECK(ds->bosses[i].enemy_idx >= 0, "boss enemy_idx resolved");
        CHECK(ds->bosses[i].blood_point[SH_DIFF_NORMAL] > 0.0, "boss NORMAL blood_point > 0");
    }
    for (int32_t i = 0; i < ds->token_count; i++) {
        CHECK(sh_data_find_token(ds, ds->tokens[i].token_id) == i, "find_token exact");
    }
    for (int32_t i = 0; i < ds->garrison_count; i++) {
        CHECK(sh_data_find_garrison(ds, ds->garrisons[i].garrison_id) == i, "find_garrison exact");
    }
    CHECK(sh_data_find_stage(ds, "__no_such_stage__") == -1, "find_stage miss returns -1");
    CHECK(sh_data_find_chess(ds, "__no_such_chess__") == -1, "find_chess miss returns -1");
    CHECK(sh_data_find_enemy(ds, "__no_such_enemy__") == -1, "find_enemy miss returns -1");

    /* 3. Field spot checks */
    int32_t e_dog = sh_data_find_enemy(ds, "enemy_1000_gopro_2");
    CHECK(e_dog >= 0, "enemy_1000_gopro_2 exists");
    CHECK(fabs(ds->enemies[e_dog].base.max_hp - 1700.0) < 1e-6, "gopro_2 max_hp == 1700");
    CHECK(ds->enemies[e_dog].apply_way_melee, "gopro_2 melee");
    CHECK((ds->enemies[e_dog].ability_tags & SH_ETAG_INFECTION) != 0u, "gopro_2 infection tag");

    int32_t e_fly = sh_data_find_enemy(ds, "enemy_1005_yokai");
    CHECK(e_fly >= 0 && ds->enemies[e_fly].motion == SH_MOTION_FLY, "yokai is FLY");

    int32_t e_big = sh_data_find_enemy(ds, "enemy_1521_dslily");
    CHECK(e_big >= 0 && ds->enemies[e_big].hit_area.active, "dslily hitArea active");

    int32_t c_insider = sh_data_find_chess(ds, "chess_char_1_01_a");
    CHECK(c_insider >= 0, "chess_char_1_01_a exists");
    const ShChessDef *ins = &ds->chess[c_insider];
    CHECK(ins->tier == 1 && !ins->is_golden && ins->visible, "insider tier/golden/visible");
    CHECK(!ins->position_ground, "insider is RANGED");
    CHECK(ins->profile.priority == SH_PRIO_FLY && ins->profile.ranged && ins->profile.can_hit_fly, "insider profile");
    CHECK(ins->skill.enabled && fabs(ins->skill.sp_cost - 24.0) < 1e-6, "insider skill sp_cost == 24");
    CHECK(ins->rel_range_count > 0 && ins->bond_count == 2 && ins->garrison_count == 1, "insider range/bonds/garrisons");
    CHECK(ins->pool_copies > 0, "insider pool_copies > 0");
    CHECK(fabs(sh_data_bb_get(ins->bb, ins->bb_count, "atk", 0.0) - 0.8) < 1e-6, "insider bb atk == 0.8");

    int32_t b_yan = sh_data_find_bond(ds, "yanShip");
    CHECK(b_yan >= 0 && ds->bonds[b_yan].is_core && ds->bonds[b_yan].threshold_count == 3, "yanShip bond");
    CHECK(ds->bonds[b_yan].thresholds[0] == 3 && ds->bonds[b_yan].thresholds[2] == 9, "yanShip thresholds");

    int32_t b_amiya = sh_data_find_band(ds, "band_amiya");
    CHECK(b_amiya >= 0 && ds->bands[b_amiya].total_hp == 25, "band_amiya total_hp == 25");
    CHECK(strcmp(ds->bands[b_amiya].buff_key, "act1autochess_band2_buff") == 0, "band_amiya buff_key");

    /* 4. Prewarmed stage grids verification across all 13 stages */
    int32_t prewarmed_total_fields = 0;
    for (int32_t i = 0; i < ds->stage_count; i++) {
        ShStageDef *st = &ds->stages[i];
        CHECK(st->grid.cache_count > 0, "stage grid has prewarmed flow fields");
        prewarmed_total_fields += st->grid.cache_count;

        /* Find a START and END pair that are mutually reachable and verify waypoints */
        int32_t starts_r[16], starts_c[16], ns = 0;
        int32_t ends_r[16], ends_c[16], ne = 0;
        for (int32_t r = 0; r < SH_ROWS; r++) {
            for (int32_t c = 0; c < SH_COLS; c++) {
                uint8_t sp = st->grid.tiles[r * SH_COLS + c].special;
                if (sp == SH_SPECIAL_START && ns < 16) { starts_r[ns] = r; starts_c[ns] = c; ns++; }
                if (sp == SH_SPECIAL_END && ne < 16) { ends_r[ne] = r; ends_c[ne] = c; ne++; }
            }
        }
        CHECK(ns > 0 && ne > 0, "stage has START and END tiles");

        bool any_path = false;
        int32_t prewarm_before = st->grid.cache_count;
        for (int32_t si = 0; si < ns && !any_path; si++) {
            for (int32_t ei = 0; ei < ne && !any_path; ei++) {
                int32_t pts[64 * 2];
                int32_t npts = sh_grid_waypoints(&st->grid, starts_r[si], starts_c[si],
                                                 ends_r[ei], ends_c[ei], false, false,
                                                 pts, 64);
                if (npts >= 2) {
                    CHECK(pts[0] == starts_r[si] && pts[1] == starts_c[si], "waypoints start matches");
                    CHECK(pts[(npts - 1) * 2] == ends_r[ei] && pts[(npts - 1) * 2 + 1] == ends_c[ei], "waypoints end matches");
                    any_path = true;
                }
            }
        }
        CHECK(st->grid.cache_count == prewarm_before, "sh_grid_waypoints hit prewarmed cache without rebuilding");
        CHECK(any_path, "prewarmed sh_grid_waypoints succeeded on stage");
    }

    /* 5. Verify ALL 38 waves build valid ShWaveTemplates with all enemies resolved */
    int32_t total_wave_entries = 0;
    for (int32_t w = 0; w < ds->wave_count; w++) {
        for (int32_t s = 0; s < ds->waves[w].spawn_count; s++) {
            CHECK(ds->waves[w].spawns[s].enemy_idx >= 0, "every wave spawn enemy_idx resolved");
        }
        ShWaveTemplate *wt = sh_data_build_wave_template(ds, w, 0, 1.0, 1.0);
        CHECK(wt != NULL, "build_wave_template non-NULL");
        total_wave_entries += wt->count;
        sh_wave_template_destroy(wt);
    }
    CHECK(total_wave_entries > 0, "waves expanded to spawn entries");

    /* 6. Run a real official wave battle to completion in pure C23 */
    int32_t st_idx = sh_data_find_stage(ds, "act1autochess_m01");
    int32_t wv_idx = sh_data_find_wave(ds, "act1autochess_01");
    CHECK(st_idx >= 0 && wv_idx >= 0, "act1autochess_m01 and act1autochess_01 found");

    ShWaveTemplate *wt = sh_data_build_wave_template(ds, wv_idx, 0, 1.0, 1.0);
    CHECK(wt != NULL && wt->count > 0, "official wave template created");

    ShBattleConfig bcfg;
    sh_battle_config_default(&bcfg);
    bcfg.seed = 20261129u;
    bcfg.kind = ds->waves[wv_idx].kind;
    bcfg.rect = (ShRect){ 7, 13, 0, 10 };
    bcfg.time_limit = ds->waves[wv_idx].max_play_time > 0.0 ? ds->waves[wv_idx].max_play_time + 60.0 : 120.0;
    bcfg.dp_init = ds->waves[wv_idx].dp_init;
    bcfg.dp_per_sec = ds->waves[wv_idx].dp_per_sec;
    bcfg.dp_max = ds->waves[wv_idx].dp_max;

    ShBattle *b = sh_battle_create(&bcfg);
    CHECK(b != NULL, "sh_battle_create succeeded");
    sh_battle_attach_shared_grid(b, &ds->stages[st_idx].grid);
    sh_battle_attach_shared_wave(b, wt);

    int32_t p0 = sh_battle_add_player(b, 1, 0, false, true);
    CHECK(p0 == 0, "player 0 added");

    /* Place 4 real official chess operators (2 melee blockers + 2 ranged DPS) */
    int32_t melee_placed = 0, ranged_placed = 0;
    const int32_t melee_pos[2][2] = { { 9, 4 }, { 9, 8 } };
    const int32_t ranged_pos[2][2] = { { 10, 5 }, { 10, 7 } };
    for (int32_t ci = 0; ci < ds->chess_count && (melee_placed < 2 || ranged_placed < 2); ci++) {
        const ShChessDef *ch = &ds->chess[ci];
        if (ch->is_diy || !ch->visible || ch->base.atk < 300.0) continue;
        if (ch->position_ground && ch->base.block_cnt >= 2.0 && !ch->profile.no_attack && melee_placed < 2) {
            int32_t slot = sh_data_add_chess_ally(ds, b, p0, ci,
                                                  melee_pos[melee_placed][0],
                                                  melee_pos[melee_placed][1],
                                                  SH_DIR_RIGHT);
            CHECK(slot >= 0, "melee chess ally added");
            melee_placed++;
        } else if (!ch->position_ground && !ch->profile.is_heal && !ch->profile.no_attack &&
                   ch->profile.can_hit_fly && ranged_placed < 2) {
            int32_t slot = sh_data_add_chess_ally(ds, b, p0, ci,
                                                  ranged_pos[ranged_placed][0],
                                                  ranged_pos[ranged_placed][1],
                                                  SH_DIR_RIGHT);
            CHECK(slot >= 0, "ranged chess ally added");
            ranged_placed++;
        }
    }
    CHECK(melee_placed == 2 && ranged_placed == 2, "placed 2 melee + 2 ranged official chess units");

    sh_battle_start(b);
    ShBattleResult res = sh_battle_run_to_end(b, bcfg.time_limit);

    CHECK(res.reason == SH_END_CLEARED, "official wave battle cleared");
    CHECK(res.killed > 0 && res.total > 0, "official wave battle killed enemies");
    CHECK(res.total_ally_dmg > 0.0, "official wave battle dealt ally damage");

    printf("PASS test_data:\n");
    printf("  Counts: stages=%d waves=%d enemies=%d chess=%d bonds=%d items=%d bands=%d bosses=%d tokens=%d garrisons=%d\n",
           ds->stage_count, ds->wave_count, ds->enemy_count, ds->chess_count,
           ds->bond_count, ds->item_count, ds->band_count, ds->boss_count,
           ds->token_count, ds->garrison_count);
    printf("  Prewarmed flow fields: %d across %d stages\n", prewarmed_total_fields, ds->stage_count);
    printf("  sizeof(ShDataStore): %.2f MB | Load time: %.2f ms | Process RSS: %.2f MB\n",
           (double)sizeof(ShDataStore) / (1024.0 * 1024.0), load_ms, rss_mb);
    printf("  Official wave act1autochess_01 battle: reason=%u ticks=%d time=%.2fs killed=%d/%d leaked=%d dmg=%.1f hash=0x%08x\n",
           (unsigned)res.reason, res.tick_count, res.time, res.killed, res.total,
           res.leaked_count, res.total_ally_dmg, res.state_hash);

    sh_battle_destroy(b);
    sh_wave_template_destroy(wt);
    sh_data_destroy(ds);
    return 0;
}
