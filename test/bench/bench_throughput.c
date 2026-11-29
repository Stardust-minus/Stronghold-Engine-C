/* test/bench/bench_throughput.c — Single-core AVX-512 & 3,000-Concurrent-Battle Production Throughput Benchmark
 * Measures:
 *   1. Exact ShBattle struct footprint & memory for 3,000 live battles with shared prewarmed ShGrid
 *   2. Single-core throughput on 24-enemy (4-ally) and 60-enemy (8-ally) battles
 *   3. Real online 30 Hz server workload: stepping 3,000 concurrent live battles 1 tick per frame
 *   4. Massive Bot/RL rollout throughput: running 3,000 full battles to completion across 1..N threads
 *   5. Multi-thread bit-exactness verification against single-thread hashes */

#define _POSIX_C_SOURCE 200809L
#include "stronghold/sh_sim.h"
#include "stronghold/sh_pool.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec * 1e-6;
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

static ShWaveTemplate *make_wave_template(int n_enemies) {
    ShAttackProfile gp = { .dmg_type = SH_DMG_PHYS, .max_targets = 1, .multi_hit = 1, .dmg_mul = 1.0, .splash_mul = 1.0, .elem_id = -1 };
    ShSpawnEntry *entries = (ShSpawnEntry *)calloc((size_t)n_enemies, sizeof(ShSpawnEntry));
    double gap = (n_enemies >= 60) ? 0.35 : 0.6;
    double t0 = (n_enemies >= 60) ? 0.1 : 0.2;
    int lanes = (n_enemies >= 60) ? 4 : 3;
    for (int i = 0; i < n_enemies; i++) {
        ShSpawnEntry *se = &entries[i];
        se->time = t0 + i * gap;
        se->player_idx = 0;
        se->x = 10.0;
        se->y = 9.0 + (i % lanes);
        se->motion = SH_MOTION_GROUND;
        se->precounted = true;
        se->block_weight = 1;
        se->lpr = 1;
        se->base = (ShUnitBase){ .max_hp = 2400, .atk = 160, .def = 90, .res = 0, .aspd = 100, .bat = 1.5, .move_speed = 0.9, .mass_level = 1 };
        se->profile = gp;
        se->route.allow_diagonal = true;
        se->route.leg_count = 1;
        se->route.legs[0] = (ShRouteLeg){ .type = SH_LEG_MOVE, .r = 9, .c = 2 };
    }
    ShWaveTemplate *wt = sh_wave_template_create(entries, n_enemies);
    free(entries);
    return wt;
}

static ShBattle *make_battle(uint32_t seed, const ShGrid *shared_grid, const ShWaveTemplate *shared_wave, int n_enemies, int allies_per_col) {
    ShBattleConfig cfg;
    sh_battle_config_default(&cfg);
    cfg.seed = seed;
    cfg.time_limit = (n_enemies >= 60) ? 120.0 : 90.0;
    ShBattle *b = sh_battle_create(&cfg);
    int n_allies = allies_per_col * 2;
    int est_routes = (n_enemies >= 60) ? 24 : 16;
    sh_battle_reserve(b, n_allies + n_enemies, n_allies, est_routes, shared_wave ? 0 : n_enemies);
    if (shared_grid) {
        sh_battle_attach_shared_grid(b, shared_grid);
    } else {
        sh_grid_load_default_rows(sh_battle_grid_mut(b), BENCH_ROWS, SH_ROWS);
    }
    int32_t p0 = sh_battle_add_player(b, 0, 0, false, false);
    ShUnitBase gb = { .max_hp = 3500, .atk = 380, .def = 280, .res = 10, .aspd = 100, .bat = 1.0, .block_cnt = 3, .cost = 12, .respawn_time = 15 };
    ShAttackProfile gp = { .dmg_type = SH_DMG_PHYS, .max_targets = 1, .multi_hit = 1, .dmg_mul = 1.0, .splash_mul = 1.0, .elem_id = -1 };
    int32_t gr[] = { 0, 0, 0, 1 };
    ShUnitBase sb = { .max_hp = 1400, .atk = 340, .def = 100, .res = 0, .aspd = 100, .bat = 1.0, .block_cnt = 1, .cost = 11, .respawn_time = 15 };
    ShAttackProfile sp = { .dmg_type = SH_DMG_PHYS, .ranged = true, .can_hit_fly = true, .priority = SH_PRIO_FLY, .max_targets = 1, .multi_hit = 1, .dmg_mul = 1.0, .splash_mul = 1.0, .projectile_speed = 14.0, .elem_id = -1 };
    int32_t sr[] = { 0,0, 0,1, 0,2, 0,3, 1,1, 1,2, -1,1, -1,2 };
    for (int a = 0; a < allies_per_col; a++) {
        sh_battle_add_ally(b, p0, SH_KIND_OP, 9 + a, 5, SH_DIR_RIGHT, true, &gb, &gp, NULL, gr, 2);
        sh_battle_add_ally(b, p0, SH_KIND_OP, (allies_per_col == 2 ? 10 : 9) + a, 4, SH_DIR_RIGHT, true, &sb, &sp, NULL, sr, 8);
    }
    if (shared_wave) {
        sh_battle_attach_shared_wave(b, shared_wave);
    } else {
        double gap = (n_enemies >= 60) ? 0.35 : 0.6;
        double t0 = (n_enemies >= 60) ? 0.1 : 0.2;
        int lanes = (n_enemies >= 60) ? 4 : 3;
        for (int i = 0; i < n_enemies; i++) {
            ShSpawnEntry se;
            memset(&se, 0, sizeof(se));
            se.time = t0 + i * gap;
            se.player_idx = p0;
            se.x = 10.0;
            se.y = 9.0 + (i % lanes);
            se.motion = SH_MOTION_GROUND;
            se.precounted = true;
            se.block_weight = 1;
            se.lpr = 1;
            se.base = (ShUnitBase){ .max_hp = 2400, .atk = 160, .def = 90, .res = 0, .aspd = 100, .bat = 1.5, .move_speed = 0.9, .mass_level = 1 };
            se.profile = gp;
            se.route.allow_diagonal = true;
            se.route.leg_count = 1;
            se.route.legs[0] = (ShRouteLeg){ .type = SH_LEG_MOVE, .r = 9, .c = 2 };
            sh_battle_add_spawn(b, &se);
        }
    }
    return b;
}

int main(int argc, char **argv) {
    int max_threads = 32;
    if (argc > 1) {
        int m = atoi(argv[1]);
        if (m >= 1 && m <= 128) max_threads = m;
    }
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    if (ncpu > 0 && max_threads > (int)ncpu) max_threads = (int)ncpu;

#if defined(__AVX512F__) && defined(__AVX512DQ__)
    const char *isa = "AVX-512 (8-wide FP64 exact)";
#elif defined(__AVX2__)
    const char *isa = "AVX2 (4-wide FP64 exact)";
#elif defined(__SSE4_1__)
    const char *isa = "SSE4.1 (2-wide FP64 exact)";
#else
    const char *isa = "Scalar FP64";
#endif

    printf("=== Stronghold-Engine-C Production Throughput Benchmark ===\n");
    printf("ISA: %s | CPUs online: %ld\n", isa, ncpu);
    printf("Structs: ShBattle=%zu B (%.2f KB) | ShUnit=%zu B | ShSpawnEntry=%zu B | ShRoute=%zu B | ShAllyRange=%zu B\n\n",
           sizeof(ShBattle), sizeof(ShBattle) / 1024.0, sizeof(ShUnit), sizeof(ShSpawnEntry), sizeof(ShRoute), sizeof(ShAllyRange));

    /* Prewarm shared stage grid & shared immutable wave templates (1x per stage across all 3,000 battles!) */
    ShGrid shared_grid;
    sh_grid_init(&shared_grid, (ShRect){ 9, 12, 0, 10 });
    sh_grid_load_default_rows(&shared_grid, BENCH_ROWS, SH_ROWS);
    sh_grid_prewarm(&shared_grid);

    ShWaveTemplate *wave24 = make_wave_template(24);
    ShWaveTemplate *wave60 = make_wave_template(60);

    /* 1. Single-core 32x 24-enemy (create + run) & 32x 24-enemy (zero-malloc reset + run) & 16x 60-enemy */
    uint32_t ref_hash_24 = 0, ref_hash_60 = 0;
    {
        double t0 = now_ms();
        int64_t ticks = 0;
        for (int rep = 0; rep < 32; rep++) {
            ShBattle *b = make_battle(1000u + (uint32_t)rep, &shared_grid, wave24, 24, 2);
            ShBattleResult r = sh_battle_run_to_end(b, 90.0);
            if (rep == 0) ref_hash_24 = r.state_hash;
            ticks += r.tick_count;
            sh_battle_destroy(b);
        }
        double dt = now_ms() - t0;
        printf("[1-Core] 32x 24-enemy (4-ally, fresh):  %6.2f ms | %ld ticks | %.2fM ticks/s | %.1f ns/tick | hash0=%u\n",
               dt, (long)ticks, (ticks / (dt * 1e3)), (dt * 1e6) / ticks, ref_hash_24);
    }
    {
        ShBattle *b = make_battle(1000u, &shared_grid, wave24, 24, 2);
        double t0 = now_ms();
        int64_t ticks = 0;
        for (int rep = 0; rep < 32; rep++) {
            sh_battle_reset(b, 1000u + (uint32_t)rep);
            ShBattleResult r = sh_battle_run_to_end(b, 90.0);
            if (rep == 0 && r.state_hash != ref_hash_24) {
                fprintf(stderr, "ERROR: sh_battle_reset hash mismatch!\n");
                return 1;
            }
            ticks += r.tick_count;
        }
        double dt = now_ms() - t0;
        printf("[1-Core] 32x 24-enemy (4-ally, reset):  %6.2f ms | %ld ticks | %.2fM ticks/s | %.1f ns/tick | zero-malloc\n",
               dt, (long)ticks, (ticks / (dt * 1e3)), (dt * 1e6) / ticks);
        sh_battle_destroy(b);
    }
    {
        double t0 = now_ms();
        int64_t ticks = 0;
        for (int rep = 0; rep < 16; rep++) {
            ShBattle *b = make_battle(2000u + (uint32_t)rep, &shared_grid, wave60, 60, 4);
            ShBattleResult r = sh_battle_run_to_end(b, 120.0);
            if (rep == 0) ref_hash_60 = r.state_hash;
            ticks += r.tick_count;
            sh_battle_destroy(b);
        }
        double dt = now_ms() - t0;
        printf("[1-Core] 16x 60-enemy (8-ally, fresh):  %6.2f ms | %ld ticks | %.2fM ticks/s | %.1f ns/tick | hash0=%u\n\n",
               dt, (long)ticks, (ticks / (dt * 1e3)), (dt * 1e6) / ticks, ref_hash_60);
    }

    /* 2. Real Online 3,000 Concurrent Live Matches (1-tick-per-frame at 30 Hz = 33.33 ms budget!) */
    const int N_LIVE = 3000;
    const int N_FRAMES = 180; /* 6 seconds of live 30 Hz combat = 540,000 ticks across 3,000 concurrent matches */
    printf("--- Online Workload: %d Concurrent Live Matches (30 Hz frame stepping, budget = 33.33 ms/frame) ---\n", N_LIVE);
    int thread_counts[] = { 1, 4, 8, 16, 32, 64 };
    int n_tc = (int)(sizeof(thread_counts) / sizeof(thread_counts[0]));

    for (int ti = 0; ti < n_tc; ti++) {
        int nt = thread_counts[ti];
        if (nt > max_threads) break;

        ShBattle **bs = (ShBattle **)malloc((size_t)N_LIVE * sizeof(ShBattle *));
        double c0 = now_ms();
        for (int i = 0; i < N_LIVE; i++) {
            bs[i] = make_battle(1000u + (uint32_t)(i % 32), &shared_grid, wave24, 24, 2);
        }
        double create_ms = now_ms() - c0;

        ShBattlePool *pool = sh_pool_create(nt);
        /* Warmup 300 ticks so all 3,000 matches are in active mid-combat with 10+ moving/fighting enemies! */
        sh_pool_step_batch(pool, bs, N_LIVE, 300);

        double rss_mb = read_proc_kb("VmRSS") / 1024.0;
        double hwm_mb = read_proc_kb("VmHWM") / 1024.0;

        double s0 = now_ms();
        for (int f = 0; f < N_FRAMES; f++) {
            sh_pool_step_batch(pool, bs, N_LIVE, 1);
        }
        double step_ms = now_ms() - s0;
        double ms_per_frame = step_ms / N_FRAMES;
        double ticks_per_sec = ((double)N_LIVE * N_FRAMES) / (step_ms / 1000.0);

        printf("  threads=%2d | create3000=%5.1f ms | 1-tick/3000-matches = %5.2f ms/frame (%4.1f%% of 33.3ms) | %.2fM ticks/s | VmRSS=%5.1f MB (%.1f KB/battle) | VmHWM=%5.1f MB\n",
               nt, create_ms, ms_per_frame, 100.0 * ms_per_frame / 33.333, ticks_per_sec / 1e6,
               rss_mb, (rss_mb * 1024.0) / N_LIVE, hwm_mb);

        sh_pool_destroy(pool);
        for (int i = 0; i < N_LIVE; i++) sh_battle_destroy(bs[i]);
        free(bs);
    }

    /* 3. Massive Full-Battle Throughput (3,000 full 24-enemy battles = 3.76M ticks, bit-exact hash verified!) */
    printf("\n--- Batch Rollout / Bot Throughput: %d Full 24-Enemy Battles (3.76M ticks total) ---\n", N_LIVE);
    for (int ti = 0; ti < n_tc; ti++) {
        int nt = thread_counts[ti];
        if (nt > max_threads) break;

        ShBattle **bs = (ShBattle **)malloc((size_t)N_LIVE * sizeof(ShBattle *));
        ShBattleResult *res = (ShBattleResult *)malloc((size_t)N_LIVE * sizeof(ShBattleResult));
        for (int i = 0; i < N_LIVE; i++) {
            bs[i] = make_battle(1000u + (uint32_t)(i % 32), &shared_grid, wave24, 24, 2);
        }

        ShBattlePool *pool = sh_pool_create(nt);
        double t0 = now_ms();
        sh_pool_run_batch(pool, bs, N_LIVE, 90.0, res);
        double dt = now_ms() - t0;

        int64_t total_ticks = 0;
        int mismatches = 0;
        for (int i = 0; i < N_LIVE; i++) {
            total_ticks += res[i].tick_count;
            if ((i % 32) == 0 && res[i].state_hash != ref_hash_24) mismatches++;
        }
        double rss_mb = read_proc_kb("VmRSS") / 1024.0;
        double hwm_mb = read_proc_kb("VmHWM") / 1024.0;
        printf("  threads=%2d | wall=%6.2f ms | %7.0f battles/s | %6.2fM ticks/s | hashMismatches=%d | VmRSS=%5.1f MB | VmHWM=%5.1f MB\n",
               nt, dt, N_LIVE / (dt / 1000.0), (total_ticks / (dt * 1e3)), mismatches, rss_mb, hwm_mb);

        sh_pool_destroy(pool);
        for (int i = 0; i < N_LIVE; i++) sh_battle_destroy(bs[i]);
        free(bs);
        free(res);
    }

    sh_wave_template_destroy(wave24);
    sh_wave_template_destroy(wave60);
    sh_grid_free(&shared_grid);
    return 0;
}
