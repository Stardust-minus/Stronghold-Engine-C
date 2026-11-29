/* src/core/pool.c — NUMA-aware, cache-line-padded, work-stealing persistent thread pool
 * Designed for 32-64+ core multi-socket servers, 30 Hz low-latency online stepping, and RL VecEnv. */

#ifdef __linux__
#  ifndef _GNU_SOURCE
#    define _GNU_SOURCE
#  endif
#  include <sched.h>
#  include <stdio.h>
#else
#  ifndef _POSIX_C_SOURCE
#    define _POSIX_C_SOURCE 200809L
#  endif
#endif

#include "stronghold/sh_pool.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if defined(__x86_64__) || defined(_M_X64)
#  include <immintrin.h>
#  define SH_CPU_PAUSE() _mm_pause()
#elif defined(__aarch64__) || defined(__arm__)
#  define SH_CPU_PAUSE() __asm__ __volatile__("yield" ::: "memory")
#else
#  define SH_CPU_PAUSE() ((void)0)
#endif

#define SH_POOL_MAX_THREADS 256
#define SH_POOL_MAX_QUEUES  16
#define SH_POOL_MAX_CPUS    1024
#define SH_POOL_DEFAULT_SPIN 1024

typedef enum ShPoolJobKind {
    SH_JOB_NONE  = 0,
    SH_JOB_STEP  = 1,
    SH_JOB_RUN   = 2,
    SH_JOB_RANGE = 3
} ShPoolJobKind;

/* Dedicated 64-byte cache line per NUMA work queue: zero cross-socket atomic traffic
 * while workers drain their own local node queue. */
typedef struct ShNodeQueue {
    _Alignas(64) _Atomic int32_t cursor;
    int32_t end;
    int32_t node_id;
    int32_t worker_count;
} ShNodeQueue;

/* Dedicated 64-byte cache line per worker: lock-free completion signaling with zero
 * shared atomic counter contention across threads or sockets. */
typedef struct ShWorkerCtx {
    _Alignas(64) ShBattlePool *pool;
    int32_t worker_idx;
    int32_t node_id;
    int32_t cpu_id;
    int32_t home_queue;
    _Atomic uint64_t done_epoch;
} ShWorkerCtx;

struct ShBattlePool {
    /* Cold configuration & topology metadata */
    _Alignas(64) int32_t num_threads;
    int32_t num_numa_nodes;
    int32_t num_queues;
    int32_t spin_iters;
    bool pin_threads;
    bool numa_aware;
    pthread_t *workers;
    ShWorkerCtx *worker_ctxs;
#ifdef __linux__
    cpu_set_t orig_affinity;
    bool orig_affinity_valid;
#endif

    /* Per-batch immutable job descriptor (written before epoch release, read-only during batch) */
    _Alignas(64) ShPoolJobKind job_kind;
    int32_t count;
    int32_t chunk;
    ShBattle *const *battles;
    int32_t ticks;
    double max_seconds;
    ShBattleResult *out_results;
    ShPoolRangeFn range_fn;
    void *range_ctx;

    /* Hot dispatch generation counter on its own cache line */
    _Alignas(64) _Atomic uint64_t epoch;
    _Atomic bool shutdown;

    /* Sleep state flags on their own cache line (read on fast path, mutated only on sleep/wake) */
    _Alignas(64) _Atomic int32_t sleeping_workers;
    _Alignas(64) _Atomic int32_t main_sleeping;

    /* Cold sleep/wakeup synchronization primitives on their own cache line */
    _Alignas(64) pthread_mutex_t mu;
    pthread_cond_t cv_work;
    pthread_cond_t cv_done;

    /* Per-NUMA-node / per-shard work-stealing queues (each 64-byte aligned) */
    _Alignas(64) ShNodeQueue queues[SH_POOL_MAX_QUEUES];
};

static void *alloc_aligned64(size_t size) {
    size_t padded = (size + 63u) & ~(size_t)63u;
    if (padded == 0u) padded = 64u;
    void *ptr = aligned_alloc(64u, padded);
    if (ptr) memset(ptr, 0, padded);
    return ptr;
}

/* =========================================================================
 * Portable Topology Discovery (Linux sysfs + sched_getaffinity with fallback)
 * ========================================================================= */

typedef struct ShTopology {
    int32_t num_nodes;
    int32_t node_cpu_count[SH_MAX_NUMA_NODES];
    int32_t node_primary_count[SH_MAX_NUMA_NODES];
    int32_t node_cpus[SH_MAX_NUMA_NODES][SH_POOL_MAX_CPUS];
} ShTopology;

#ifdef __linux__
static bool parse_cpu_list_file(const char *path, uint8_t *bitmap, int32_t max_cpus) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    char buf[2048];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';

    bool any = false;
    const char *p = buf;
    while (*p) {
        while (*p && (*p < '0' || *p > '9')) p++;
        if (!*p) break;
        int32_t a = 0;
        while (*p >= '0' && *p <= '9') {
            a = a * 10 + (*p - '0');
            p++;
        }
        int32_t b = a;
        if (*p == '-') {
            p++;
            b = 0;
            while (*p >= '0' && *p <= '9') {
                b = b * 10 + (*p - '0');
                p++;
            }
        }
        if (a < 0) a = 0;
        if (b >= max_cpus) b = max_cpus - 1;
        for (int32_t c = a; c <= b; c++) {
            bitmap[c] = 1u;
            any = true;
        }
    }
    return any;
}

static void pin_current_thread_cpu(int32_t cpu_id) {
    if (cpu_id < 0 || cpu_id >= CPU_SETSIZE) return;
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET((unsigned)cpu_id, &set);
    (void)pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
}
#endif

static void discover_topology(ShTopology *topo) {
    memset(topo, 0, sizeof(*topo));

    uint8_t allowed[SH_POOL_MAX_CPUS];
    memset(allowed, 0, sizeof(allowed));
    int32_t allowed_cpus[SH_POOL_MAX_CPUS];
    int32_t allowed_count = 0;

#ifdef __linux__
    cpu_set_t mask;
    CPU_ZERO(&mask);
    if (sched_getaffinity(0, sizeof(mask), &mask) == 0) {
        int32_t limit = CPU_SETSIZE < SH_POOL_MAX_CPUS ? CPU_SETSIZE : SH_POOL_MAX_CPUS;
        for (int32_t c = 0; c < limit; c++) {
            if (CPU_ISSET((unsigned)c, &mask)) {
                allowed[c] = 1u;
                allowed_cpus[allowed_count++] = c;
            }
        }
    }
#endif

    if (allowed_count == 0) {
        long nprocs = sysconf(_SC_NPROCESSORS_ONLN);
        if (nprocs < 1) nprocs = 1;
        if (nprocs > SH_POOL_MAX_CPUS) nprocs = SH_POOL_MAX_CPUS;
        for (int32_t c = 0; c < (int32_t)nprocs; c++) {
            allowed[c] = 1u;
            allowed_cpus[allowed_count++] = c;
        }
    }

    int32_t cpu_node[SH_POOL_MAX_CPUS];
    uint8_t is_primary[SH_POOL_MAX_CPUS];
    for (int32_t c = 0; c < SH_POOL_MAX_CPUS; c++) {
        cpu_node[c] = -1;
        is_primary[c] = 1u;
    }

    int32_t active_nodes = 0;

#ifdef __linux__
    /* Discover active NUMA nodes containing at least one allowed CPU */
    for (int32_t k = 0; k < 64 && active_nodes < SH_MAX_NUMA_NODES; k++) {
        char path[128];
        snprintf(path, sizeof(path), "/sys/devices/system/node/node%d/cpulist", k);
        uint8_t node_bm[SH_POOL_MAX_CPUS];
        memset(node_bm, 0, sizeof(node_bm));
        if (!parse_cpu_list_file(path, node_bm, SH_POOL_MAX_CPUS)) continue;

        bool has_allowed = false;
        for (int32_t i = 0; i < allowed_count; i++) {
            int32_t c = allowed_cpus[i];
            if (node_bm[c]) {
                cpu_node[c] = active_nodes;
                has_allowed = true;
            }
        }
        if (has_allowed) active_nodes++;
    }

    /* Identify primary physical cores vs SMT siblings via thread_siblings_list */
    for (int32_t i = 0; i < allowed_count; i++) {
        int32_t c = allowed_cpus[i];
        char path[128];
        snprintf(path, sizeof(path),
                 "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list", c);
        uint8_t sib_bm[SH_POOL_MAX_CPUS];
        memset(sib_bm, 0, sizeof(sib_bm));
        if (!parse_cpu_list_file(path, sib_bm, SH_POOL_MAX_CPUS)) continue;

        /* Smallest allowed CPU in this sibling set is treated as the primary hardware thread */
        for (int32_t s = 0; s < c; s++) {
            if (sib_bm[s] && allowed[s]) {
                is_primary[c] = 0u;
                break;
            }
        }
    }
#endif

    if (active_nodes == 0) active_nodes = 1;
    for (int32_t i = 0; i < allowed_count; i++) {
        int32_t c = allowed_cpus[i];
        if (cpu_node[c] < 0 || cpu_node[c] >= active_nodes) cpu_node[c] = 0;
    }

    topo->num_nodes = active_nodes;

    /* Populate each node's CPU list: distinct physical cores first, then SMT siblings */
    for (int32_t nd = 0; nd < active_nodes; nd++) {
        int32_t cnt = 0;
        for (int32_t i = 0; i < allowed_count; i++) {
            int32_t c = allowed_cpus[i];
            if (cpu_node[c] == nd && is_primary[c]) {
                topo->node_cpus[nd][cnt++] = c;
            }
        }
        topo->node_primary_count[nd] = cnt;
        for (int32_t i = 0; i < allowed_count; i++) {
            int32_t c = allowed_cpus[i];
            if (cpu_node[c] == nd && !is_primary[c]) {
                topo->node_cpus[nd][cnt++] = c;
            }
        }
        topo->node_cpu_count[nd] = cnt;
    }
}

/* =========================================================================
 * Work Execution & Local-First NUMA Work Stealing
 * ========================================================================= */

static inline void execute_range(const ShBattlePool *p, int32_t s, int32_t e, int32_t worker_idx) {
    const ShPoolJobKind kind = p->job_kind;
    if (kind == SH_JOB_RANGE) {
        p->range_fn(p->range_ctx, s, e, worker_idx);
    } else if (kind == SH_JOB_STEP) {
        ShBattle *const *battles = p->battles;
        const int32_t ticks = p->ticks;
        for (int32_t i = s; i < e; i++) {
            ShBattle *b = battles[i];
            if (b && !b->finished) sh_battle_advance(b, ticks);
        }
    } else if (kind == SH_JOB_RUN) {
        ShBattle *const *battles = p->battles;
        const double max_s = p->max_seconds;
        ShBattleResult *out = p->out_results;
        for (int32_t i = s; i < e; i++) {
            ShBattle *b = battles[i];
            if (!b) continue;
            ShBattleResult r = sh_battle_run_to_end(b, max_s);
            if (out) out[i] = r;
        }
    }
}

static inline void drain_queue(ShBattlePool *p, int32_t q_idx, int32_t chunk, int32_t worker_idx) {
    ShNodeQueue *q = &p->queues[q_idx];
    const int32_t end = q->end;
    for (;;) {
        /* Read-only peek avoids dirtying remote cache lines once a queue is exhausted */
        int32_t peek = atomic_load_explicit(&q->cursor, memory_order_relaxed);
        if (peek >= end) break;
        int32_t s = atomic_fetch_add_explicit(&q->cursor, chunk, memory_order_relaxed);
        if (s >= end) break;
        int32_t rem = end - s;
        int32_t e = (rem < chunk) ? end : (s + chunk);
        execute_range(p, s, e, worker_idx);
    }
}

static void execute_pool_work(ShBattlePool *p, const ShWorkerCtx *wctx) {
    const int32_t num_q = p->num_queues;
    const int32_t chunk = p->chunk;
    const int32_t worker_idx = wctx->worker_idx;
    const int32_t hq = wctx->home_queue;
    const int32_t my_node = wctx->node_id;

    /* 1. Drain worker's own home shard first (zero cross-socket atomic traffic) */
    drain_queue(p, hq, chunk, worker_idx);
    if (num_q <= 1) return;

    /* 2. Steal from sibling shards on the SAME NUMA node */
    if (p->numa_aware && p->num_numa_nodes > 1) {
        for (int32_t off = 1; off < num_q; off++) {
            int32_t q = (hq + off) % num_q;
            if (p->queues[q].node_id == my_node) {
                drain_queue(p, q, chunk, worker_idx);
            }
        }
        /* 3. Finally steal from remote NUMA nodes (staggered starting offset) */
        for (int32_t off = 1; off < num_q; off++) {
            int32_t q = (hq + off) % num_q;
            if (p->queues[q].node_id != my_node) {
                drain_queue(p, q, chunk, worker_idx);
            }
        }
    } else {
        for (int32_t off = 1; off < num_q; off++) {
            int32_t q = (hq + off) % num_q;
            drain_queue(p, q, chunk, worker_idx);
        }
    }
}

/* =========================================================================
 * Worker Thread Main Loop (Adaptive Spin + Lock-Free Wakeup / Completion)
 * ========================================================================= */

static void *pool_worker_main(void *arg) {
    ShWorkerCtx *wctx = (ShWorkerCtx *)arg;
    ShBattlePool *p = wctx->pool;

#ifdef __linux__
    if (p->pin_threads && wctx->cpu_id >= 0) {
        pin_current_thread_cpu(wctx->cpu_id);
    }
#endif

    const int32_t spin_iters = p->spin_iters;
    uint64_t seen_epoch = 0u;

    for (;;) {
        uint64_t cur = atomic_load_explicit(&p->epoch, memory_order_acquire);
        if (cur == seen_epoch) {
            for (int32_t sp = 0; sp < spin_iters; sp++) {
                SH_CPU_PAUSE();
                cur = atomic_load_explicit(&p->epoch, memory_order_acquire);
                if (cur != seen_epoch || atomic_load_explicit(&p->shutdown, memory_order_relaxed)) {
                    break;
                }
            }
        }
        if (cur == seen_epoch && !atomic_load_explicit(&p->shutdown, memory_order_acquire)) {
            pthread_mutex_lock(&p->mu);
            /* seq_cst RMW pairs with caller's seq_cst fence after epoch store */
            atomic_fetch_add_explicit(&p->sleeping_workers, 1, memory_order_seq_cst);
            while ((cur = atomic_load_explicit(&p->epoch, memory_order_acquire)) == seen_epoch &&
                   !atomic_load_explicit(&p->shutdown, memory_order_acquire)) {
                pthread_cond_wait(&p->cv_work, &p->mu);
            }
            atomic_fetch_sub_explicit(&p->sleeping_workers, 1, memory_order_relaxed);
            pthread_mutex_unlock(&p->mu);
        }

        if (atomic_load_explicit(&p->shutdown, memory_order_acquire)) break;
        seen_epoch = cur;

        execute_pool_work(p, wctx);

        /* Publish completion on worker's private cache line (zero shared RMW contention) */
        atomic_store_explicit(&wctx->done_epoch, seen_epoch, memory_order_release);
        /* seq_cst fence ensures done_epoch store is visible before checking main_sleeping */
        atomic_thread_fence(memory_order_seq_cst);
        if (atomic_load_explicit(&p->main_sleeping, memory_order_relaxed) != 0) {
            pthread_mutex_lock(&p->mu);
            pthread_cond_signal(&p->cv_done);
            pthread_mutex_unlock(&p->mu);
        }
    }
    return NULL;
}

/* =========================================================================
 * Pool Lifecycle & Topology Queries
 * ========================================================================= */

ShBattlePool *sh_pool_create_ex(const ShPoolConfig *cfg) {
    ShPoolConfig eff = {
        .num_threads = 1,
        .pin_threads = false,
        .numa_aware = true,
        .spin_iters = SH_POOL_DEFAULT_SPIN
    };
    if (cfg) eff = *cfg;

    if (eff.num_threads < 1) eff.num_threads = 1;
    if (eff.num_threads > SH_POOL_MAX_THREADS) eff.num_threads = SH_POOL_MAX_THREADS;
    if (eff.spin_iters < 0) eff.spin_iters = SH_POOL_DEFAULT_SPIN;

    ShBattlePool *p = (ShBattlePool *)alloc_aligned64(sizeof(ShBattlePool));
    if (!p) return NULL;

    p->num_threads = eff.num_threads;
    p->pin_threads = eff.pin_threads;
    p->numa_aware = eff.numa_aware;
    p->spin_iters = eff.spin_iters;

    pthread_mutex_init(&p->mu, NULL);
    pthread_cond_init(&p->cv_work, NULL);
    pthread_cond_init(&p->cv_done, NULL);
    atomic_init(&p->epoch, 0u);
    atomic_init(&p->shutdown, false);
    atomic_init(&p->sleeping_workers, 0);
    atomic_init(&p->main_sleeping, 0);

    ShTopology topo;
    discover_topology(&topo);
    p->num_numa_nodes = topo.num_nodes;

    p->worker_ctxs = (ShWorkerCtx *)alloc_aligned64((size_t)eff.num_threads * sizeof(ShWorkerCtx));
    if (!p->worker_ctxs) {
        sh_pool_destroy(p);
        return NULL;
    }

    /* Distribute workers across detected NUMA nodes (physical cores first, balanced spread) */
    int32_t workers_per_node[SH_MAX_NUMA_NODES];
    memset(workers_per_node, 0, sizeof(workers_per_node));
    int32_t remaining = eff.num_threads;

    /* Pass 1: allocate up to each node's distinct physical core capacity, round-robin across nodes */
    bool progress = true;
    while (remaining > 0 && progress) {
        progress = false;
        for (int32_t nd = 0; nd < topo.num_nodes && remaining > 0; nd++) {
            if (workers_per_node[nd] < topo.node_primary_count[nd]) {
                workers_per_node[nd]++;
                remaining--;
                progress = true;
            }
        }
    }
    /* Pass 2: allocate up to each node's total allowed CPU capacity (including SMT siblings) */
    progress = true;
    while (remaining > 0 && progress) {
        progress = false;
        for (int32_t nd = 0; nd < topo.num_nodes && remaining > 0; nd++) {
            if (workers_per_node[nd] < topo.node_cpu_count[nd]) {
                workers_per_node[nd]++;
                remaining--;
                progress = true;
            }
        }
    }
    /* Pass 3: oversubscribed fallback, round-robin across nodes */
    while (remaining > 0) {
        for (int32_t nd = 0; nd < topo.num_nodes && remaining > 0; nd++) {
            workers_per_node[nd]++;
            remaining--;
        }
    }

    /* Assign contiguous worker indices per node and configure NUMA-local work queues */
    int32_t active_used_nodes = 0;
    for (int32_t nd = 0; nd < topo.num_nodes; nd++) {
        if (workers_per_node[nd] > 0) active_used_nodes++;
    }
    if (active_used_nodes < 1) active_used_nodes = 1;

    int32_t w_cursor = 0;
    int32_t q_cursor = 0;
    int32_t max_shards_per_node = SH_POOL_MAX_QUEUES / active_used_nodes;
    if (max_shards_per_node < 1) max_shards_per_node = 1;

    for (int32_t nd = 0; nd < topo.num_nodes; nd++) {
        int32_t wcnt = workers_per_node[nd];
        if (wcnt <= 0) continue;

        int32_t shards = 1;
        if (eff.numa_aware) {
            shards = (wcnt + 7) / 8;
            if (shards > max_shards_per_node) shards = max_shards_per_node;
            if (shards > wcnt) shards = wcnt;
        } else {
            shards = 0; /* assigned below */
        }

        int32_t q_base = q_cursor;
        if (eff.numa_aware) {
            for (int32_t s = 0; s < shards; s++) {
                atomic_init(&p->queues[q_cursor].cursor, 0);
                p->queues[q_cursor].end = 0;
                p->queues[q_cursor].node_id = nd;
                p->queues[q_cursor].worker_count = 0;
                q_cursor++;
            }
        }

        for (int32_t lw = 0; lw < wcnt; lw++) {
            ShWorkerCtx *wc = &p->worker_ctxs[w_cursor];
            wc->pool = p;
            wc->worker_idx = w_cursor;
            wc->node_id = nd;
            wc->cpu_id = (topo.node_cpu_count[nd] > 0)
                ? topo.node_cpus[nd][lw % topo.node_cpu_count[nd]]
                : -1;
            atomic_init(&wc->done_epoch, 0u);
            if (eff.numa_aware) {
                int32_t q_id = q_base + (lw * shards) / wcnt;
                wc->home_queue = q_id;
                p->queues[q_id].worker_count++;
            }
            w_cursor++;
        }
    }

    if (eff.numa_aware) {
        p->num_queues = q_cursor > 0 ? q_cursor : 1;
    } else {
        int32_t num_q = (eff.num_threads + 7) / 8;
        if (num_q < 1) num_q = 1;
        if (num_q > SH_POOL_MAX_QUEUES) num_q = SH_POOL_MAX_QUEUES;
        if (num_q > eff.num_threads) num_q = eff.num_threads;
        p->num_queues = num_q;
        for (int32_t q = 0; q < num_q; q++) {
            atomic_init(&p->queues[q].cursor, 0);
            p->queues[q].end = 0;
            p->queues[q].node_id = 0;
            p->queues[q].worker_count = 0;
        }
        for (int32_t w = 0; w < eff.num_threads; w++) {
            int32_t q_id = (w * num_q) / eff.num_threads;
            p->worker_ctxs[w].home_queue = q_id;
            p->queues[q_id].worker_count++;
        }
    }

#ifdef __linux__
    if (p->pin_threads && p->worker_ctxs[0].cpu_id >= 0) {
        CPU_ZERO(&p->orig_affinity);
        if (sched_getaffinity(0, sizeof(p->orig_affinity), &p->orig_affinity) == 0) {
            p->orig_affinity_valid = true;
        }
        pin_current_thread_cpu(p->worker_ctxs[0].cpu_id);
    }
#endif

    if (eff.num_threads > 1) {
        p->workers = (pthread_t *)calloc((size_t)(eff.num_threads - 1), sizeof(pthread_t));
        if (!p->workers) {
            sh_pool_destroy(p);
            return NULL;
        }
        for (int32_t i = 0; i < eff.num_threads - 1; i++) {
            if (pthread_create(&p->workers[i], NULL, pool_worker_main, &p->worker_ctxs[i + 1]) != 0) {
                /* Adjust queue worker counts for any workers that failed to spawn */
                for (int32_t rem_w = i + 1; rem_w < eff.num_threads; rem_w++) {
                    int32_t q_id = p->worker_ctxs[rem_w].home_queue;
                    if (q_id >= 0 && q_id < p->num_queues && p->queues[q_id].worker_count > 0) {
                        p->queues[q_id].worker_count--;
                    }
                }
                p->num_threads = i + 1;
                break;
            }
        }
    }

    return p;
}

ShBattlePool *sh_pool_create(int32_t num_threads) {
    ShPoolConfig cfg = {
        .num_threads = num_threads,
        .pin_threads = false,
        .numa_aware = true,
        .spin_iters = SH_POOL_DEFAULT_SPIN
    };
    return sh_pool_create_ex(&cfg);
}

void sh_pool_destroy(ShBattlePool *p) {
    if (!p) return;
    if (p->workers && p->num_threads > 1) {
        pthread_mutex_lock(&p->mu);
        atomic_store_explicit(&p->shutdown, true, memory_order_release);
        pthread_cond_broadcast(&p->cv_work);
        pthread_mutex_unlock(&p->mu);
        for (int32_t i = 0; i < p->num_threads - 1; i++) {
            pthread_join(p->workers[i], NULL);
        }
    }
    free(p->workers);
#ifdef __linux__
    if (p->pin_threads && p->orig_affinity_valid) {
        (void)pthread_setaffinity_np(pthread_self(), sizeof(p->orig_affinity), &p->orig_affinity);
    }
#endif
    free(p->worker_ctxs);
    pthread_cond_destroy(&p->cv_done);
    pthread_cond_destroy(&p->cv_work);
    pthread_mutex_destroy(&p->mu);
    free(p);
}

int32_t sh_pool_threads(const ShBattlePool *p) {
    return p ? p->num_threads : 0;
}

int32_t sh_pool_numa_nodes(const ShBattlePool *p) {
    return p ? p->num_numa_nodes : 0;
}

int32_t sh_pool_worker_node(const ShBattlePool *p, int32_t worker_idx) {
    if (!p || !p->worker_ctxs || worker_idx < 0 || worker_idx >= p->num_threads) return -1;
    return p->worker_ctxs[worker_idx].node_id;
}

/* =========================================================================
 * Lock-Free Fast-Path Dispatch Engine
 * ========================================================================= */

static void dispatch_job(ShBattlePool *p, int32_t count, int32_t chunk) {
    const int32_t num_q = p->num_queues;
    const int32_t total_workers = p->num_threads;

    /* Partition [0, count) into contiguous NUMA-local slices proportional to each queue's workers */
    int32_t assigned_workers = 0;
    int32_t cur_pos = 0;
    for (int32_t q = 0; q < num_q; q++) {
        assigned_workers += p->queues[q].worker_count;
        int32_t next_pos = (q == num_q - 1)
            ? count
            : (int32_t)(((int64_t)count * (int64_t)assigned_workers) / (int64_t)total_workers);
        atomic_store_explicit(&p->queues[q].cursor, cur_pos, memory_order_relaxed);
        p->queues[q].end = next_pos;
        cur_pos = next_pos;
    }

    p->count = count;
    p->chunk = chunk;

    /* Publish new epoch (release orders all job descriptor + queue writes before worker reads) */
    uint64_t new_epoch = atomic_load_explicit(&p->epoch, memory_order_relaxed) + 1u;
    atomic_store_explicit(&p->epoch, new_epoch, memory_order_release);

    /* Lock-free fast path: only acquire mutex & broadcast if at least one worker is asleep */
    atomic_thread_fence(memory_order_seq_cst);
    if (atomic_load_explicit(&p->sleeping_workers, memory_order_relaxed) > 0) {
        pthread_mutex_lock(&p->mu);
        pthread_cond_broadcast(&p->cv_work);
        pthread_mutex_unlock(&p->mu);
    }

    /* Calling thread executes its local shard and steals if needed as worker 0 */
    execute_pool_work(p, &p->worker_ctxs[0]);

    /* Wait for all background workers to publish done_epoch == new_epoch on their private lines */
    int32_t next_check = 1;
    const int32_t spin_iters = p->spin_iters;
    for (int32_t sp = 0; sp <= spin_iters; sp++) {
        while (next_check < total_workers &&
               atomic_load_explicit(&p->worker_ctxs[next_check].done_epoch,
                                    memory_order_acquire) == new_epoch) {
            next_check++;
        }
        if (next_check >= total_workers) return;
        if (sp < spin_iters) SH_CPU_PAUSE();
    }

    /* Slow path: sleep on cv_done until remaining workers finish */
    pthread_mutex_lock(&p->mu);
    atomic_store_explicit(&p->main_sleeping, 1, memory_order_seq_cst);
    for (;;) {
        while (next_check < total_workers &&
               atomic_load_explicit(&p->worker_ctxs[next_check].done_epoch,
                                    memory_order_acquire) == new_epoch) {
            next_check++;
        }
        if (next_check >= total_workers) break;
        pthread_cond_wait(&p->cv_done, &p->mu);
    }
    atomic_store_explicit(&p->main_sleeping, 0, memory_order_relaxed);
    pthread_mutex_unlock(&p->mu);
}

/* =========================================================================
 * Public Batch Dispatch APIs
 * ========================================================================= */

void sh_pool_parallel_for(ShBattlePool *p, int32_t count, int32_t min_chunk,
                          ShPoolRangeFn fn, void *ctx) {
    if (!fn || count <= 0) return;
    if (min_chunk < 1) min_chunk = 1;
    if (!p || p->num_threads <= 1 || count <= min_chunk) {
        fn(ctx, 0, count, 0);
        return;
    }

    int32_t chunk = count / (p->num_threads * 4);
    if (chunk < min_chunk) chunk = min_chunk;

    p->job_kind = SH_JOB_RANGE;
    p->range_fn = fn;
    p->range_ctx = ctx;
    p->battles = NULL;
    p->out_results = NULL;

    dispatch_job(p, count, chunk);
}

static void dispatch_battle_batch(ShBattlePool *p, ShPoolJobKind kind, ShBattle *const *battles,
                                  int32_t count, int32_t ticks, double max_seconds,
                                  ShBattleResult *out_results) {
    if (!battles || count <= 0) return;
    if (!p || p->num_threads <= 1 || count < 2) {
        if (kind == SH_JOB_STEP) {
            for (int32_t i = 0; i < count; i++) {
                if (battles[i] && !battles[i]->finished) sh_battle_advance(battles[i], ticks);
            }
        } else {
            for (int32_t i = 0; i < count; i++) {
                if (!battles[i]) continue;
                ShBattleResult r = sh_battle_run_to_end(battles[i], max_seconds);
                if (out_results) out_results[i] = r;
            }
        }
        return;
    }

    int32_t chunk = count / (p->num_threads * 4);
    if (chunk < 1) chunk = 1;
    if (kind == SH_JOB_STEP && chunk > 32) chunk = 32;
    if (kind == SH_JOB_RUN && chunk > 8) chunk = 8;

    p->job_kind = kind;
    p->battles = battles;
    p->ticks = ticks;
    p->max_seconds = max_seconds;
    p->out_results = out_results;
    p->range_fn = NULL;
    p->range_ctx = NULL;

    dispatch_job(p, count, chunk);
}

void sh_pool_step_batch(ShBattlePool *p, ShBattle *const *battles, int32_t count, int32_t ticks) {
    if (ticks <= 0) return;
    dispatch_battle_batch(p, SH_JOB_STEP, battles, count, ticks, 0.0, NULL);
}

void sh_pool_run_batch(ShBattlePool *p, ShBattle *const *battles, int32_t count,
                       double max_seconds, ShBattleResult *out_results) {
    dispatch_battle_batch(p, SH_JOB_RUN, battles, count, 0, max_seconds, out_results);
}
