/* src/core/pool.c — Persistent multi-threaded battle batch scheduler
 * Designed for 3,000+ concurrent online matches & 1,000+ bot/RL rollouts on multi-core servers */

#define _POSIX_C_SOURCE 200809L
#include "stronghold/sh_pool.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#define SH_CPU_PAUSE() _mm_pause()
#else
#define SH_CPU_PAUSE() ((void)0)
#endif

typedef enum ShPoolJobKind {
    SH_JOB_NONE = 0,
    SH_JOB_STEP = 1,
    SH_JOB_RUN  = 2
} ShPoolJobKind;

struct ShBattlePool {
    int32_t num_threads;
    pthread_t *workers;

    pthread_mutex_t mu;
    pthread_cond_t cv_work;
    pthread_cond_t cv_done;

    _Atomic uint64_t epoch;
    _Atomic int32_t next_idx;
    _Atomic int32_t active_workers;
    _Atomic bool shutdown;

    /* Current batch parameters (immutable while epoch > 0 and active_workers > 0) */
    ShPoolJobKind job_kind;
    ShBattle *const *battles;
    int32_t count;
    int32_t chunk;
    int32_t ticks;
    double max_seconds;
    ShBattleResult *out_results;
};

static void execute_pool_work(ShBattlePool *p) {
    const int32_t n = p->count;
    const int32_t chunk = p->chunk;
    const ShPoolJobKind kind = p->job_kind;
    ShBattle *const *battles = p->battles;
    const int32_t ticks = p->ticks;
    const double max_s = p->max_seconds;
    ShBattleResult *out = p->out_results;

    for (;;) {
        int32_t s = atomic_fetch_add_explicit(&p->next_idx, chunk, memory_order_relaxed);
        if (s >= n) break;
        int32_t e = s + chunk;
        if (e > n) e = n;
        if (kind == SH_JOB_STEP) {
            for (int32_t i = s; i < e; i++) {
                ShBattle *b = battles[i];
                if (b && !b->finished) sh_battle_advance(b, ticks);
            }
        } else if (kind == SH_JOB_RUN) {
            for (int32_t i = s; i < e; i++) {
                ShBattle *b = battles[i];
                if (!b) continue;
                ShBattleResult r = sh_battle_run_to_end(b, max_s);
                if (out) out[i] = r;
            }
        }
    }
}

static void *pool_worker_main(void *arg) {
    ShBattlePool *p = (ShBattlePool *)arg;
    uint64_t seen_epoch = 0;

    for (;;) {
        /* Short adaptive spin for low-latency 30 Hz online stepping before sleeping on condvar */
        uint64_t cur = atomic_load_explicit(&p->epoch, memory_order_acquire);
        if (cur == seen_epoch) {
            for (int32_t sp = 0; sp < 1024; sp++) {
                SH_CPU_PAUSE();
                cur = atomic_load_explicit(&p->epoch, memory_order_acquire);
                if (cur != seen_epoch || atomic_load_explicit(&p->shutdown, memory_order_relaxed)) break;
            }
        }
        if (cur == seen_epoch) {
            pthread_mutex_lock(&p->mu);
            while ((cur = atomic_load_explicit(&p->epoch, memory_order_acquire)) == seen_epoch &&
                   !atomic_load_explicit(&p->shutdown, memory_order_relaxed)) {
                pthread_cond_wait(&p->cv_work, &p->mu);
            }
            pthread_mutex_unlock(&p->mu);
        }
        if (atomic_load_explicit(&p->shutdown, memory_order_acquire)) break;
        seen_epoch = cur;

        execute_pool_work(p);

        if (atomic_fetch_sub_explicit(&p->active_workers, 1, memory_order_acq_rel) == 1) {
            pthread_mutex_lock(&p->mu);
            pthread_cond_signal(&p->cv_done);
            pthread_mutex_unlock(&p->mu);
        }
    }
    return NULL;
}

ShBattlePool *sh_pool_create(int32_t num_threads) {
    if (num_threads < 1) num_threads = 1;
    if (num_threads > 256) num_threads = 256;

    ShBattlePool *p = (ShBattlePool *)calloc(1, sizeof(ShBattlePool));
    if (!p) return NULL;
    p->num_threads = num_threads;
    pthread_mutex_init(&p->mu, NULL);
    pthread_cond_init(&p->cv_work, NULL);
    pthread_cond_init(&p->cv_done, NULL);
    atomic_init(&p->epoch, 0u);
    atomic_init(&p->next_idx, 0);
    atomic_init(&p->active_workers, 0);
    atomic_init(&p->shutdown, false);

    if (num_threads > 1) {
        p->workers = (pthread_t *)calloc((size_t)(num_threads - 1), sizeof(pthread_t));
        if (!p->workers) {
            sh_pool_destroy(p);
            return NULL;
        }
        for (int32_t i = 0; i < num_threads - 1; i++) {
            if (pthread_create(&p->workers[i], NULL, pool_worker_main, p) != 0) {
                p->num_threads = i + 1;
                break;
            }
        }
    }
    return p;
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
        free(p->workers);
    }
    pthread_cond_destroy(&p->cv_done);
    pthread_cond_destroy(&p->cv_work);
    pthread_mutex_destroy(&p->mu);
    free(p);
}

int32_t sh_pool_threads(const ShBattlePool *p) {
    return p ? p->num_threads : 0;
}

static void dispatch_batch(ShBattlePool *p, ShPoolJobKind kind, ShBattle *const *battles,
                           int32_t count, int32_t ticks, double max_seconds, ShBattleResult *out_results) {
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
    p->count = count;
    p->chunk = chunk;
    p->ticks = ticks;
    p->max_seconds = max_seconds;
    p->out_results = out_results;

    atomic_store_explicit(&p->next_idx, 0, memory_order_relaxed);
    atomic_store_explicit(&p->active_workers, p->num_threads - 1, memory_order_relaxed);

    pthread_mutex_lock(&p->mu);
    atomic_fetch_add_explicit(&p->epoch, 1u, memory_order_release);
    pthread_cond_broadcast(&p->cv_work);
    pthread_mutex_unlock(&p->mu);

    /* Calling thread also executes chunks as worker 0 */
    execute_pool_work(p);

    /* Wait for background workers */
    if (atomic_load_explicit(&p->active_workers, memory_order_acquire) > 0) {
        for (int32_t sp = 0; sp < 1024; sp++) {
            SH_CPU_PAUSE();
            if (atomic_load_explicit(&p->active_workers, memory_order_acquire) == 0) return;
        }
        pthread_mutex_lock(&p->mu);
        while (atomic_load_explicit(&p->active_workers, memory_order_acquire) > 0) {
            pthread_cond_wait(&p->cv_done, &p->mu);
        }
        pthread_mutex_unlock(&p->mu);
    }
}

void sh_pool_step_batch(ShBattlePool *p, ShBattle *const *battles, int32_t count, int32_t ticks) {
    if (ticks <= 0) return;
    dispatch_batch(p, SH_JOB_STEP, battles, count, ticks, 0.0, NULL);
}

void sh_pool_run_batch(ShBattlePool *p, ShBattle *const *battles, int32_t count,
                       double max_seconds, ShBattleResult *out_results) {
    dispatch_batch(p, SH_JOB_RUN, battles, count, 0, max_seconds, out_results);
}
