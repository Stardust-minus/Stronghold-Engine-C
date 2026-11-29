/* src/core/sync_hash.c — Bit-exact Murmur3 state digest (port of server/sim/syncHash.js) */

#include "stronghold/sh_sim.h"
#include <math.h>
#include <string.h>

static inline uint32_t mix_u32(uint32_t h, uint32_t w) {
    uint32_t k = (uint32_t)(w * 0xcc9e2d51u);
    k = (k << 15) | (k >> 17);
    k = (uint32_t)(k * 0x1b873593u);
    uint32_t x = h ^ k;
    return (uint32_t)(((x << 13) | (x >> 19)) * 5u + 0xe6546b64u);
}

static inline uint32_t mix_f64(uint32_t h, double v) {
    if (isnan(v)) return mix_u32(mix_u32(h, 0x7ff80000u), 1u);
    double z = (v == 0.0) ? 0.0 : v;
    uint64_t bits;
    memcpy(&bits, &z, sizeof(bits));
    /* Little-endian word order matches JS Uint32Array(Float64Array.buffer): U32[0] = low, U32[1] = high */
    uint32_t lo = (uint32_t)(bits & UINT64_C(0xffffffff));
    uint32_t hi = (uint32_t)(bits >> 32);
    return mix_u32(mix_u32(h, lo), hi);
}

bool sh_is_sync_tick(const ShBattle *b) {
    if (!b) return false;
    return b->finished || (b->tick_count > 0 && (b->tick_count % SH_SYNC_TICKS) == 0);
}

uint32_t sh_state_hash(const ShBattle *b) {
    uint32_t h = 0x5d1c7a11u;
    h = mix_u32(h, (uint32_t)b->tick_count);
    h = mix_u32(h, b->finished ? 1u : 0u);
    h = mix_u32(h, b->rng.state);
    h = mix_u32(h, (uint32_t)b->killed);
    h = mix_u32(h, (uint32_t)b->total);
    h = mix_u32(h, (uint32_t)b->leaked_count);
    h = mix_u32(h, (uint32_t)b->unit_count);
    for (int32_t i = 0; i < b->unit_count; i++) {
        const ShUnit *u = &b->units[i];
        h = mix_u32(h, (uint32_t)u->id);
        uint32_t flags = (u->alive ? 1u : 0u) | (u->deployed ? 2u : 0u) |
                         (u->hidden ? 4u : 0u) | (u->removed ? 8u : 0u);
        h = mix_u32(h, flags);
        h = mix_f64(h, u->hp);
        h = mix_f64(h, u->x);
        h = mix_f64(h, u->y);
        double sp = (u->has_skill && u->ally_idx >= 0 && b->ally_ranges) ? b->ally_ranges[u->ally_idx].skill.sp : 0.0;
        h = mix_f64(h, sp);
    }
    h ^= h >> 16;
    h = (uint32_t)(h * 0x85ebca6bu);
    h ^= h >> 13;
    h = (uint32_t)(h * 0xc2b2ae35u);
    h ^= h >> 16;
    return h;
}
