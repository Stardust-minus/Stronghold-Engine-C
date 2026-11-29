/* test/bench/bench_bot.c — Bot Formation Contact Repair & Parallel Rehearsal Benchmark
 * Measures:
 *   1. 1,000 bots x sh_bot_refine_formation (8 units x 40 legal tiles x 4 dirs x 2 passes) [1T & 4T]
 *   2. 1,000 bots x 8-candidate full battle rehearsal (1T & 4T via ShBattlePool,
 *      with 64-tick pruning + zero-malloc sh_battle_reset), reporting wall time,
 *      rehearsals/sec, bots/sec, pruned count, 1T/4T bit-exactness, and RSS/HWM. */

#define _POSIX_C_SOURCE 200809L
#include "stronghold/sh_bot.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec * 1e-6;
}

static double read_proc_kb(const char *key) {
    FILE *f = fopen("/proc/self/status", "r");
    if (!f) return 0.0;
    char line[256];
    size_t klen = strlen(key);
    double val = 0.0;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, key, klen) == 0 && line[klen] == ':') {
            val = strtod(line + klen + 1, NULL);
            break;
        }
    }
    fclose(f);
    return val;
}

static const char *BENCH_ROWS[SH_ROWS] = {
    "XXXXXXXXXXXXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX",
    "XXErrrrrrrSXXXXXXXXXX","XXrrrrrrrrSXXXXXXXXXX","XXrrrrrrrrSXXXXXXXXXX",
    "XXrrrrrrrrSXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX","XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
};

/* =========================================================================
 * Benchmark 1: 1,000 Bots x sh_bot_refine_formation (8 units x 40 tiles x 4 dirs x 2 passes)
 * ========================================================================= */

typedef struct BenchRefineCandCtx {
    ShBotUnitCand melee_cands[160];   /* 40 legal tiles x 4 dirs */
    ShBotUnitCand ranged_cands[160];  /* 40 legal tiles x 4 dirs */
    int32_t count;
} BenchRefineCandCtx;

static int32_t bench_refine_cand_fn(void *vctx, int32_t unit_idx, const ShBotUnit *unit,
                                    ShBotUnitCand *out_cands, int32_t max_cands) {
    const BenchRefineCandCtx *ctx = (const BenchRefineCandCtx *)vctx;
    int32_t n = ctx->count < max_cands ? ctx->count : max_cands;
    const ShBotUnitCand *src = unit->blocks ? ctx->melee_cands : ctx->ranged_cands;
    memcpy(out_cands, src, (size_t)n * sizeof(ShBotUnitCand));
    return n;
}

typedef struct RefineParCtx {
    const ShBotModel *model;
    const ShBotUnit *base_units;      /* N_BOTS * 8 */
    ShBotUnit *out_units;             /* N_BOTS * 8 */
    const BenchRefineCandCtx *cctx;
    int32_t *out_moves;
} RefineParCtx;

static void refine_range_fn(void *vctx, int32_t start, int32_t end, int32_t worker_idx) {
    RefineParCtx *ctx = (RefineParCtx *)vctx;
    for (int32_t b = start; b < end; b++) {
        ctx->out_moves[b] = sh_bot_refine_formation(
            ctx->model,
            &ctx->base_units[b * 8], 8,
            bench_refine_cand_fn, (void *)ctx->cctx,
            2,
            &ctx->out_units[b * 8]);
    }
}

static void bench_refine(int n_bots) {
    /* 3 routes: 2 ground lanes + 1 air lane */
    ShBotModel model;
    memset(&model, 0, sizeof(model));
    model.route_count = 3;
    int16_t r0[9], r1[9], r2[9];
    for (int i = 0; i < 9; i++) {
        r0[i] = (int16_t)sh_tile_key(9,  10 - i);
        r1[i] = (int16_t)sh_tile_key(10, 10 - i);
        r2[i] = (int16_t)sh_tile_key(11, 10 - i);
    }
    sh_bot_route_init(&model.routes[0], false, 12.0, r0, 9);
    sh_bot_route_init(&model.routes[1], false, 10.0, r1, 9);
    sh_bot_route_init(&model.routes[2], true,   6.0, r2, 9);

    /* Build 40 legal tiles (4 rows x 10 cols: rows 9..12, cols 1..10) x 4 dirs = 160 cands */
    int32_t gr[] = { 0,0, 0,1 };
    int32_t sr[] = { 0,0, 0,1, 0,2, 0,3, 1,1, 1,2, -1,1, -1,2 };

    BenchRefineCandCtx cctx;
    memset(&cctx, 0, sizeof(cctx));
    int32_t ci = 0;
    for (int r = 9; r <= 12; r++) {
        for (int c = 1; c <= 10; c++) {
            int16_t k = (int16_t)sh_tile_key(r, c);
            for (int d = 0; d < 4; d++) {
                cctx.melee_cands[ci].key = k;
                cctx.melee_cands[ci].dir = (uint8_t)d;
                sh_bot_build_cover(gr, 2, r, c, (ShDir)d, 0, cctx.melee_cands[ci].cover);

                cctx.ranged_cands[ci].key = k;
                cctx.ranged_cands[ci].dir = (uint8_t)d;
                sh_bot_build_cover(sr, 8, r, c, (ShDir)d, 0, cctx.ranged_cands[ci].cover);
                ci++;
            }
        }
    }
    cctx.count = ci; /* 160 */

    ShBotUnit *base = (ShBotUnit *)calloc((size_t)n_bots * 8, sizeof(ShBotUnit));
    ShBotUnit *out1 = (ShBotUnit *)calloc((size_t)n_bots * 8, sizeof(ShBotUnit));
    ShBotUnit *out4 = (ShBotUnit *)calloc((size_t)n_bots * 8, sizeof(ShBotUnit));
    int32_t *mv1 = (int32_t *)calloc((size_t)n_bots, sizeof(int32_t));
    int32_t *mv4 = (int32_t *)calloc((size_t)n_bots, sizeof(int32_t));

    /* 8 units per bot: 3 melee blockers + 4 ranged DPS (initially suboptimal dirs) + 1 medic */
    for (int b = 0; b < n_bots; b++) {
        ShBotUnit *u = &base[b * 8];
        int shift = b % 3;
        for (int i = 0; i < 8; i++) {
            u[i].uid = i;
            u[i].kind = SH_KIND_OP;
            if (i < 3) {
                int r = 9 + (i % 2);
                int c = 5 + shift - (i == 2 ? 1 : 0);
                u[i].key = (int16_t)sh_tile_key(r, c);
                u[i].dir = (uint8_t)((b + i) & 3);
                u[i].attacks = true; u[i].blocks = true; u[i].ground = true;
                u[i].dps = 320.0 + i * 20.0;
                sh_bot_build_cover(gr, 2, r, c, (ShDir)u[i].dir, 0, u[i].cover);
            } else if (i < 7) {
                int r = 11 + ((i - 3) % 2);
                int c = 2 + (i - 3) + (b % 2);
                u[i].key = (int16_t)sh_tile_key(r, c);
                u[i].dir = SH_DIR_LEFT; /* suboptimal initial facing -> forces contact repair + pass 2 */
                u[i].attacks = true; u[i].ground = true; u[i].air = true;
                u[i].dps = 420.0 + (i - 3) * 35.0;
                sh_bot_build_cover(sr, 8, r, c, SH_DIR_LEFT, 0, u[i].cover);
            } else {
                int r = 9;
                int c = 3;
                u[i].key = (int16_t)sh_tile_key(r, c);
                u[i].dir = SH_DIR_RIGHT;
                u[i].is_heal = true; u[i].attacks = false;
                sh_bot_build_cover(sr, 8, r, c, SH_DIR_RIGHT, 0, u[i].cover);
            }
        }
    }

    printf("--- Benchmark 1: %d Bots x sh_bot_refine_formation (8 units x 40 tiles x 4 dirs x 2 passes) ---\n", n_bots);

    /* 1-Thread */
    double t0 = now_ms();
    int64_t total_moves_1t = 0;
    for (int b = 0; b < n_bots; b++) {
        mv1[b] = sh_bot_refine_formation(&model, &base[b * 8], 8, bench_refine_cand_fn, &cctx, 2, &out1[b * 8]);
        total_moves_1t += mv1[b];
    }
    double dt1 = now_ms() - t0;
    double evals_est = (double)n_bots * 7.0 * 160.0 * 2.0; /* 7 non-heal units x 160 cands x up to 2 passes */
    printf("  [1T] wall=%6.2f ms | %8.0f bots/s | %5.2fM rel-evals/s (upper) | moves=%ld\n",
           dt1, n_bots / (dt1 * 1e-3), (evals_est / (dt1 * 1e3)), (long)total_moves_1t);

    /* 4-Thread via ShBattlePool */
    ShBattlePool *pool = sh_pool_create(4);
    RefineParCtx rctx = { &model, base, out4, &cctx, mv4 };
    double t1 = now_ms();
    sh_pool_parallel_for(pool, n_bots, 8, refine_range_fn, &rctx);
    double dt4 = now_ms() - t1;

    int mismatches = 0;
    int64_t total_moves_4t = 0;
    for (int b = 0; b < n_bots; b++) {
        total_moves_4t += mv4[b];
        if (mv1[b] != mv4[b] || memcmp(&out1[b * 8], &out4[b * 8], 8 * sizeof(ShBotUnit)) != 0) {
            mismatches++;
        }
    }
    printf("  [4T] wall=%6.2f ms | %8.0f bots/s | speedup=%.2fx | moves=%ld | exactMismatches=%d\n\n",
           dt4, n_bots / (dt4 * 1e-3), dt1 / dt4, (long)total_moves_4t, mismatches);

    sh_pool_destroy(pool);
    free(base); free(out1); free(out4); free(mv1); free(mv4);
}

/* =========================================================================
 * Benchmark 2: 1,000 Bots x 8-Candidate Full Battle Rehearsal (1T & 4T)
 * ========================================================================= */

static ShWaveTemplate *make_bench_wave(int n_enemies) {
    ShAttackProfile ep = { .dmg_type = SH_DMG_PHYS, .max_targets = 1, .multi_hit = 1, .dmg_mul = 1.0, .splash_mul = 1.0, .elem_id = -1 };
    ShSpawnEntry *entries = (ShSpawnEntry *)calloc((size_t)n_enemies, sizeof(ShSpawnEntry));
    for (int i = 0; i < n_enemies; i++) {
        ShSpawnEntry *se = &entries[i];
        se->time = 0.2 + i * 0.55;
        se->player_idx = 0;
        se->x = 10.0;
        se->y = 9.0 + (i % 3);
        se->motion = SH_MOTION_GROUND;
        se->precounted = true;
        se->block_weight = 1;
        se->lpr = 1;
        se->base = (ShUnitBase){ .max_hp = 2200, .atk = 150, .def = 85, .res = 0, .aspd = 100, .bat = 1.5, .move_speed = 0.95, .mass_level = 1 };
        se->profile = ep;
        se->route.allow_diagonal = true;
        se->route.leg_count = 1;
        se->route.legs[0] = (ShRouteLeg){ .type = SH_LEG_MOVE, .r = 9, .c = 2 };
    }
    ShWaveTemplate *wt = sh_wave_template_create(entries, n_enemies);
    free(entries);
    return wt;
}

static ShBattle *make_worker_battle(const ShGrid *grid, const ShWaveTemplate *wave) {
    ShBattleConfig cfg;
    sh_battle_config_default(&cfg);
    cfg.seed = 1u;
    cfg.time_limit = 90.0;
    ShBattle *b = sh_battle_create(&cfg);
    sh_battle_reserve(b, 64, 8, 24, 0);
    sh_battle_attach_shared_grid(b, grid);
    sh_battle_attach_shared_wave(b, wave);
    int32_t p0 = sh_battle_add_player(b, 0, 0, false, true);

    ShUnitBase gb = { .max_hp = 5000, .atk = 480, .def = 320, .res = 10, .aspd = 100, .bat = 0.9, .block_cnt = 3, .cost = 12, .respawn_time = 15 };
    ShAttackProfile gp = { .dmg_type = SH_DMG_PHYS, .max_targets = 1, .multi_hit = 1, .dmg_mul = 1.0, .splash_mul = 1.0, .elem_id = -1 };
    int32_t gr[] = { 0,0, 0,1 };

    ShUnitBase sb = { .max_hp = 1800, .atk = 440, .def = 100, .res = 0, .aspd = 100, .bat = 0.85, .block_cnt = 1, .cost = 11, .respawn_time = 15 };
    ShAttackProfile sp = { .dmg_type = SH_DMG_PHYS, .ranged = true, .can_hit_fly = true, .priority = SH_PRIO_FLY, .max_targets = 1, .multi_hit = 1, .dmg_mul = 1.0, .splash_mul = 1.0, .projectile_speed = 14.0, .elem_id = -1 };
    int32_t sr[] = { 0,0, 0,1, 0,2, 0,3, 1,1, 1,2, -1,1, -1,2 };

    for (int a = 0; a < 2; a++) {
        sh_battle_add_ally(b, p0, SH_KIND_OP, 9 + a, 5, SH_DIR_RIGHT, true, &gb, &gp, NULL, gr, 2);
        sh_battle_add_ally(b, p0, SH_KIND_OP, 10 + a, 4, SH_DIR_RIGHT, true, &sb, &sp, NULL, sr, 8);
    }
    return b;
}

static void run_rehearsal_mode(const char *label, int n_bots, bool zero_complete,
                               const ShGrid *grid, const ShWaveTemplate *wave,
                               const ShRehearsalCandidate *cands, int n_cands) {
    ShBotRehearsalJob *jobs = (ShBotRehearsalJob *)calloc((size_t)n_bots, sizeof(ShBotRehearsalJob));
    ShRehearsalResult *res1 = (ShRehearsalResult *)calloc((size_t)n_bots, sizeof(ShRehearsalResult));
    ShRehearsalResult *res4 = (ShRehearsalResult *)calloc((size_t)n_bots, sizeof(ShRehearsalResult));

    for (int j = 0; j < n_bots; j++) {
        sh_rehearsal_config_default(&jobs[j].cfg);
        jobs[j].cfg.seed = 1000u + (uint32_t)j;
        jobs[j].cfg.enable_prune = true;
        jobs[j].cfg.adaptive = true;
        jobs[j].cfg.zero_complete = zero_complete;
        jobs[j].cands = cands;
        jobs[j].cand_count = n_cands;
    }

    ShBattle *wbs[4];
    for (int t = 0; t < 4; t++) wbs[t] = make_worker_battle(grid, wave);

    /* 1-Thread */
    double t0 = now_ms();
    sh_rehearsal_run_bots_pool(NULL, jobs, n_bots, wbs, 1, res1);
    double dt1 = now_ms() - t0;

    int64_t eval1 = 0, pruned1 = 0, ticks1 = 0;
    for (int j = 0; j < n_bots; j++) {
        eval1 += res1[j].evaluated;
        pruned1 += res1[j].pruned_count;
        ticks1 += res1[j].total_ticks;
    }

    /* 4-Thread via ShBattlePool */
    ShBattlePool *pool = sh_pool_create(4);
    double t1 = now_ms();
    sh_rehearsal_run_bots_pool(pool, jobs, n_bots, wbs, 4, res4);
    double dt4 = now_ms() - t1;

    int mismatches = 0;
    for (int j = 0; j < n_bots; j++) {
        if (res1[j].winner_index != res4[j].winner_index ||
            res1[j].best.leaks != res4[j].best.leaks ||
            res1[j].best.killed != res4[j].best.killed ||
            res1[j].evaluated != res4[j].evaluated ||
            res1[j].pruned_count != res4[j].pruned_count ||
            res1[j].total_ticks != res4[j].total_ticks ||
            res1[j].stop_reason != res4[j].stop_reason) {
            mismatches++;
        }
    }

    double rss_mb = read_proc_kb("VmRSS") / 1024.0;
    double hwm_mb = read_proc_kb("VmHWM") / 1024.0;

    printf("--- Benchmark 2 (%s): %d Bots x %d Candidates (24-enemy wave, 64-tick prune, zero-malloc reset) ---\n",
           label, n_bots, n_cands);
    printf("  [1T] wall=%7.2f ms | %6.0f bots/s | %7.0f rehearsals/s | evals=%ld (pruned=%ld) | %.2fM ticks/s\n",
           dt1, n_bots / (dt1 * 1e-3), eval1 / (dt1 * 1e-3), (long)eval1, (long)pruned1, ticks1 / (dt1 * 1e3));
    printf("  [4T] wall=%7.2f ms | %6.0f bots/s | %7.0f rehearsals/s | speedup=%.2fx | exactMismatches=%d | VmRSS=%.1f MB | VmHWM=%.1f MB\n\n",
           dt4, n_bots / (dt4 * 1e-3), eval1 / (dt4 * 1e-3), dt1 / dt4, mismatches, rss_mb, hwm_mb);

    sh_pool_destroy(pool);
    for (int t = 0; t < 4; t++) sh_battle_destroy(wbs[t]);
    free(jobs); free(res1); free(res4);
}

int main(void) {
    const int N_BOTS = 1000;
    const int N_CANDS = 8;

    printf("=== Stronghold-Engine-C Bot Formation Repair & Parallel Rehearsal Benchmark ===\n");
    printf("Structs: ShBotUnit=%zu B | ShBotRelations=%zu B | ShRehearsalResult=%zu B | ShBattle=%zu B\n\n",
           sizeof(ShBotUnit), sizeof(ShBotRelations), sizeof(ShRehearsalResult), sizeof(ShBattle));

    bench_refine(N_BOTS);

    ShGrid shared_grid;
    sh_grid_init(&shared_grid, (ShRect){ 9, 12, 0, 10 });
    sh_grid_load_default_rows(&shared_grid, BENCH_ROWS, SH_ROWS);
    sh_grid_prewarm(&shared_grid);
    ShWaveTemplate *wave = make_bench_wave(24);

    /* 8 diverse candidate formations (mix of suboptimal, medium, and optimal placements) */
    ShBotPlacement pl[8][4] = {
        /* 0: mid-front, decent (few leaks) */
        { {0, 9, 6, SH_DIR_RIGHT}, {1, 10, 6, SH_DIR_RIGHT}, {2, 10, 5, SH_DIR_RIGHT}, {3, 11, 5, SH_DIR_RIGHT} },
        /* 1: mis-oriented sniper (leaks more -> pruned early!) */
        { {0, 9, 7, SH_DIR_RIGHT}, {1, 12, 5, SH_DIR_LEFT},  {2, 11, 3, SH_DIR_LEFT},  {3, 12, 4, SH_DIR_LEFT}  },
        /* 2: off-lane weak (pruned early!) */
        { {0, 12, 3, SH_DIR_LEFT}, {1, 12, 4, SH_DIR_LEFT},  {2, 12, 5, SH_DIR_LEFT},  {3, 12, 6, SH_DIR_LEFT}  },
        /* 3: strong compact choke */
        { {0, 9, 5, SH_DIR_RIGHT}, {1, 10, 5, SH_DIR_RIGHT}, {2, 10, 4, SH_DIR_RIGHT}, {3, 11, 4, SH_DIR_RIGHT} },
        /* 4: forward aggressive */
        { {0, 9, 7, SH_DIR_RIGHT}, {1, 10, 7, SH_DIR_RIGHT}, {2, 10, 6, SH_DIR_RIGHT}, {3, 11, 6, SH_DIR_RIGHT} },
        /* 5: backline choke (strong) */
        { {0, 9, 4, SH_DIR_RIGHT}, {1, 10, 4, SH_DIR_RIGHT}, {2, 10, 3, SH_DIR_RIGHT}, {3, 11, 3, SH_DIR_RIGHT} },
        /* 6: split coverage */
        { {0, 9, 5, SH_DIR_RIGHT}, {1, 11, 5, SH_DIR_RIGHT}, {2, 9, 4, SH_DIR_RIGHT},  {3, 11, 4, SH_DIR_RIGHT} },
        /* 7: deep choke */
        { {0, 9, 3, SH_DIR_RIGHT}, {1, 10, 3, SH_DIR_RIGHT}, {2, 9, 2, SH_DIR_RIGHT},  {3, 10, 2, SH_DIR_RIGHT} },
    };
    ShRehearsalCandidate cands[8];
    memset(cands, 0, sizeof(cands));
    for (int i = 0; i < N_CANDS; i++) {
        cands[i].placements = pl[i];
        cands[i].placement_count = 4;
    }

    run_rehearsal_mode("Full 8-Cand + 64t Prune", N_BOTS, false, &shared_grid, wave, cands, N_CANDS);
    run_rehearsal_mode("Adaptive zero_complete + 64t Prune", N_BOTS, true, &shared_grid, wave, cands, N_CANDS);

    sh_wave_template_destroy(wave);
    sh_grid_free(&shared_grid);
    return 0;
}
