/* src/core/hooks.c — Priority Hook Bus & Deterministic Timer Scheduler
 * (exact port of server/sim/battle/hooks.js and deploy.js _releaseRemoved) */

#include "stronghold/sh_hooks.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(SH_HOOK_COUNT <= 64, "ShHookBus active_mask requires SH_HOOK_COUNT <= 64");

void sh_hooks_init(ShHookBus *bus) {
    if (!bus) return;
    memset(bus, 0, sizeof(*bus));
    bus->entry_free_head = -1;
}

void sh_hooks_destroy(ShHookBus *bus) {
    if (!bus) return;
    free(bus->entries);
    for (int32_t i = 0; i < SH_HOOK_COUNT; i++) {
        free(bus->lists[i].indices);
    }
    for (int32_t d = 0; d < SH_MAX_HOOK_DEPTH; d++) {
        free(bus->emit_bufs[d].items);
        free(bus->due_bufs[d].items);
    }
    free(bus->scheds);
    memset(bus, 0, sizeof(*bus));
    bus->entry_free_head = -1;
}

void sh_hooks_reset(ShHookBus *bus) {
    if (!bus) return;
    bus->active_mask = 0u;
    bus->next_handle_id = 0u;
    bus->next_hook_seq = 0u;
    bus->entry_count = 0;
    bus->entry_free_head = -1;
    for (int32_t i = 0; i < SH_HOOK_COUNT; i++) {
        bus->lists[i].count = 0;
        bus->emit_counts[i] = 0u;
    }
    bus->emit_depth = 0;
    bus->depth_overflows = 0u;
    bus->next_sched_id = 0u;
    bus->next_sched_seq = 0u;
    bus->sched_count = 0;
    bus->run_depth = 0;
}

static int32_t alloc_hook_entry(ShHookBus *bus) {
    if (bus->entry_free_head >= 0) {
        int32_t idx = bus->entry_free_head;
        bus->entry_free_head = bus->entries[idx].next_free;
        return idx;
    }
    if (bus->entry_count >= bus->entry_cap) {
        int32_t ncap = bus->entry_cap ? bus->entry_cap * 2 : 16;
        ShHookEntry *ne = (ShHookEntry *)realloc(bus->entries, (size_t)ncap * sizeof(ShHookEntry));
        if (!ne) return -1;
        bus->entries = ne;
        bus->entry_cap = ncap;
    }
    return bus->entry_count++;
}

static inline void free_hook_entry(ShHookBus *bus, int32_t idx) {
    ShHookEntry *e = &bus->entries[idx];
    e->removed = true;
    e->fn = NULL;
    e->user_ctx = NULL;
    e->next_free = bus->entry_free_head;
    bus->entry_free_head = idx;
}

uint32_t sh_hooks_on(ShHookBus *bus, ShHookEvent ev, ShHookFn fn, void *user_ctx,
                     int32_t priority, int32_t owner_slot, bool once) {
    if (!bus || !fn || (unsigned int)ev >= (unsigned int)SH_HOOK_COUNT) return 0u;

    int32_t pool_idx = alloc_hook_entry(bus);
    if (pool_idx < 0) return 0u;

    ShHookList *list = &bus->lists[ev];
    if (list->count >= list->cap) {
        int32_t ncap = list->cap ? list->cap * 2 : 4;
        int32_t *ni = (int32_t *)realloc(list->indices, (size_t)ncap * sizeof(int32_t));
        if (!ni) {
            free_hook_entry(bus, pool_idx);
            return 0u;
        }
        list->indices = ni;
        list->cap = ncap;
    }

    uint32_t hid = ++bus->next_handle_id;
    if (hid == 0u) hid = ++bus->next_handle_id;
    uint64_t seq = ++bus->next_hook_seq;

    ShHookEntry *e = &bus->entries[pool_idx];
    e->handle_id = hid;
    e->seq = seq;
    e->priority = priority;
    e->owner_slot = owner_slot;
    e->next_free = -1;
    e->event = ev;
    e->once = once;
    e->removed = false;
    e->fn = fn;
    e->user_ctx = user_ctx;

    /* Insert descending by priority, FIFO (ascending seq) on equal priority */
    int32_t pos = list->count;
    while (pos > 0 && bus->entries[list->indices[pos - 1]].priority < priority) {
        pos--;
    }
    if (pos < list->count) {
        memmove(&list->indices[pos + 1], &list->indices[pos],
                (size_t)(list->count - pos) * sizeof(int32_t));
    }
    list->indices[pos] = pool_idx;
    list->count++;
    bus->active_mask |= (UINT64_C(1) << (unsigned int)ev);
    return hid;
}

bool sh_hooks_off(ShHookBus *bus, uint32_t handle_id) {
    if (!bus || handle_id == 0u || bus->entry_count <= 0) return false;

    int32_t pool_idx = -1;
    for (int32_t i = 0; i < bus->entry_count; i++) {
        const ShHookEntry *e = &bus->entries[i];
        if (!e->removed && e->handle_id == handle_id) {
            pool_idx = i;
            break;
        }
    }
    if (pool_idx < 0) return false;

    ShHookEvent ev = bus->entries[pool_idx].event;
    ShHookList *list = &bus->lists[ev];
    for (int32_t i = 0; i < list->count; i++) {
        if (list->indices[i] == pool_idx) {
            if (i < list->count - 1) {
                memmove(&list->indices[i], &list->indices[i + 1],
                        (size_t)(list->count - 1 - i) * sizeof(int32_t));
            }
            list->count--;
            break;
        }
    }
    if (list->count == 0) {
        bus->active_mask &= ~(UINT64_C(1) << (unsigned int)ev);
    }
    free_hook_entry(bus, pool_idx);
    return true;
}

static void remove_hooks_by_owner(ShHookBus *bus, int32_t owner_slot) {
    uint64_t mask = bus->active_mask;
    while (mask != 0u) {
        unsigned int ev = (unsigned int)__builtin_ctzll(mask);
        mask &= mask - 1u;
        ShHookList *list = &bus->lists[ev];
        int32_t w = 0;
        for (int32_t i = 0; i < list->count; i++) {
            int32_t idx = list->indices[i];
            if (bus->entries[idx].owner_slot == owner_slot) {
                free_hook_entry(bus, idx);
            } else {
                list->indices[w++] = idx;
            }
        }
        list->count = w;
        if (w == 0) {
            bus->active_mask &= ~(UINT64_C(1) << ev);
        }
    }
}

void sh_hooks_off_owner(ShHookBus *bus, int32_t owner_slot) {
    if (!bus || owner_slot < 0) return;
    remove_hooks_by_owner(bus, owner_slot);
    for (int32_t i = 0; i < bus->sched_count; i++) {
        if (bus->scheds[i].owner_slot == owner_slot) {
            bus->scheds[i].cancelled = true;
        }
    }
}

void sh_hooks_release_removed(ShHookBus *bus, int32_t owner_slot) {
    if (!bus || owner_slot < 0) return;
    remove_hooks_by_owner(bus, owner_slot);
    /* Only cancel periodic (interval > 0) timers; preserve one-shot after timers */
    for (int32_t i = 0; i < bus->sched_count; i++) {
        if (bus->scheds[i].interval > 0.0 && bus->scheds[i].owner_slot == owner_slot) {
            bus->scheds[i].cancelled = true;
        }
    }
}

void sh_hooks_emit(ShHookBus *bus, ShBattle *b, ShHookEvent ev, ShHookCtx *ctx) {
    if (!bus || (unsigned int)ev >= (unsigned int)SH_HOOK_COUNT) return;

    if (!sh_hooks_has(bus, ev)) {
        bus->emit_counts[ev]++;
        return;
    }
    if (bus->emit_depth >= SH_MAX_HOOK_DEPTH) {
        bus->depth_overflows++;
        return;
    }

    bus->emit_counts[ev]++;
    int32_t d = bus->emit_depth++;
    ShHookList *list = &bus->lists[ev];
    int32_t n = list->count;

    /* Single-listener fast path (zero snapshot copy) */
    if (n == 1) {
        int32_t idx = list->indices[0];
        ShHookEntry *e = &bus->entries[idx];
        if (!e->removed) {
            uint32_t hid = e->handle_id;
            ShHookFn fn = e->fn;
            void *uctx = e->user_ctx;
            bool once = e->once;
            fn(b, ctx, uctx);
            if (once) sh_hooks_off(bus, hid);
        }
        bus->emit_depth--;
        return;
    }

    /* Multi-listener per-depth snapshot buffer (safe across mid-emit add/remove/realloc) */
    ShHookSnapBuf *sbuf = &bus->emit_bufs[d];
    if (n > sbuf->cap) {
        int32_t ncap = sbuf->cap ? sbuf->cap * 2 : 8;
        while (ncap < n) ncap *= 2;
        ShHookSnap *ns = (ShHookSnap *)realloc(sbuf->items, (size_t)ncap * sizeof(ShHookSnap));
        if (!ns) {
            bus->emit_depth--;
            return;
        }
        sbuf->items = ns;
        sbuf->cap = ncap;
    }
    for (int32_t i = 0; i < n; i++) {
        int32_t idx = list->indices[i];
        sbuf->items[i].pool_idx = idx;
        sbuf->items[i].handle_id = bus->entries[idx].handle_id;
    }

    for (int32_t i = 0; i < n; i++) {
        ShHookSnap snap = sbuf->items[i];
        if (snap.pool_idx < 0 || snap.pool_idx >= bus->entry_count) continue;
        ShHookEntry *e = &bus->entries[snap.pool_idx];
        if (e->removed || e->handle_id != snap.handle_id) continue;
        uint32_t hid = e->handle_id;
        ShHookFn fn = e->fn;
        void *uctx = e->user_ctx;
        bool once = e->once;
        fn(b, ctx, uctx);
        if (once) sh_hooks_off(bus, hid);
        if (ctx && ctx->stop_propagation) break;
    }

    bus->emit_depth--;
}

/* =========================================================================
 * Deterministic Timer Scheduler
 * ========================================================================= */

static ShSchedEntry *push_sched(ShHookBus *bus) {
    if (bus->sched_count >= bus->sched_cap) {
        int32_t ncap = bus->sched_cap ? bus->sched_cap * 2 : 16;
        ShSchedEntry *ns = (ShSchedEntry *)realloc(bus->scheds, (size_t)ncap * sizeof(ShSchedEntry));
        if (!ns) return NULL;
        bus->scheds = ns;
        bus->sched_cap = ncap;
    }
    return &bus->scheds[bus->sched_count++];
}

static ShSchedEntry *find_sched_by_id(ShHookBus *bus, uint32_t sched_id) {
    for (int32_t i = 0; i < bus->sched_count; i++) {
        if (bus->scheds[i].id == sched_id) return &bus->scheds[i];
    }
    return NULL;
}

static void compact_scheds(ShHookBus *bus) {
    int32_t m = 0;
    for (int32_t i = 0; i < bus->sched_count; i++) {
        if (!bus->scheds[i].cancelled) {
            if (m != i) bus->scheds[m] = bus->scheds[i];
            m++;
        }
    }
    bus->sched_count = m;
}

static inline bool due_less(const ShSchedDue *a, const ShSchedDue *b) {
    if (a->due < b->due) return true;
    if (a->due > b->due) return false;
    return a->seq < b->seq;
}

static void sort_due(ShSchedDue *arr, int32_t n) {
    /* Deterministic O(n log n) heapsort on total order (due ASC, seq ASC) */
    if (n <= 1) return;
    if (n <= 24) {
        for (int32_t i = 1; i < n; i++) {
            ShSchedDue key = arr[i];
            int32_t j = i - 1;
            while (j >= 0 && due_less(&key, &arr[j])) {
                arr[j + 1] = arr[j];
                j--;
            }
            arr[j + 1] = key;
        }
        return;
    }
    for (int32_t start = (n - 2) / 2; start >= 0; start--) {
        int32_t root = start;
        while (root * 2 + 1 < n) {
            int32_t child = root * 2 + 1;
            if (child + 1 < n && due_less(&arr[child], &arr[child + 1])) child++;
            if (due_less(&arr[root], &arr[child])) {
                ShSchedDue tmp = arr[root];
                arr[root] = arr[child];
                arr[child] = tmp;
                root = child;
            } else {
                break;
            }
        }
    }
    for (int32_t end = n - 1; end > 0; end--) {
        ShSchedDue tmp = arr[end];
        arr[end] = arr[0];
        arr[0] = tmp;
        int32_t root = 0;
        while (root * 2 + 1 < end) {
            int32_t child = root * 2 + 1;
            if (child + 1 < end && due_less(&arr[child], &arr[child + 1])) child++;
            if (due_less(&arr[root], &arr[child])) {
                ShSchedDue t2 = arr[root];
                arr[root] = arr[child];
                arr[child] = t2;
                root = child;
            } else {
                break;
            }
        }
    }
}

uint32_t sh_sched_after(ShHookBus *bus, double now, double delay, ShSchedFn fn,
                        void *user_ctx, int32_t owner_slot, bool holds_battle) {
    if (!bus || !fn) return 0u;
    ShSchedEntry *s = push_sched(bus);
    if (!s) return 0u;

    uint32_t sid = ++bus->next_sched_id;
    if (sid == 0u) sid = ++bus->next_sched_id;
    double d = (isfinite(delay) && delay > 0.0) ? delay : 0.0;

    s->id = sid;
    s->seq = ++bus->next_sched_seq;
    s->due = now + d;
    s->interval = 0.0;
    s->owner_slot = owner_slot;
    s->count = 0;
    s->cancelled = false;
    s->holds_battle = holds_battle;
    s->fn = fn;
    s->user_ctx = user_ctx;
    return sid;
}

uint32_t sh_sched_every(ShHookBus *bus, double now, double interval, ShSchedFn fn,
                        void *user_ctx, int32_t owner_slot, bool immediate) {
    if (!bus || !fn) return 0u;
    ShSchedEntry *s = push_sched(bus);
    if (!s) return 0u;

    uint32_t sid = ++bus->next_sched_id;
    if (sid == 0u) sid = ++bus->next_sched_id;
    double iv = (isfinite(interval) && interval > SH_TICK) ? interval : SH_TICK;

    s->id = sid;
    s->seq = ++bus->next_sched_seq;
    s->due = now + (immediate ? 0.0 : iv);
    s->interval = iv;
    s->owner_slot = owner_slot;
    s->count = 0;
    s->cancelled = false;
    s->holds_battle = false;
    s->fn = fn;
    s->user_ctx = user_ctx;
    return sid;
}

bool sh_sched_cancel(ShHookBus *bus, uint32_t sched_id) {
    if (!bus || sched_id == 0u) return false;
    ShSchedEntry *s = find_sched_by_id(bus, sched_id);
    if (!s || s->cancelled) return false;
    s->cancelled = true;
    return true;
}

bool sh_sched_holds_battle(const ShHookBus *bus) {
    if (!bus) return false;
    for (int32_t i = 0; i < bus->sched_count; i++) {
        if (!bus->scheds[i].cancelled && bus->scheds[i].holds_battle) return true;
    }
    return false;
}

void sh_sched_run(ShHookBus *bus, ShBattle *b, double now) {
    if (!bus || bus->sched_count <= 0) return;
    if (bus->run_depth >= SH_MAX_HOOK_DEPTH) {
        bus->depth_overflows++;
        return;
    }

    int32_t rd = bus->run_depth++;
    double limit = now + 1e-9;

    ShSchedDueBuf *dbuf = &bus->due_bufs[rd];
    int32_t due_n = 0;
    int32_t cancelled_n = 0;

    for (int32_t i = 0; i < bus->sched_count; i++) {
        const ShSchedEntry *s = &bus->scheds[i];
        if (s->cancelled) {
            cancelled_n++;
            continue;
        }
        if (s->due <= limit) {
            if (due_n >= dbuf->cap) {
                int32_t ncap = dbuf->cap ? dbuf->cap * 2 : 16;
                ShSchedDue *nd = (ShSchedDue *)realloc(dbuf->items, (size_t)ncap * sizeof(ShSchedDue));
                if (!nd) {
                    bus->run_depth--;
                    return;
                }
                dbuf->items = nd;
                dbuf->cap = ncap;
            }
            dbuf->items[due_n].id = s->id;
            dbuf->items[due_n].due = s->due;
            dbuf->items[due_n].seq = s->seq;
            due_n++;
        }
    }

    if (due_n == 0) {
        if (cancelled_n > 0) compact_scheds(bus);
        bus->run_depth--;
        return;
    }

    sort_due(dbuf->items, due_n);

    for (int32_t i = 0; i < due_n; i++) {
        uint32_t sid = dbuf->items[i].id;
        ShSchedEntry *s = find_sched_by_id(bus, sid);
        if (!s || s->cancelled) continue;

        if (s->interval > 0.0) {
            int32_t fires = 0;
            while (s && !s->cancelled && s->due <= limit && fires++ < SH_SCHED_MAX_CATCHUP) {
                s->count++;
                ShSchedFn fn = s->fn;
                void *uctx = s->user_ctx;
                int32_t cnt = s->count;
                if (bus->emit_depth >= SH_MAX_HOOK_DEPTH) {
                    bus->depth_overflows++;
                } else {
                    bus->emit_depth++;
                    fn(b, sid, cnt, uctx);
                    bus->emit_depth--;
                }
                s = find_sched_by_id(bus, sid);
                if (!s) break;
                s->due += s->interval;
            }
            if (s && !s->cancelled && s->due <= limit) {
                s->due = now + s->interval;
            }
        } else {
            s->cancelled = true;
            ShSchedFn fn = s->fn;
            void *uctx = s->user_ctx;
            if (bus->emit_depth >= SH_MAX_HOOK_DEPTH) {
                bus->depth_overflows++;
            } else {
                bus->emit_depth++;
                fn(b, sid, 1, uctx);
                bus->emit_depth--;
            }
        }
    }

    compact_scheds(bus);
    bus->run_depth--;
}
