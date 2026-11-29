/* src/core/rl_kernels.c — High-throughput SIMD RL Inference & Batch Simulation Kernels
 * Compiled separately with AVX2/FMA on x86_64 (or portable C11 on WASM/ARM) so SIMD FMA
 * accelerates neural policy inference without touching the bit-exact deterministic battle core. */

#include "stronghold/sh_rl.h"
#include <math.h>
#include <string.h>

#if defined(__AVX2__) && defined(__FMA__)
#  include <immintrin.h>
#  define SH_HAS_AVX2 1
#else
#  define SH_HAS_AVX2 0
#endif

uint32_t sh_rl_cpu_features(void) {
    uint32_t f = 0u;
#if SH_HAS_AVX2
    f |= 3u; /* AVX2 + FMA */
#endif
#if defined(__ARM_NEON) || defined(__aarch64__)
    f |= 4u; /* NEON */
#endif
    return f;
}

#if SH_HAS_AVX2
static inline float hsum256_ps(__m256 v) {
    __m128 lo = _mm256_castps256_ps128(v);
    __m128 hi = _mm256_extractf128_ps(v, 1);
    __m128 s = _mm_add_ps(lo, hi);
    s = _mm_add_ps(s, _mm_movehl_ps(s, s));
    s = _mm_add_ss(s, _mm_shuffle_ps(s, s, 1));
    return _mm_cvtss_f32(s);
}
#endif

/* C[M, N] = A[M, K] @ B[N, K]^T + bias[N] */
void sh_rl_sgemm_nt(const float *a, const float *b, const float *bias,
                    float *c, int32_t M, int32_t N, int32_t K) {
#if SH_HAS_AVX2
    int32_t i = 0;
    for (; i + 1 < M; i += 2) {
        const float *a0 = a + (size_t)i * (size_t)K;
        const float *a1 = a0 + (size_t)K;
        float *c0 = c + (size_t)i * (size_t)N;
        float *c1 = c0 + (size_t)N;
        int32_t j = 0;
        for (; j + 3 < N; j += 4) {
            const float *b0 = b + (size_t)j * (size_t)K;
            const float *b1 = b0 + (size_t)K;
            const float *b2 = b1 + (size_t)K;
            const float *b3 = b2 + (size_t)K;
            __m256 s00 = _mm256_setzero_ps(), s01 = _mm256_setzero_ps();
            __m256 s02 = _mm256_setzero_ps(), s03 = _mm256_setzero_ps();
            __m256 s10 = _mm256_setzero_ps(), s11 = _mm256_setzero_ps();
            __m256 s12 = _mm256_setzero_ps(), s13 = _mm256_setzero_ps();
            int32_t k = 0;
            for (; k + 7 < K; k += 8) {
                __m256 va0 = _mm256_loadu_ps(a0 + k);
                __m256 va1 = _mm256_loadu_ps(a1 + k);
                __m256 vb0 = _mm256_loadu_ps(b0 + k);
                __m256 vb1 = _mm256_loadu_ps(b1 + k);
                __m256 vb2 = _mm256_loadu_ps(b2 + k);
                __m256 vb3 = _mm256_loadu_ps(b3 + k);
                s00 = _mm256_fmadd_ps(va0, vb0, s00);
                s01 = _mm256_fmadd_ps(va0, vb1, s01);
                s02 = _mm256_fmadd_ps(va0, vb2, s02);
                s03 = _mm256_fmadd_ps(va0, vb3, s03);
                s10 = _mm256_fmadd_ps(va1, vb0, s10);
                s11 = _mm256_fmadd_ps(va1, vb1, s11);
                s12 = _mm256_fmadd_ps(va1, vb2, s12);
                s13 = _mm256_fmadd_ps(va1, vb3, s13);
            }
            float r00 = hsum256_ps(s00), r01 = hsum256_ps(s01), r02 = hsum256_ps(s02), r03 = hsum256_ps(s03);
            float r10 = hsum256_ps(s10), r11 = hsum256_ps(s11), r12 = hsum256_ps(s12), r13 = hsum256_ps(s13);
            for (; k < K; k++) {
                float x0 = a0[k], x1 = a1[k];
                r00 += x0 * b0[k]; r01 += x0 * b1[k]; r02 += x0 * b2[k]; r03 += x0 * b3[k];
                r10 += x1 * b0[k]; r11 += x1 * b1[k]; r12 += x1 * b2[k]; r13 += x1 * b3[k];
            }
            if (bias) {
                r00 += bias[j]; r01 += bias[j + 1]; r02 += bias[j + 2]; r03 += bias[j + 3];
                r10 += bias[j]; r11 += bias[j + 1]; r12 += bias[j + 2]; r13 += bias[j + 3];
            }
            c0[j] = r00; c0[j + 1] = r01; c0[j + 2] = r02; c0[j + 3] = r03;
            c1[j] = r10; c1[j + 1] = r11; c1[j + 2] = r12; c1[j + 3] = r13;
        }
        for (; j < N; j++) {
            const float *bj = b + (size_t)j * (size_t)K;
            __m256 s0 = _mm256_setzero_ps(), s1 = _mm256_setzero_ps();
            int32_t k = 0;
            for (; k + 7 < K; k += 8) {
                __m256 vb = _mm256_loadu_ps(bj + k);
                s0 = _mm256_fmadd_ps(_mm256_loadu_ps(a0 + k), vb, s0);
                s1 = _mm256_fmadd_ps(_mm256_loadu_ps(a1 + k), vb, s1);
            }
            float r0 = hsum256_ps(s0), r1 = hsum256_ps(s1);
            for (; k < K; k++) { r0 += a0[k] * bj[k]; r1 += a1[k] * bj[k]; }
            if (bias) { r0 += bias[j]; r1 += bias[j]; }
            c0[j] = r0; c1[j] = r1;
        }
    }
    for (; i < M; i++) {
        const float *ai = a + (size_t)i * (size_t)K;
        float *ci = c + (size_t)i * (size_t)N;
        for (int32_t j = 0; j < N; j++) {
            const float *bj = b + (size_t)j * (size_t)K;
            __m256 s = _mm256_setzero_ps();
            int32_t k = 0;
            for (; k + 7 < K; k += 8) {
                s = _mm256_fmadd_ps(_mm256_loadu_ps(ai + k), _mm256_loadu_ps(bj + k), s);
            }
            float r = hsum256_ps(s);
            for (; k < K; k++) r += ai[k] * bj[k];
            if (bias) r += bias[j];
            ci[j] = r;
        }
    }
#else
    for (int32_t i = 0; i < M; i++) {
        const float *ai = a + (size_t)i * (size_t)K;
        float *ci = c + (size_t)i * (size_t)N;
        for (int32_t j = 0; j < N; j++) {
            const float *bj = b + (size_t)j * (size_t)K;
            float sum = bias ? bias[j] : 0.0f;
            for (int32_t k = 0; k < K; k++) sum += ai[k] * bj[k];
            ci[j] = sum;
        }
    }
#endif
}

void sh_rl_layernorm(const float *x, const float *gamma, const float *beta,
                     float *out, int32_t rows, int32_t dim, float eps) {
    for (int32_t r = 0; r < rows; r++) {
        const float *xr = x + (size_t)r * (size_t)dim;
        float *orow = out + (size_t)r * (size_t)dim;
        double sum = 0.0, sq = 0.0;
        for (int32_t i = 0; i < dim; i++) {
            double v = (double)xr[i];
            sum += v;
            sq += v * v;
        }
        double mean = sum / (double)dim;
        double var = sq / (double)dim - mean * mean;
        if (var < 0.0) var = 0.0;
        float inv = (float)(1.0 / sqrt(var + (double)eps));
        float m = (float)mean;
        for (int32_t i = 0; i < dim; i++) {
            float y = (xr[i] - m) * inv;
            if (gamma) y *= gamma[i];
            if (beta) y += beta[i];
            orow[i] = y;
        }
    }
}

void sh_rl_gelu_inplace(float *x, int32_t n) {
    const float k0 = 0.7978845608f; /* sqrt(2/pi) */
    const float k1 = 0.044715f;
    for (int32_t i = 0; i < n; i++) {
        float v = x[i];
        float u = k0 * (v + k1 * v * v * v);
        x[i] = 0.5f * v * (1.0f + tanhf(u));
    }
}

void sh_rl_mhsa_f32(const float *qkv, const uint8_t *mask, float *out,
                    float *scratch, int32_t T, int32_t H, int32_t D) {
    const int32_t E = H * D;
    const int32_t stride = 3 * E;
    const float scale = 1.0f / sqrtf((float)D);
    for (int32_t h = 0; h < H; h++) {
        const int32_t hoff = h * D;
        for (int32_t i = 0; i < T; i++) {
            const float *qi = qkv + (size_t)i * (size_t)stride + hoff;
            float max_s = -1e30f;
            for (int32_t j = 0; j < T; j++) {
                if (mask && !mask[j]) { scratch[j] = -1e30f; continue; }
                const float *kj = qkv + (size_t)j * (size_t)stride + E + hoff;
                float dot = 0.0f;
                for (int32_t d = 0; d < D; d++) dot += qi[d] * kj[d];
                dot *= scale;
                scratch[j] = dot;
                if (dot > max_s) max_s = dot;
            }
            float denom = 0.0f;
            for (int32_t j = 0; j < T; j++) {
                if (mask && !mask[j]) { scratch[j] = 0.0f; continue; }
                float w = expf(scratch[j] - max_s);
                scratch[j] = w;
                denom += w;
            }
            float inv = denom > 0.0f ? (1.0f / denom) : 0.0f;
            float *oi = out + (size_t)i * (size_t)E + hoff;
            for (int32_t d = 0; d < D; d++) oi[d] = 0.0f;
            for (int32_t j = 0; j < T; j++) {
                float w = scratch[j] * inv;
                if (w == 0.0f) continue;
                const float *vj = qkv + (size_t)j * (size_t)stride + 2 * E + hoff;
                for (int32_t d = 0; d < D; d++) oi[d] += w * vj[d];
            }
        }
    }
}

int64_t sh_rl_step_batch(ShBattle **battles, int32_t count, int32_t max_ticks) {
    int64_t total = 0;
    for (int32_t i = 0; i < count; i++) {
        if (battles[i] && !battles[i]->finished) {
            total += (int64_t)sh_battle_advance(battles[i], max_ticks);
        }
    }
    return total;
}
