#ifndef STRONGHOLD_SH_DETMATH_H
#define STRONGHOLD_SH_DETMATH_H

#include "sh_types.h"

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

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_DETMATH_H */
