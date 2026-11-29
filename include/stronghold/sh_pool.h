#ifndef STRONGHOLD_SH_POOL_H
#define STRONGHOLD_SH_POOL_H

#include "sh_sim.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ShBattlePool ShBattlePool;

/* Persistent pthread worker pool for high-throughput concurrent battles (3,000+ online matches / RL VecEnv).
 * Each worker maintains its own L1-hot _Thread_local ShTickWorkspace with zero locking during ticks. */
SH_API ShBattlePool *sh_pool_create(int32_t num_threads);
SH_API void sh_pool_destroy(ShBattlePool *pool);
SH_API int32_t sh_pool_threads(const ShBattlePool *pool);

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
