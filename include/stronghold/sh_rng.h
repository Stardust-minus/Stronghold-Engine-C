#ifndef STRONGHOLD_SH_RNG_H
#define STRONGHOLD_SH_RNG_H

#include "sh_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Bit-exact Mulberry32 PRNG matching server/sim/rng.js */

typedef struct ShRng {
    uint32_t state;
} ShRng;

SH_API void sh_rng_init(ShRng *rng, uint32_t seed);
SH_API void sh_rng_from_state(ShRng *rng, uint32_t state);
SH_API double sh_rng_next(ShRng *rng);
SH_API int32_t sh_rng_int(ShRng *rng, int32_t n);
SH_API double sh_rng_range(ShRng *rng, double a, double b);
SH_API bool sh_rng_chance(ShRng *rng, double p);
SH_API void sh_rng_shuffle_i32(ShRng *rng, int32_t *arr, int32_t len);
SH_API uint32_t sh_rng_derive_seed(uint32_t seed, const char *salt, size_t salt_len);

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_RNG_H */
