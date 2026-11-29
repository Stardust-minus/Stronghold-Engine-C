#ifndef STRONGHOLD_SH_POOL_H
#define STRONGHOLD_SH_POOL_H

#include "sh_sim.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SH_MAX_NUMA_NODES 8

typedef struct ShBattlePool ShBattlePool;

/* Configuration for NUMA-aware, cache-line-padded, work-stealing thread pool. */
typedef struct ShPoolConfig {
    int32_t num_threads; /* Total worker count including caller thread 0 (<=0 -> 1, max 256) */
    bool pin_threads;    /* Pin workers to allowed CPUs, preferring distinct physical cores & NUMA spread */
    bool numa_aware;     /* Shard batches into per-NUMA-node slices with local-first work stealing */
    int32_t spin_iters;  /* Adaptive spin count before condvar sleep (<0 -> default 1024, 0 -> sleep immediately) */
} ShPoolConfig;

/* Range callback executed by workers during sh_pool_parallel_for: processes [start, end). */
typedef void (*ShPoolRangeFn)(void *ctx, int32_t start, int32_t end, int32_t worker_idx);

/* Persistent pthread worker pool for high-throughput concurrent battles (3,000+ online matches / RL VecEnv).
 * Each worker maintains its own L1-hot _Thread_local ShTickWorkspace with zero locking during ticks. */
SH_API ShBattlePool *sh_pool_create(int32_t num_threads);
SH_API ShBattlePool *sh_pool_create_ex(const ShPoolConfig *cfg);
SH_API void sh_pool_destroy(ShBattlePool *pool);
SH_API int32_t sh_pool_threads(const ShBattlePool *pool);

/* NUMA topology inspection: number of active NUMA nodes (1..SH_MAX_NUMA_NODES) and worker's assigned node. */
SH_API int32_t sh_pool_numa_nodes(const ShBattlePool *pool);
SH_API int32_t sh_pool_worker_node(const ShBattlePool *pool, int32_t worker_idx);

/* Generic parallel range dispatch over [0, count) using the pool's NUMA-local work-stealing queues. */
SH_API void sh_pool_parallel_for(ShBattlePool *pool, int32_t count, int32_t min_chunk,
                                 ShPoolRangeFn fn, void *ctx);

/* Advance `count` independent battles by `ticks` ticks in parallel across the pool. */
SH_API void sh_pool_step_batch(ShBattlePool *pool, ShBattle *const *battles, int32_t count, int32_t ticks);

/* Run `count` independent battles to completion (up to `max_seconds`) in parallel.
 * If `out_results` is non-NULL, stores each battle's ShBattleResult at `out_results[i]`. */
SH_API void sh_pool_run_batch(ShBattlePool *pool, ShBattle *const *battles, int32_t count,
                              double max_seconds, ShBattleResult *out_results);

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_POOL_H */
