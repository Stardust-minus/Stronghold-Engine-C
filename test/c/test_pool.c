/* test/c/test_pool.c — Standalone unit tests & micro-benchmarks for NUMA-aware ShBattlePool
 * and register-blocked AVX2+FMA RL inference kernels. */

#define _POSIX_C_SOURCE 200809L
#include "stronghold/sh_pool.h"
#include "stronghold/sh_rl.h"
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int g_passed = 0;
static int g_failed = 0;

#define CHECK(cond, msg, ...) do {                                              \
    if (cond) {                                                                 \
        g_passed++;                                                             \
    } else {                                                                    \
        g_failed++;                                                             \
        fprintf(stderr, "[FAIL] %s:%d: " msg "\n", __FILE__, __LINE__, ##__VA_ARGS__); \
    }                                                                           \
} while (0)

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

/* =========================================================================
 * Lightweight stubs for sh_battle_advance / sh_battle_run_to_end so test_pool
 * compiles standalone without requiring the full simulation archive.
 * ========================================================================= */

int32_t sh_battle_advance(ShBattle *b, int32_t ticks) {
    if (!b || ticks <= 0) return 0;
    b->tick_count += ticks;
    return ticks;
}

ShBattleResult sh_battle_run_to_end(ShBattle *b, double max_seconds) {
    ShBattleResult r;
    memset(&r, 0, sizeof(r));
    if (!b) return r;
    b->tick_count += 1;
    b->finished = true;
    r.tick_count = b->tick_count;
    r.time = max_seconds;
    r.reason = SH_END_CLEARED;
    return r;
}

/* =========================================================================
 * Scalar reference implementations for RL kernels
 * ========================================================================= */

static void ref_sgemm_nt(const float *a, const float *b, const float *bias,
                         float *c, int32_t M, int32_t N, int32_t K) {
    for (int32_t i = 0; i < M; i++) {
        const float *ai = a + (size_t)i * (size_t)K;
        float *ci = c + (size_t)i * (size_t)N;
        for (int32_t j = 0; j < N; j++) {
            const float *bj = b + (size_t)j * (size_t)K;
            double sum = bias ? (double)bias[j] : 0.0;
            for (int32_t k = 0; k < K; k++) sum += (double)ai[k] * (double)bj[k];
            ci[j] = (float)sum;
        }
    }
}

static void ref_layernorm(const float *x, const float *gamma, const float *beta,
                          float *out, int32_t rows, int32_t dim, float eps) {
    for (int32_t r = 0; r < rows; r++) {
        const float *xr = x + (size_t)r * (size_t)dim;
        float *orow = out + (size_t)r * (size_t)dim;
        double sum = 0.0, sq = 0.0;
        for (int32_t i = 0; i < dim; i++) {
            double v = (double)xr[i];
            sum += v;
            sq += v * v;
        }
        double mean = sum / (double)dim;
        double var = sq / (double)dim - mean * mean;
        if (var < 0.0) var = 0.0;
        float inv = (float)(1.0 / sqrt(var + (double)eps));
        float m = (float)mean;
        for (int32_t i = 0; i < dim; i++) {
            float y = (xr[i] - m) * inv;
            if (gamma) y *= gamma[i];
            if (beta) y += beta[i];
            orow[i] = y;
        }
    }
}

static void ref_gelu(const float *in, float *out, int32_t n) {
    const float k0 = 0.7978845608f;
    const float k1 = 0.044715f;
    for (int32_t i = 0; i < n; i++) {
        float v = in[i];
        float u = k0 * (v + k1 * v * v * v);
        out[i] = 0.5f * v * (1.0f + tanhf(u));
    }
}

static void ref_mhsa_f32(const float *qkv, const uint8_t *mask, float *out,
                         float *scratch, int32_t T, int32_t H, int32_t D) {
    const int32_t E = H * D;
    const int32_t stride = 3 * E;
    const float scale = 1.0f / sqrtf((float)D);
    for (int32_t h = 0; h < H; h++) {
        const int32_t hoff = h * D;
        for (int32_t i = 0; i < T; i++) {
            const float *qi = qkv + (size_t)i * (size_t)stride + hoff;
            float max_s = -1e30f;
            for (int32_t j = 0; j < T; j++) {
                if (mask && !mask[j]) { scratch[j] = -1e30f; continue; }
                const float *kj = qkv + (size_t)j * (size_t)stride + E + hoff;
                float dot = 0.0f;
                for (int32_t d = 0; d < D; d++) dot += qi[d] * kj[d];
                dot *= scale;
                scratch[j] = dot;
                if (dot > max_s) max_s = dot;
            }
            float denom = 0.0f;
            for (int32_t j = 0; j < T; j++) {
                if (mask && !mask[j]) { scratch[j] = 0.0f; continue; }
                float w = expf(scratch[j] - max_s);
                scratch[j] = w;
                denom += w;
            }
            float inv = denom > 0.0f ? (1.0f / denom) : 0.0f;
            float *oi = out + (size_t)i * (size_t)E + hoff;
            for (int32_t d = 0; d < D; d++) oi[d] = 0.0f;
            for (int32_t j = 0; j < T; j++) {
                float w = scratch[j] * inv;
                if (w == 0.0f) continue;
                const float *vj = qkv + (size_t)j * (size_t)stride + 2 * E + hoff;
                for (int32_t d = 0; d < D; d++) oi[d] += w * vj[d];
            }
        }
    }
}

static float max_abs_diff(const float *a, const float *b, int32_t n) {
    float mx = 0.0f;
    for (int32_t i = 0; i < n; i++) {
        float d = fabsf(a[i] - b[i]);
        if (isnan(d) || isinf(d)) return 1e30f;
        if (d > mx) mx = d;
    }
    return mx;
}

/* =========================================================================
 * Thread Pool Tests
 * ========================================================================= */

typedef struct CoverageCtx {
    _Atomic int32_t *hits;
    _Atomic int32_t bad_worker;
    int32_t max_threads;
} CoverageCtx;

static void coverage_range_fn(void *vctx, int32_t start, int32_t end, int32_t worker_idx) {
    CoverageCtx *ctx = (CoverageCtx *)vctx;
    if (worker_idx < 0 || worker_idx >= ctx->max_threads) {
        atomic_store_explicit(&ctx->bad_worker, 1, memory_order_relaxed);
    }
    for (int32_t i = start; i < end; i++) {
        atomic_fetch_add_explicit(&ctx->hits[i], 1, memory_order_relaxed);
    }
}

static void test_pool_coverage_and_topology(void) {
    const int32_t thread_counts[] = {1, 4, 8, 16};
    const int32_t item_counts[] = {1, 7, 15, 64, 1000, 10007};
    const int32_t min_chunks[] = {1, 3, 16, 100};

    CHECK(sh_pool_threads(NULL) == 0, "sh_pool_threads(NULL) == 0");
    CHECK(sh_pool_numa_nodes(NULL) == 0, "sh_pool_numa_nodes(NULL) == 0");
    CHECK(sh_pool_worker_node(NULL, 0) == -1, "sh_pool_worker_node(NULL, 0) == -1");

    for (size_t ti = 0; ti < sizeof(thread_counts) / sizeof(thread_counts[0]); ti++) {
        int32_t nt = thread_counts[ti];
        for (int cfg_mode = 0; cfg_mode < 2; cfg_mode++) {
            ShPoolConfig cfg = {
                .num_threads = nt,
                .pin_threads = (cfg_mode == 1),
                .numa_aware = (cfg_mode == 1),
                .spin_iters = (cfg_mode == 1) ? 1024 : 256
            };
            ShBattlePool *p = sh_pool_create_ex(&cfg);
            CHECK(p != NULL, "sh_pool_create_ex(%d, mode=%d) non-NULL", nt, cfg_mode);
            if (!p) continue;

            int32_t actual_t = sh_pool_threads(p);
            int32_t nodes = sh_pool_numa_nodes(p);
            CHECK(actual_t == nt, "threads=%d matches requested %d", actual_t, nt);
            CHECK(nodes >= 1 && nodes <= SH_MAX_NUMA_NODES, "numa_nodes=%d in [1..%d]", nodes, SH_MAX_NUMA_NODES);

            bool nodes_ok = true;
            for (int32_t w = 0; w < actual_t; w++) {
                int32_t wn = sh_pool_worker_node(p, w);
                if (wn < 0 || wn >= nodes) nodes_ok = false;
            }
            CHECK(nodes_ok, "all worker_node values valid for nt=%d", nt);
            CHECK(sh_pool_worker_node(p, -1) == -1, "worker_node(-1) == -1");
            CHECK(sh_pool_worker_node(p, actual_t) == -1, "worker_node(nt) == -1");

            for (size_t ci = 0; ci < sizeof(item_counts) / sizeof(item_counts[0]); ci++) {
                int32_t n = item_counts[ci];
                _Atomic int32_t *hits = (_Atomic int32_t *)calloc((size_t)n, sizeof(_Atomic int32_t));
                for (size_t mi = 0; mi < sizeof(min_chunks) / sizeof(min_chunks[0]); mi++) {
                    for (int32_t i = 0; i < n; i++) atomic_store_explicit(&hits[i], 0, memory_order_relaxed);
                    CoverageCtx ctx = { .hits = hits, .bad_worker = 0, .max_threads = actual_t };
                    sh_pool_parallel_for(p, n, min_chunks[mi], coverage_range_fn, &ctx);

                    bool exact = (atomic_load(&ctx.bad_worker) == 0);
                    for (int32_t i = 0; i < n; i++) {
                        if (atomic_load_explicit(&hits[i], memory_order_relaxed) != 1) {
                            exact = false;
                            break;
                        }
                    }
                    CHECK(exact, "exact coverage nt=%d mode=%d count=%d min_chunk=%d",
                          nt, cfg_mode, n, min_chunks[mi]);
                }
                free(hits);
            }

            sh_pool_destroy(p);
        }
    }
}

typedef struct StressCtx {
    _Atomic int64_t total;
} StressCtx;

static void stress_range_fn(void *vctx, int32_t start, int32_t end, int32_t worker_idx) {
    (void)worker_idx;
    StressCtx *ctx = (StressCtx *)vctx;
    int64_t s = 0;
    for (int32_t i = start; i < end; i++) s += (int64_t)i;
    atomic_fetch_add_explicit(&ctx->total, s, memory_order_relaxed);
}

static void test_pool_rapid_dispatches_and_sleep_transitions(void) {
    /* 1. 10,000 rapid dispatches on 8 threads with periodic micro-pauses to trigger spin->sleep->wake */
    ShPoolConfig cfg1 = { .num_threads = 8, .pin_threads = true, .numa_aware = true, .spin_iters = 512 };
    ShBattlePool *p1 = sh_pool_create_ex(&cfg1);
    CHECK(p1 != NULL, "stress pool 8T created");
    if (p1) {
        const int32_t N = 256;
        const int64_t expected = (int64_t)N * (N - 1) / 2;
        bool all_ok = true;
        struct timespec pause_ts = { .tv_sec = 0, .tv_nsec = 200000 }; /* 0.2 ms */
        for (int32_t iter = 0; iter < 10000; iter++) {
            StressCtx ctx;
            atomic_init(&ctx.total, 0);
            sh_pool_parallel_for(p1, N, 1, stress_range_fn, &ctx);
            if (atomic_load(&ctx.total) != expected) {
                all_ok = false;
                break;
            }
            /* Every 2500 iterations, sleep briefly so workers transition to condvar sleep and wake cleanly */
            if (iter == 2500 || iter == 5000 || iter == 7500) {
                nanosleep(&pause_ts, NULL);
            }
        }
        CHECK(all_ok, "10,000 rapid dispatches (8T, spin+sleep transitions) exact & deadlock-free");
        sh_pool_destroy(p1);
    }

    /* 2. 2,000 dispatches with spin_iters = 0 (forces condvar sleep/wake every single batch) */
    ShPoolConfig cfg2 = { .num_threads = 8, .pin_threads = false, .numa_aware = true, .spin_iters = 0 };
    ShBattlePool *p2 = sh_pool_create_ex(&cfg2);
    CHECK(p2 != NULL, "zero-spin pool 8T created");
    if (p2) {
        const int32_t N = 128;
        const int64_t expected = (int64_t)N * (N - 1) / 2;
        bool all_ok = true;
        for (int32_t iter = 0; iter < 2000; iter++) {
            StressCtx ctx;
            atomic_init(&ctx.total, 0);
            sh_pool_parallel_for(p2, N, 1, stress_range_fn, &ctx);
            if (atomic_load(&ctx.total) != expected) {
                all_ok = false;
                break;
            }
        }
        CHECK(all_ok, "2,000 zero-spin dispatches (pure condvar sleep/wake) exact & deadlock-free");
        sh_pool_destroy(p2);
    }

    /* 3. Backwards-compatible sh_pool_create / step_batch / run_batch */
    ShBattlePool *p3 = sh_pool_create(4);
    CHECK(p3 != NULL && sh_pool_threads(p3) == 4, "sh_pool_create(4) backwards-compatible");
    if (p3) {
        const int32_t B = 64;
        ShBattle *storage = (ShBattle *)calloc((size_t)B, sizeof(ShBattle));
        ShBattle **ptrs = (ShBattle **)malloc((size_t)B * sizeof(ShBattle *));
        ShBattleResult *res = (ShBattleResult *)calloc((size_t)B, sizeof(ShBattleResult));
        for (int32_t i = 0; i < B; i++) ptrs[i] = &storage[i];

        sh_pool_step_batch(p3, ptrs, B, 5);
        bool step_ok = true;
        for (int32_t i = 0; i < B; i++) {
            if (storage[i].tick_count != 5) step_ok = false;
        }
        CHECK(step_ok, "sh_pool_step_batch stepped all 64 battles by 5 ticks");

        sh_pool_run_batch(p3, ptrs, B, 120.0, res);
        bool run_ok = true;
        for (int32_t i = 0; i < B; i++) {
            if (!storage[i].finished || res[i].tick_count != 6 || res[i].reason != SH_END_CLEARED) {
                run_ok = false;
            }
        }
        CHECK(run_ok, "sh_pool_run_batch finished all 64 battles and populated out_results");

        free(res);
        free(ptrs);
        free(storage);
        sh_pool_destroy(p3);
    }
}

/* =========================================================================
 * RL SIMD Kernel Numerical Parity Tests (maxErr < 1e-5 vs scalar reference)
 * ========================================================================= */

static void test_rl_sgemm_parity(void) {
    const struct { int32_t M, N, K; } shapes[] = {
        {48, 192, 576},
        {1, 192, 576},
        {2, 37, 19},
        {3, 15, 7},
        {4, 16, 256},
        {5, 17, 257},
        {6, 16, 256},
        {7, 31, 513},
        {11, 49, 13},
        {19, 33, 64},
        {96, 64, 256},  /* exercises 6x16 packed exact */
        {101, 49, 257}, /* exercises 6x16 + 4x16 + 1x16 + nr<16 + multi-KC */
        {98, 35, 513},  /* exercises 6x16 + 2x16 + nr<16 + 3 KC blocks */
        {4, 8, 0}
    };

    for (size_t s = 0; s < sizeof(shapes) / sizeof(shapes[0]); s++) {
        int32_t M = shapes[s].M, N = shapes[s].N, K = shapes[s].K;
        size_t a_sz = (size_t)(M * (K > 0 ? K : 1));
        size_t b_sz = (size_t)(N * (K > 0 ? K : 1));
        float *A = (float *)malloc(a_sz * sizeof(float));
        float *B = (float *)malloc(b_sz * sizeof(float));
        float *bias = (float *)malloc((size_t)N * sizeof(float));
        float *C_opt = (float *)malloc((size_t)M * (size_t)N * sizeof(float));
        float *C_ref = (float *)malloc((size_t)M * (size_t)N * sizeof(float));

        for (size_t i = 0; i < a_sz; i++) A[i] = (float)((int)(i * 17u % 101u) - 50) * 0.013f;
        for (size_t i = 0; i < b_sz; i++) B[i] = (float)((int)(i * 31u % 97u) - 48) * 0.011f;
        for (int32_t i = 0; i < N; i++) bias[i] = (float)((i * 13) % 53 - 26) * 0.02f;

        for (int with_bias = 0; with_bias < 2; with_bias++) {
            const float *bp = with_bias ? bias : NULL;
            sh_rl_sgemm_nt(A, B, bp, C_opt, M, N, K);
            ref_sgemm_nt(A, B, bp, C_ref, M, N, K);
            float err = max_abs_diff(C_opt, C_ref, M * N);
            CHECK(err < 1e-5f, "sgemm_nt(%d,%d,%d, bias=%d) maxErr=%.2e < 1e-5",
                  M, N, K, with_bias, (double)err);
        }

        free(A); free(B); free(bias); free(C_opt); free(C_ref);
    }
}

static void test_rl_layernorm_parity(void) {
    const struct { int32_t rows, dim; float offset; } cases[] = {
        {48, 576, 0.0f},
        {5, 19, 0.0f},
        {3, 7, 0.0f},
        {8, 128, 1000.0f} /* tests FP64 variance stability under large mean */
    };

    for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
        int32_t R = cases[c].rows, D = cases[c].dim;
        float *X = (float *)malloc((size_t)R * (size_t)D * sizeof(float));
        float *G = (float *)malloc((size_t)D * sizeof(float));
        float *B = (float *)malloc((size_t)D * sizeof(float));
        float *O_opt = (float *)malloc((size_t)R * (size_t)D * sizeof(float));
        float *O_ref = (float *)malloc((size_t)R * (size_t)D * sizeof(float));

        for (int32_t i = 0; i < R * D; i++) {
            X[i] = cases[c].offset + (float)((i * 29) % 103 - 51) * 0.05f;
        }
        for (int32_t i = 0; i < D; i++) {
            G[i] = 0.5f + (float)((i * 7) % 19) * 0.1f;
            B[i] = (float)((i * 11) % 23 - 11) * 0.03f;
        }

        for (int mode = 0; mode < 4; mode++) {
            const float *gp = (mode & 1) ? G : NULL;
            const float *bp = (mode & 2) ? B : NULL;
            sh_rl_layernorm(X, gp, bp, O_opt, R, D, 1e-5f);
            ref_layernorm(X, gp, bp, O_ref, R, D, 1e-5f);
            float err = max_abs_diff(O_opt, O_ref, R * D);
            CHECK(err < 1e-5f, "layernorm(%d,%d, mode=%d) maxErr=%.2e < 1e-5",
                  R, D, mode, (double)err);
        }

        /* In-place aliasing check */
        memcpy(O_opt, X, (size_t)R * (size_t)D * sizeof(float));
        sh_rl_layernorm(O_opt, G, B, O_opt, R, D, 1e-5f);
        ref_layernorm(X, G, B, O_ref, R, D, 1e-5f);
        float err_ip = max_abs_diff(O_opt, O_ref, R * D);
        CHECK(err_ip < 1e-5f, "layernorm(%d,%d, inplace) maxErr=%.2e < 1e-5", R, D, (double)err_ip);

        free(X); free(G); free(B); free(O_opt); free(O_ref);
    }
}

static void test_rl_gelu_parity(void) {
    const int32_t lens[] = {1, 7, 15, 23, 256, 4099};
    for (size_t l = 0; l < sizeof(lens) / sizeof(lens[0]); l++) {
        int32_t n = lens[l];
        float *in = (float *)malloc((size_t)n * sizeof(float));
        float *opt = (float *)malloc((size_t)n * sizeof(float));
        float *ref = (float *)malloc((size_t)n * sizeof(float));

        for (int32_t i = 0; i < n; i++) {
            if (i == 0) in[i] = 0.0f;
            else if (i == 1 && n > 1) in[i] = -50.0f;
            else if (i == 2 && n > 2) in[i] = 50.0f;
            else in[i] = -12.0f + 24.0f * (float)i / (float)(n > 1 ? n - 1 : 1);
        }
        memcpy(opt, in, (size_t)n * sizeof(float));
        sh_rl_gelu_inplace(opt, n);
        ref_gelu(in, ref, n);

        float err = max_abs_diff(opt, ref, n);
        CHECK(err < 1e-5f, "gelu_inplace(n=%d) maxErr=%.2e < 1e-5", n, (double)err);

        free(in); free(opt); free(ref);
    }
}

static void test_rl_mhsa_parity(void) {
    const struct { int32_t T, H, D; } cases[] = {
        {48, 6, 32},
        {13, 4, 64},
        {9, 3, 19},
        {5, 2, 7}
    };

    for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
        int32_t T = cases[c].T, H = cases[c].H, D = cases[c].D;
        size_t qkv_sz = (size_t)T * 3u * (size_t)H * (size_t)D;
        size_t out_sz = (size_t)T * (size_t)H * (size_t)D;
        float *qkv = (float *)malloc(qkv_sz * sizeof(float));
        float *out_opt = (float *)malloc(out_sz * sizeof(float));
        float *out_ref = (float *)malloc(out_sz * sizeof(float));
        float *scr = (float *)malloc((size_t)T * sizeof(float));
        uint8_t *mask = (uint8_t *)malloc((size_t)T * sizeof(uint8_t));

        for (size_t i = 0; i < qkv_sz; i++) qkv[i] = (float)((int)(i * 23u % 97u) - 48) * 0.025f;
        for (int32_t i = 0; i < T; i++) mask[i] = (uint8_t)((i % 3) != 2 ? 1u : 0u);

        for (int use_mask = 0; use_mask < 2; use_mask++) {
            const uint8_t *mp = use_mask ? mask : NULL;
            sh_rl_mhsa_f32(qkv, mp, out_opt, scr, T, H, D);
            ref_mhsa_f32(qkv, mp, out_ref, scr, T, H, D);
            float err = max_abs_diff(out_opt, out_ref, (int32_t)out_sz);
            CHECK(err < 1e-5f, "mhsa_f32(T=%d,H=%d,D=%d, mask=%d) maxErr=%.2e < 1e-5",
                  T, H, D, use_mask, (double)err);
        }

        free(qkv); free(out_opt); free(out_ref); free(scr); free(mask);
    }
}

/* =========================================================================
 * Performance Micro-Benchmarks
 * ========================================================================= */

static void noop_range_fn(void *ctx, int32_t start, int32_t end, int32_t worker_idx) {
    (void)ctx; (void)start; (void)end; (void)worker_idx;
}

static void run_benchmarks(void) {
    const int32_t M = 48, N = 192, K = 576, ITERS = 200;
    float *A = (float *)aligned_alloc(64, ((size_t)M * (size_t)K * sizeof(float) + 63u) & ~(size_t)63u);
    float *B = (float *)aligned_alloc(64, ((size_t)N * (size_t)K * sizeof(float) + 63u) & ~(size_t)63u);
    float *bias = (float *)aligned_alloc(64, ((size_t)N * sizeof(float) + 63u) & ~(size_t)63u);
    float *C = (float *)aligned_alloc(64, ((size_t)M * (size_t)N * sizeof(float) + 63u) & ~(size_t)63u);
    for (int32_t i = 0; i < M * K; i++) A[i] = (float)((i * 17) % 101 - 50) * 0.01f;
    for (int32_t i = 0; i < N * K; i++) B[i] = (float)((i * 31) % 101 - 50) * 0.01f;
    for (int32_t i = 0; i < N; i++) bias[i] = (float)((i * 13) % 50) * 0.01f;

    for (int i = 0; i < 10; i++) sh_rl_sgemm_nt(A, B, bias, C, M, N, K);
    double t0 = now_sec();
    for (int i = 0; i < ITERS; i++) sh_rl_sgemm_nt(A, B, bias, C, M, N, K);
    double dt = now_sec() - t0;
    double flops = 2.0 * (double)M * (double)N * (double)K * (double)ITERS;
    printf("[bench] SGEMM 48x192x576 x %d: %.3f ms, %.2f GFLOP/s (cpu_features=0x%x, chk=%.4f)\n",
           ITERS, dt * 1e3, flops / dt / 1e9, sh_rl_cpu_features(), (double)(C[0] + C[M * N - 1]));

    float *G = (float *)aligned_alloc(64, ((size_t)K * sizeof(float) + 63u) & ~(size_t)63u);
    float *Be = (float *)aligned_alloc(64, ((size_t)K * sizeof(float) + 63u) & ~(size_t)63u);
    float *O = (float *)aligned_alloc(64, ((size_t)M * (size_t)K * sizeof(float) + 63u) & ~(size_t)63u);
    for (int32_t i = 0; i < K; i++) { G[i] = 1.0f; Be[i] = 0.1f; }
    t0 = now_sec();
    for (int i = 0; i < 2000; i++) sh_rl_layernorm(A, G, Be, O, M, K, 1e-5f);
    dt = now_sec() - t0;
    printf("[bench] LayerNorm 48x576 x 2000: %.3f ms (chk=%.4f)\n", dt * 1e3, (double)(O[0] + O[M * K - 1]));

    t0 = now_sec();
    for (int i = 0; i < 2000; i++) {
        memcpy(O, A, (size_t)M * (size_t)K * sizeof(float));
        sh_rl_gelu_inplace(O, M * K);
    }
    dt = now_sec() - t0;
    printf("[bench] GELU %d x 2000: %.3f ms (chk=%.4f)\n", M * K, dt * 1e3, (double)(O[0] + O[M * K - 1]));

    const int32_t T = 48, H = 6, D = 32;
    float *qkv = (float *)aligned_alloc(64, ((size_t)T * 3u * (size_t)H * (size_t)D * sizeof(float) + 63u) & ~(size_t)63u);
    float *mout = (float *)aligned_alloc(64, ((size_t)T * (size_t)H * (size_t)D * sizeof(float) + 63u) & ~(size_t)63u);
    float *scr = (float *)aligned_alloc(64, ((size_t)T * sizeof(float) + 63u) & ~(size_t)63u);
    for (int32_t i = 0; i < T * 3 * H * D; i++) qkv[i] = (float)((i * 23) % 97 - 48) * 0.02f;
    t0 = now_sec();
    for (int i = 0; i < 1000; i++) sh_rl_mhsa_f32(qkv, NULL, mout, scr, T, H, D);
    dt = now_sec() - t0;
    printf("[bench] MHSA T=%d H=%d D=%d x 1000: %.3f ms (chk=%.4f)\n",
           T, H, D, dt * 1e3, (double)(mout[0] + mout[T * H * D - 1]));

    /* Pool dispatch latency benchmark (4T pinned, lock-free fast path) */
    ShPoolConfig pcfg = { .num_threads = 4, .pin_threads = true, .numa_aware = true, .spin_iters = 2048 };
    ShBattlePool *pool = sh_pool_create_ex(&pcfg);
    for (int i = 0; i < 200; i++) sh_pool_parallel_for(pool, 64, 1, noop_range_fn, NULL);
    t0 = now_sec();
    for (int i = 0; i < 5000; i++) sh_pool_parallel_for(pool, 64, 1, noop_range_fn, NULL);
    dt = now_sec() - t0;
    printf("[bench] Pool 4T x 5000 dispatches: %.3f ms (%.3f us/dispatch, numa_nodes=%d)\n",
           dt * 1e3, dt * 1e6 / 5000.0, sh_pool_numa_nodes(pool));
    sh_pool_destroy(pool);

    free(A); free(B); free(bias); free(C); free(G); free(Be); free(O); free(qkv); free(mout); free(scr);
}

int main(void) {
    test_pool_coverage_and_topology();
    test_pool_rapid_dispatches_and_sleep_transitions();
    test_rl_sgemm_parity();
    test_rl_layernorm_parity();
    test_rl_gelu_parity();
    test_rl_mhsa_parity();

    printf("[test_pool] %d passed, %d failed\n", g_passed, g_failed);
    if (g_failed == 0) {
        run_benchmarks();
    }
    return g_failed == 0 ? 0 : 1;
}
