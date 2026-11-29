/* src/core/rng.c — Bit-exact Mulberry32 PRNG (port of server/sim/rng.js) */

#include "stronghold/sh_rng.h"
#include <math.h>

void sh_rng_init(ShRng *rng, uint32_t seed) {
    rng->state = seed ? seed : 0x9e3779b9u;
}

void sh_rng_from_state(ShRng *rng, uint32_t state) {
    rng->state = state;
}

double sh_rng_next(ShRng *rng) {
    uint32_t s = rng->state + 0x6d2b79f5u;
    rng->state = s;
    uint32_t t = s;
    t = (uint32_t)((t ^ (t >> 15)) * (t | 1u));
    t ^= t + (uint32_t)((t ^ (t >> 7)) * (t | 61u));
    return (double)(t ^ (t >> 14)) / 4294967296.0;
}

int32_t sh_rng_int(ShRng *rng, int32_t n) {
    double r = sh_rng_next(rng);
    if (n <= 0) return 0;
    return (int32_t)floor(r * (double)n);
}

double sh_rng_range(ShRng *rng, double a, double b) {
    return a + sh_rng_next(rng) * (b - a);
}

bool sh_rng_chance(ShRng *rng, double p) {
    return sh_rng_next(rng) < p;
}

void sh_rng_shuffle_i32(ShRng *rng, int32_t *arr, int32_t len) {
    for (int32_t i = len - 1; i > 0; i--) {
        int32_t j = (int32_t)floor(sh_rng_next(rng) * (double)(i + 1));
        int32_t tmp = arr[i];
        arr[i] = arr[j];
        arr[j] = tmp;
    }
}

uint32_t sh_rng_derive_seed(uint32_t seed, const char *salt, size_t salt_len) {
    uint32_t h = seed ^ 0x85ebca6bu;
    for (size_t i = 0; i < salt_len; i++) {
        h = (uint32_t)((h ^ (uint32_t)(uint8_t)salt[i]) * 0x9e3779b1u);
        h ^= h >> 13;
    }
    return h;
}
