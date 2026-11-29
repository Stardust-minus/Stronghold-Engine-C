#ifndef STRONGHOLD_SH_DETMATH_H
#define STRONGHOLD_SH_DETMATH_H

#include "sh_types.h"
#include <math.h>

#if defined(__SSE4_1__)
#  include <smmintrin.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Bit-exact IEEE-754 deterministic math matching server/sim/detmath.js
 * Compiled with -ffp-contract=off -fno-fast-math so x86-64 / ARM64 / WASM32
 * produce identical 64-bit IEEE-754 bit patterns to V8 / SpiderMonkey / JSC. */

SH_API double sh_hypot(double x, double y);
SH_API double sh_round_half_even(double x);
SH_API double sh_powi(double x, int32_t n);
SH_API double sh_sin(double x);
SH_API double sh_cos(double x);
SH_API double sh_atan2(double y, double x);

/* Exact JS Math.round(x) semantics: floor(x + 0.5), with -0.5 <= x < 0 => -0.0 */
SH_API double sh_js_round(double x);
SH_API int32_t sh_js_round_i32(double x);

/* Inline IEEE-754 bit-exact fast paths for hot simulation loops */
static inline double sh_hypot_fast(double x, double y) {
    double ax = fabs(x), ay = fabs(y);
    double m = ax > ay ? ax : ay;
    if (m >= 1e-100 && m <= 1e100) return sqrt(x * x + y * y);
    if (m == 0.0) return 0.0;
    return sh_hypot(x, y);
}

static inline double sh_round_half_even_fast(double x) {
#if defined(__SSE4_1__)
    /* SSE4.1 roundsd with _MM_FROUND_TO_NEAREST_INT is hardware IEEE-754 round-half-to-even */
    __m128d v = _mm_set_sd(x);
    __m128d r = _mm_round_sd(v, v, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC);
    return _mm_cvtsd_f64(r) + 0.0;
#else
    return sh_round_half_even(x);
#endif
}

static inline int32_t sh_round_half_even_i32(double x) {
    return (int32_t)sh_round_half_even_fast(x);
}

static inline int32_t sh_js_round_i32_fast(double x) {
    double f = floor(x);
    return (int32_t)f + ((x - f) >= 0.5 ? 1 : 0);
}

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_DETMATH_H */
