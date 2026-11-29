#ifndef STRONGHOLD_SH_RL_H
#define STRONGHOLD_SH_RL_H

#include "sh_types.h"
#include "sh_sim.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * RL Inference & Vectorized Simulation Acceleration Kernels (Pure C11 + SIMD)
 * Callable directly from BOTH Node.js N-API (.node) and Python ctypes (.so)
 * ========================================================================= */

/* C[M, N] = A[M, K] @ B[N, K]^T + bias[N] (bias may be NULL) */
SH_API void sh_rl_sgemm_nt(const float *a, const float *b, const float *bias,
                           float *c, int32_t M, int32_t N, int32_t K);

/* Row-wise LayerNorm: out = (x - mean) / sqrt(var + eps) * gamma + beta */
SH_API void sh_rl_layernorm(const float *x, const float *gamma, const float *beta,
                            float *out, int32_t rows, int32_t dim, float eps);

/* Tanh-approx GELU (matches PyTorch gelu(approximate='tanh') / infer5.mjs) */
SH_API void sh_rl_gelu_inplace(float *x, int32_t n);

/* Multi-head scaled dot-product self-attention for T tokens, H heads, head_dim D
 * qkv: [T, 3 * H * D], mask: optional [T] (0 = masked, nonzero = valid), out: [T, H * D] */
SH_API void sh_rl_mhsa_f32(const float *qkv, const uint8_t *mask, float *out,
                           float *scratch, int32_t T, int32_t H, int32_t D);

/* Batch-advance N independent ShBattle instances by up to max_ticks each.
 * Returns total ticks executed across all battles. */
SH_API int64_t sh_rl_step_batch(ShBattle **battles, int32_t count, int32_t max_ticks);

/* CPU feature query: bit 0 = AVX2, bit 1 = FMA, bit 2 = NEON */
SH_API uint32_t sh_rl_cpu_features(void);

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_RL_H */
