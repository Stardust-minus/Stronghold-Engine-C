/* src/core/rl_kernels.c — High-throughput SIMD RL Inference & Batch Simulation Kernels
 * Register-blocked AVX2+FMA micro-kernels on x86_64 with portable C23 fallbacks.
 * Compiled separately from the bit-exact deterministic battle core. */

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

static inline double hsum256_pd(__m256d v) {
    __m128d lo = _mm256_castpd256_pd128(v);
    __m128d hi = _mm256_extractf128_pd(v, 1);
    __m128d s = _mm_add_pd(lo, hi);
    __m128d shuf = _mm_unpackhi_pd(s, s);
    return _mm_cvtsd_f64(_mm_add_sd(s, shuf));
}

/* Fast, < 2e-7 relative-error AVX2+FMA expf using Cody-Waite range reduction + degree-6 polynomial */
static inline __m256 sh_avx2_exp_ps(__m256 x) {
    const __m256 lo = _mm256_set1_ps(-87.33654475f);
    const __m256 hi = _mm256_set1_ps(88.37626266f);
    x = _mm256_max_ps(_mm256_min_ps(x, hi), lo);

    const __m256 log2e = _mm256_set1_ps(1.44269504088896341f);
    __m256 t = _mm256_mul_ps(x, log2e);
    __m256 n = _mm256_round_ps(t, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC);

    const __m256 ln2_hi = _mm256_set1_ps(0.693359375f);
    const __m256 ln2_lo = _mm256_set1_ps(-2.12194440e-4f);
    __m256 r = _mm256_fnmadd_ps(n, ln2_hi, x);
    r = _mm256_fnmadd_ps(n, ln2_lo, r);

    __m256 p = _mm256_set1_ps(1.38888889e-3f);
    p = _mm256_fmadd_ps(p, r, _mm256_set1_ps(8.33333333e-3f));
    p = _mm256_fmadd_ps(p, r, _mm256_set1_ps(4.16666667e-2f));
    p = _mm256_fmadd_ps(p, r, _mm256_set1_ps(1.66666667e-1f));
    p = _mm256_fmadd_ps(p, r, _mm256_set1_ps(5.00000000e-1f));
    p = _mm256_fmadd_ps(p, r, _mm256_set1_ps(1.0f));
    p = _mm256_fmadd_ps(p, r, _mm256_set1_ps(1.0f));

    __m256i ni = _mm256_cvtps_epi32(n);
    __m256i pow2n = _mm256_slli_epi32(_mm256_add_epi32(ni, _mm256_set1_epi32(127)), 23);
    return _mm256_mul_ps(p, _mm256_castsi256_ps(pow2n));
}

/* =========================================================================
 * Register-Blocked 6x16 AVX2+FMA SGEMM_NT Micro-Kernel + L1 B-Panel Packer
 * C[M, N] = A[M, K] @ B[N, K]^T + bias[N]
 * ========================================================================= */

#define SH_GEMM_KC 256

static inline void transpose_8x8_store16(
    const float *r0p, const float *r1p, const float *r2p, const float *r3p,
    const float *r4p, const float *r5p, const float *r6p, const float *r7p,
    float *dst) {
    __m256 r0 = _mm256_loadu_ps(r0p);
    __m256 r1 = _mm256_loadu_ps(r1p);
    __m256 r2 = _mm256_loadu_ps(r2p);
    __m256 r3 = _mm256_loadu_ps(r3p);
    __m256 r4 = _mm256_loadu_ps(r4p);
    __m256 r5 = _mm256_loadu_ps(r5p);
    __m256 r6 = _mm256_loadu_ps(r6p);
    __m256 r7 = _mm256_loadu_ps(r7p);

    __m256 t0 = _mm256_unpacklo_ps(r0, r1);
    __m256 t1 = _mm256_unpackhi_ps(r0, r1);
    __m256 t2 = _mm256_unpacklo_ps(r2, r3);
    __m256 t3 = _mm256_unpackhi_ps(r2, r3);
    __m256 t4 = _mm256_unpacklo_ps(r4, r5);
    __m256 t5 = _mm256_unpackhi_ps(r4, r5);
    __m256 t6 = _mm256_unpacklo_ps(r6, r7);
    __m256 t7 = _mm256_unpackhi_ps(r6, r7);

    __m256 s0 = _mm256_shuffle_ps(t0, t2, 0x44);
    __m256 s1 = _mm256_shuffle_ps(t0, t2, 0xEE);
    __m256 s2 = _mm256_shuffle_ps(t1, t3, 0x44);
    __m256 s3 = _mm256_shuffle_ps(t1, t3, 0xEE);
    __m256 s4 = _mm256_shuffle_ps(t4, t6, 0x44);
    __m256 s5 = _mm256_shuffle_ps(t4, t6, 0xEE);
    __m256 s6 = _mm256_shuffle_ps(t5, t7, 0x44);
    __m256 s7 = _mm256_shuffle_ps(t5, t7, 0xEE);

    _mm256_store_ps(dst + 0 * 16, _mm256_permute2f128_ps(s0, s4, 0x20));
    _mm256_store_ps(dst + 1 * 16, _mm256_permute2f128_ps(s1, s5, 0x20));
    _mm256_store_ps(dst + 2 * 16, _mm256_permute2f128_ps(s2, s6, 0x20));
    _mm256_store_ps(dst + 3 * 16, _mm256_permute2f128_ps(s3, s7, 0x20));
    _mm256_store_ps(dst + 4 * 16, _mm256_permute2f128_ps(s0, s4, 0x31));
    _mm256_store_ps(dst + 5 * 16, _mm256_permute2f128_ps(s1, s5, 0x31));
    _mm256_store_ps(dst + 6 * 16, _mm256_permute2f128_ps(s2, s6, 0x31));
    _mm256_store_ps(dst + 7 * 16, _mm256_permute2f128_ps(s3, s7, 0x31));
}

/* Pack B[j..j+nr-1, k0..k0+kc-1] transposed into L1-resident bp[kc][16] */
static void pack_b_panel_16(const float *b, int32_t K, int32_t j, int32_t nr,
                            int32_t k0, int32_t kc, float *bp) {
    const size_t ldB = (size_t)K;
    if (nr == 16) {
        const float *b0  = b + (size_t)(j + 0)  * ldB + k0;
        const float *b1  = b0 + ldB;
        const float *b2  = b1 + ldB;
        const float *b3  = b2 + ldB;
        const float *b4  = b3 + ldB;
        const float *b5  = b4 + ldB;
        const float *b6  = b5 + ldB;
        const float *b7  = b6 + ldB;
        const float *b8  = b7 + ldB;
        const float *b9  = b8 + ldB;
        const float *b10 = b9 + ldB;
        const float *b11 = b10 + ldB;
        const float *b12 = b11 + ldB;
        const float *b13 = b12 + ldB;
        const float *b14 = b13 + ldB;
        const float *b15 = b14 + ldB;

        int32_t k = 0;
        for (; k + 7 < kc; k += 8) {
            float *dst = bp + (size_t)k * 16u;
            transpose_8x8_store16(b0 + k, b1 + k, b2 + k, b3 + k,
                                  b4 + k, b5 + k, b6 + k, b7 + k, dst);
            transpose_8x8_store16(b8 + k, b9 + k, b10 + k, b11 + k,
                                  b12 + k, b13 + k, b14 + k, b15 + k, dst + 8);
        }
        for (; k < kc; k++) {
            float *dst = bp + (size_t)k * 16u;
            dst[0]  = b0[k];  dst[1]  = b1[k];  dst[2]  = b2[k];  dst[3]  = b3[k];
            dst[4]  = b4[k];  dst[5]  = b5[k];  dst[6]  = b6[k];  dst[7]  = b7[k];
            dst[8]  = b8[k];  dst[9]  = b9[k];  dst[10] = b10[k]; dst[11] = b11[k];
            dst[12] = b12[k]; dst[13] = b13[k]; dst[14] = b14[k]; dst[15] = b15[k];
        }
    } else {
        for (int32_t k = 0; k < kc; k++) {
            float *dst = bp + (size_t)k * 16u;
            for (int32_t r = 0; r < nr; r++) {
                dst[r] = b[(size_t)(j + r) * ldB + (size_t)(k0 + k)];
            }
            for (int32_t r = nr; r < 16; r++) dst[r] = 0.0f;
        }
    }
}

static inline void load_acc_row(const float *c_row, const float *bias_j, bool first_k,
                                int32_t nr, __m256 *v0, __m256 *v1) {
    if (first_k) {
        if (!bias_j) {
            *v0 = _mm256_setzero_ps();
            *v1 = _mm256_setzero_ps();
        } else if (nr == 16) {
            *v0 = _mm256_loadu_ps(bias_j);
            *v1 = _mm256_loadu_ps(bias_j + 8);
        } else {
            float tmp[16];
            memset(tmp, 0, sizeof(tmp));
            for (int32_t r = 0; r < nr; r++) tmp[r] = bias_j[r];
            *v0 = _mm256_loadu_ps(tmp);
            *v1 = _mm256_loadu_ps(tmp + 8);
        }
    } else if (nr == 16) {
        *v0 = _mm256_loadu_ps(c_row);
        *v1 = _mm256_loadu_ps(c_row + 8);
    } else {
        float tmp[16];
        memset(tmp, 0, sizeof(tmp));
        for (int32_t r = 0; r < nr; r++) tmp[r] = c_row[r];
        *v0 = _mm256_loadu_ps(tmp);
        *v1 = _mm256_loadu_ps(tmp + 8);
    }
}

static inline void store_acc_row(float *c_row, int32_t nr, __m256 v0, __m256 v1) {
    if (nr == 16) {
        _mm256_storeu_ps(c_row, v0);
        _mm256_storeu_ps(c_row + 8, v1);
    } else {
        float tmp[16];
        _mm256_storeu_ps(tmp, v0);
        _mm256_storeu_ps(tmp + 8, v1);
        for (int32_t r = 0; r < nr; r++) c_row[r] = tmp[r];
    }
}

/* 6x16 register-blocked AVX2+FMA micro-kernel (12 YMM accumulators, 4x K-unrolled) */
static void sgemm_ukernel_6x16(const float *a, int32_t ldA, const float *bp, int32_t kc,
                               float *c, int32_t ldC, const float *bias_j,
                               bool first_k, int32_t nr) {
    const float *a0 = a;
    const float *a1 = a0 + ldA;
    const float *a2 = a1 + ldA;
    const float *a3 = a2 + ldA;
    const float *a4 = a3 + ldA;
    const float *a5 = a4 + ldA;

    float *c0 = c;
    float *c1 = c0 + ldC;
    float *c2 = c1 + ldC;
    float *c3 = c2 + ldC;
    float *c4 = c3 + ldC;
    float *c5 = c4 + ldC;

    __m256 c00, c01, c10, c11, c20, c21, c30, c31, c40, c41, c50, c51;
    if (first_k) {
        load_acc_row(c0, bias_j, true, nr, &c00, &c01);
        c10 = c00; c11 = c01;
        c20 = c00; c21 = c01;
        c30 = c00; c31 = c01;
        c40 = c00; c41 = c01;
        c50 = c00; c51 = c01;
    } else {
        load_acc_row(c0, bias_j, false, nr, &c00, &c01);
        load_acc_row(c1, bias_j, false, nr, &c10, &c11);
        load_acc_row(c2, bias_j, false, nr, &c20, &c21);
        load_acc_row(c3, bias_j, false, nr, &c30, &c31);
        load_acc_row(c4, bias_j, false, nr, &c40, &c41);
        load_acc_row(c5, bias_j, false, nr, &c50, &c51);
    }

#define SH_FMA_6X16(KOFF) do {                                            \
    __m256 vb0 = _mm256_load_ps(bp + (KOFF) * 16);                        \
    __m256 vb1 = _mm256_load_ps(bp + (KOFF) * 16 + 8);                    \
    __m256 va;                                                            \
    va = _mm256_broadcast_ss(a0 + (KOFF));                                \
    c00 = _mm256_fmadd_ps(va, vb0, c00); c01 = _mm256_fmadd_ps(va, vb1, c01); \
    va = _mm256_broadcast_ss(a1 + (KOFF));                                \
    c10 = _mm256_fmadd_ps(va, vb0, c10); c11 = _mm256_fmadd_ps(va, vb1, c11); \
    va = _mm256_broadcast_ss(a2 + (KOFF));                                \
    c20 = _mm256_fmadd_ps(va, vb0, c20); c21 = _mm256_fmadd_ps(va, vb1, c21); \
    va = _mm256_broadcast_ss(a3 + (KOFF));                                \
    c30 = _mm256_fmadd_ps(va, vb0, c30); c31 = _mm256_fmadd_ps(va, vb1, c31); \
    va = _mm256_broadcast_ss(a4 + (KOFF));                                \
    c40 = _mm256_fmadd_ps(va, vb0, c40); c41 = _mm256_fmadd_ps(va, vb1, c41); \
    va = _mm256_broadcast_ss(a5 + (KOFF));                                \
    c50 = _mm256_fmadd_ps(va, vb0, c50); c51 = _mm256_fmadd_ps(va, vb1, c51); \
} while (0)

    int32_t k = 0;
    for (; k + 3 < kc; k += 4) {
        SH_FMA_6X16(0);
        SH_FMA_6X16(1);
        SH_FMA_6X16(2);
        SH_FMA_6X16(3);
        a0 += 4; a1 += 4; a2 += 4; a3 += 4; a4 += 4; a5 += 4;
        bp += 64;
    }
    for (; k < kc; k++) {
        SH_FMA_6X16(0);
        a0++; a1++; a2++; a3++; a4++; a5++;
        bp += 16;
    }
#undef SH_FMA_6X16

    store_acc_row(c0, nr, c00, c01);
    store_acc_row(c1, nr, c10, c11);
    store_acc_row(c2, nr, c20, c21);
    store_acc_row(c3, nr, c30, c31);
    store_acc_row(c4, nr, c40, c41);
    store_acc_row(c5, nr, c50, c51);
}

/* 4x16 edge micro-kernel (8 YMM accumulators) */
static void sgemm_ukernel_4x16(const float *a, int32_t ldA, const float *bp, int32_t kc,
                               float *c, int32_t ldC, const float *bias_j,
                               bool first_k, int32_t nr) {
    const float *a0 = a;
    const float *a1 = a0 + ldA;
    const float *a2 = a1 + ldA;
    const float *a3 = a2 + ldA;

    float *c0 = c;
    float *c1 = c0 + ldC;
    float *c2 = c1 + ldC;
    float *c3 = c2 + ldC;

    __m256 c00, c01, c10, c11, c20, c21, c30, c31;
    if (first_k) {
        load_acc_row(c0, bias_j, true, nr, &c00, &c01);
        c10 = c00; c11 = c01;
        c20 = c00; c21 = c01;
        c30 = c00; c31 = c01;
    } else {
        load_acc_row(c0, bias_j, false, nr, &c00, &c01);
        load_acc_row(c1, bias_j, false, nr, &c10, &c11);
        load_acc_row(c2, bias_j, false, nr, &c20, &c21);
        load_acc_row(c3, bias_j, false, nr, &c30, &c31);
    }

    for (int32_t k = 0; k < kc; k++, bp += 16) {
        __m256 vb0 = _mm256_load_ps(bp);
        __m256 vb1 = _mm256_load_ps(bp + 8);
        __m256 va;
        va = _mm256_broadcast_ss(a0 + k); c00 = _mm256_fmadd_ps(va, vb0, c00); c01 = _mm256_fmadd_ps(va, vb1, c01);
        va = _mm256_broadcast_ss(a1 + k); c10 = _mm256_fmadd_ps(va, vb0, c10); c11 = _mm256_fmadd_ps(va, vb1, c11);
        va = _mm256_broadcast_ss(a2 + k); c20 = _mm256_fmadd_ps(va, vb0, c20); c21 = _mm256_fmadd_ps(va, vb1, c21);
        va = _mm256_broadcast_ss(a3 + k); c30 = _mm256_fmadd_ps(va, vb0, c30); c31 = _mm256_fmadd_ps(va, vb1, c31);
    }

    store_acc_row(c0, nr, c00, c01);
    store_acc_row(c1, nr, c10, c11);
    store_acc_row(c2, nr, c20, c21);
    store_acc_row(c3, nr, c30, c31);
}

/* 2x16 edge micro-kernel */
static void sgemm_ukernel_2x16(const float *a, int32_t ldA, const float *bp, int32_t kc,
                               float *c, int32_t ldC, const float *bias_j,
                               bool first_k, int32_t nr) {
    const float *a0 = a;
    const float *a1 = a0 + ldA;
    float *c0 = c;
    float *c1 = c0 + ldC;

    __m256 c00, c01, c10, c11;
    if (first_k) {
        load_acc_row(c0, bias_j, true, nr, &c00, &c01);
        c10 = c00; c11 = c01;
    } else {
        load_acc_row(c0, bias_j, false, nr, &c00, &c01);
        load_acc_row(c1, bias_j, false, nr, &c10, &c11);
    }

    for (int32_t k = 0; k < kc; k++, bp += 16) {
        __m256 vb0 = _mm256_load_ps(bp);
        __m256 vb1 = _mm256_load_ps(bp + 8);
        __m256 va0 = _mm256_broadcast_ss(a0 + k);
        __m256 va1 = _mm256_broadcast_ss(a1 + k);
        c00 = _mm256_fmadd_ps(va0, vb0, c00); c01 = _mm256_fmadd_ps(va0, vb1, c01);
        c10 = _mm256_fmadd_ps(va1, vb0, c10); c11 = _mm256_fmadd_ps(va1, vb1, c11);
    }

    store_acc_row(c0, nr, c00, c01);
    store_acc_row(c1, nr, c10, c11);
}

/* 1x16 edge micro-kernel */
static void sgemm_ukernel_1x16(const float *a0, const float *bp, int32_t kc,
                               float *c0, const float *bias_j, bool first_k, int32_t nr) {
    __m256 c00, c01;
    load_acc_row(c0, bias_j, first_k, nr, &c00, &c01);
    for (int32_t k = 0; k < kc; k++, bp += 16) {
        __m256 vb0 = _mm256_load_ps(bp);
        __m256 vb1 = _mm256_load_ps(bp + 8);
        __m256 va0 = _mm256_broadcast_ss(a0 + k);
        c00 = _mm256_fmadd_ps(va0, vb0, c00);
        c01 = _mm256_fmadd_ps(va0, vb1, c01);
    }
    store_acc_row(c0, nr, c00, c01);
}

/* Fast 4-way horizontal sum: collapses 4 __m256 accumulators into 1 __m128 [sum0, sum1, sum2, sum3] */
static inline __m128 hsum4_256_ps(__m256 v0, __m256 v1, __m256 v2, __m256 v3) {
    __m256 h01 = _mm256_hadd_ps(v0, v1);
    __m256 h23 = _mm256_hadd_ps(v2, v3);
    __m256 h = _mm256_hadd_ps(h01, h23);
    return _mm_add_ps(_mm256_castps256_ps128(h), _mm256_extractf128_ps(h, 1));
}

/* Register-blocked 3x4 AVX2+FMA dot-product micro-kernel (12 YMM accumulators, zero packing).
 * Saturates dual FMA pipes (12 FMAs / 7 loads per k+=8) with zero YMM spills for M < 96. */
static void sgemm_nt_dot3x4_avx2(const float *restrict a, const float *restrict b,
                                 const float *restrict bias, float *restrict c,
                                 int32_t M, int32_t N, int32_t K) {
    int32_t i = 0;
    for (; i + 2 < M; i += 3) {
        const float *a0 = a + (size_t)i * (size_t)K;
        const float *a1 = a0 + (size_t)K;
        const float *a2 = a1 + (size_t)K;
        float *c0 = c + (size_t)i * (size_t)N;
        float *c1 = c0 + (size_t)N;
        float *c2 = c1 + (size_t)N;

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
            __m256 s20 = _mm256_setzero_ps(), s21 = _mm256_setzero_ps();
            __m256 s22 = _mm256_setzero_ps(), s23 = _mm256_setzero_ps();

            int32_t k = 0;
            for (; k + 7 < K; k += 8) {
                __m256 va0 = _mm256_loadu_ps(a0 + k);
                __m256 va1 = _mm256_loadu_ps(a1 + k);
                __m256 va2 = _mm256_loadu_ps(a2 + k);
                __m256 vb = _mm256_loadu_ps(b0 + k);
                s00 = _mm256_fmadd_ps(va0, vb, s00);
                s10 = _mm256_fmadd_ps(va1, vb, s10);
                s20 = _mm256_fmadd_ps(va2, vb, s20);
                vb = _mm256_loadu_ps(b1 + k);
                s01 = _mm256_fmadd_ps(va0, vb, s01);
                s11 = _mm256_fmadd_ps(va1, vb, s11);
                s21 = _mm256_fmadd_ps(va2, vb, s21);
                vb = _mm256_loadu_ps(b2 + k);
                s02 = _mm256_fmadd_ps(va0, vb, s02);
                s12 = _mm256_fmadd_ps(va1, vb, s12);
                s22 = _mm256_fmadd_ps(va2, vb, s22);
                vb = _mm256_loadu_ps(b3 + k);
                s03 = _mm256_fmadd_ps(va0, vb, s03);
                s13 = _mm256_fmadd_ps(va1, vb, s13);
                s23 = _mm256_fmadd_ps(va2, vb, s23);
            }

            __m128 r0 = hsum4_256_ps(s00, s01, s02, s03);
            __m128 r1 = hsum4_256_ps(s10, s11, s12, s13);
            __m128 r2 = hsum4_256_ps(s20, s21, s22, s23);

            if (k < K) {
                float t0[4], t1[4], t2[4];
                _mm_storeu_ps(t0, r0);
                _mm_storeu_ps(t1, r1);
                _mm_storeu_ps(t2, r2);
                for (; k < K; k++) {
                    float x0 = a0[k], x1 = a1[k], x2 = a2[k];
                    float y0 = b0[k], y1 = b1[k], y2 = b2[k], y3 = b3[k];
                    t0[0] += x0 * y0; t0[1] += x0 * y1; t0[2] += x0 * y2; t0[3] += x0 * y3;
                    t1[0] += x1 * y0; t1[1] += x1 * y1; t1[2] += x1 * y2; t1[3] += x1 * y3;
                    t2[0] += x2 * y0; t2[1] += x2 * y1; t2[2] += x2 * y2; t2[3] += x2 * y3;
                }
                r0 = _mm_loadu_ps(t0);
                r1 = _mm_loadu_ps(t1);
                r2 = _mm_loadu_ps(t2);
            }
            if (bias) {
                __m128 vbv = _mm_loadu_ps(bias + j);
                r0 = _mm_add_ps(r0, vbv);
                r1 = _mm_add_ps(r1, vbv);
                r2 = _mm_add_ps(r2, vbv);
            }
            _mm_storeu_ps(c0 + j, r0);
            _mm_storeu_ps(c1 + j, r1);
            _mm_storeu_ps(c2 + j, r2);
        }
        for (; j < N; j++) {
            const float *bj = b + (size_t)j * (size_t)K;
            __m256 s0 = _mm256_setzero_ps(), s1 = _mm256_setzero_ps(), s2 = _mm256_setzero_ps();
            int32_t k = 0;
            for (; k + 7 < K; k += 8) {
                __m256 vb = _mm256_loadu_ps(bj + k);
                s0 = _mm256_fmadd_ps(_mm256_loadu_ps(a0 + k), vb, s0);
                s1 = _mm256_fmadd_ps(_mm256_loadu_ps(a1 + k), vb, s1);
                s2 = _mm256_fmadd_ps(_mm256_loadu_ps(a2 + k), vb, s2);
            }
            float r0 = hsum256_ps(s0), r1 = hsum256_ps(s1), r2 = hsum256_ps(s2);
            for (; k < K; k++) {
                float y = bj[k];
                r0 += a0[k] * y; r1 += a1[k] * y; r2 += a2[k] * y;
            }
            if (bias) { float bv = bias[j]; r0 += bv; r1 += bv; r2 += bv; }
            c0[j] = r0; c1[j] = r1; c2[j] = r2;
        }
    }

    for (; i < M; i++) {
        const float *ai = a + (size_t)i * (size_t)K;
        float *ci = c + (size_t)i * (size_t)N;
        int32_t j = 0;
        for (; j + 3 < N; j += 4) {
            const float *b0 = b + (size_t)j * (size_t)K;
            const float *b1 = b0 + (size_t)K;
            const float *b2 = b1 + (size_t)K;
            const float *b3 = b2 + (size_t)K;
            __m256 s0 = _mm256_setzero_ps(), s1 = _mm256_setzero_ps();
            __m256 s2 = _mm256_setzero_ps(), s3 = _mm256_setzero_ps();
            int32_t k = 0;
            for (; k + 7 < K; k += 8) {
                __m256 va = _mm256_loadu_ps(ai + k);
                s0 = _mm256_fmadd_ps(va, _mm256_loadu_ps(b0 + k), s0);
                s1 = _mm256_fmadd_ps(va, _mm256_loadu_ps(b1 + k), s1);
                s2 = _mm256_fmadd_ps(va, _mm256_loadu_ps(b2 + k), s2);
                s3 = _mm256_fmadd_ps(va, _mm256_loadu_ps(b3 + k), s3);
            }
            __m128 rv = hsum4_256_ps(s0, s1, s2, s3);
            if (k < K) {
                float t[4];
                _mm_storeu_ps(t, rv);
                for (; k < K; k++) {
                    float x = ai[k];
                    t[0] += x * b0[k]; t[1] += x * b1[k]; t[2] += x * b2[k]; t[3] += x * b3[k];
                }
                rv = _mm_loadu_ps(t);
            }
            if (bias) rv = _mm_add_ps(rv, _mm_loadu_ps(bias + j));
            _mm_storeu_ps(ci + j, rv);
        }
        for (; j < N; j++) {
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
}

#endif /* SH_HAS_AVX2 */

/* C[M, N] = A[M, K] @ B[N, K]^T + bias[N] */
void sh_rl_sgemm_nt(const float *a, const float *b, const float *bias,
                    float *c, int32_t M, int32_t N, int32_t K) {
    if (M <= 0 || N <= 0) return;
    if (K <= 0) {
        for (int32_t i = 0; i < M; i++) {
            float *ci = c + (size_t)i * (size_t)N;
            if (bias) memcpy(ci, bias, (size_t)N * sizeof(float));
            else memset(ci, 0, (size_t)N * sizeof(float));
        }
        return;
    }

#if SH_HAS_AVX2
    /* Hybrid dispatch:
     * - M < 96 (typical RL inference): zero-pack 3x4 register-blocked AVX2+FMA kernel (12 YMM accs)
     * - M >= 96 (large batched matmul): L1-packed 6x16 outer-product AVX2+FMA micro-kernel (12 YMM accs) */
    if (M < 96 || N < 16 || K < 32) {
        sgemm_nt_dot3x4_avx2(a, b, bias, c, M, N, K);
        return;
    }

    _Alignas(64) float bp[SH_GEMM_KC * 16];

    for (int32_t k0 = 0; k0 < K; k0 += SH_GEMM_KC) {
        const int32_t kc = (K - k0 < SH_GEMM_KC) ? (K - k0) : SH_GEMM_KC;
        const bool first_k = (k0 == 0);

        for (int32_t j = 0; j < N; j += 16) {
            const int32_t nr = (N - j < 16) ? (N - j) : 16;
            const float *bias_j = bias ? (bias + j) : NULL;

            pack_b_panel_16(b, K, j, nr, k0, kc, bp);

            int32_t i = 0;
            for (; i + 5 < M; i += 6) {
                sgemm_ukernel_6x16(a + (size_t)i * (size_t)K + k0, K, bp, kc,
                                   c + (size_t)i * (size_t)N + j, N, bias_j, first_k, nr);
            }
            if (i + 3 < M) {
                sgemm_ukernel_4x16(a + (size_t)i * (size_t)K + k0, K, bp, kc,
                                   c + (size_t)i * (size_t)N + j, N, bias_j, first_k, nr);
                i += 4;
            }
            if (i + 1 < M) {
                sgemm_ukernel_2x16(a + (size_t)i * (size_t)K + k0, K, bp, kc,
                                   c + (size_t)i * (size_t)N + j, N, bias_j, first_k, nr);
                i += 2;
            }
            if (i < M) {
                sgemm_ukernel_1x16(a + (size_t)i * (size_t)K + k0, bp, kc,
                                   c + (size_t)i * (size_t)N + j, bias_j, first_k, nr);
            }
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

/* Row-wise LayerNorm: out = (x - mean) / sqrt(var + eps) * gamma + beta */
void sh_rl_layernorm(const float *x, const float *gamma, const float *beta,
                     float *out, int32_t rows, int32_t dim, float eps) {
    if (rows <= 0 || dim <= 0) return;

    for (int32_t r = 0; r < rows; r++) {
        const float *xr = x + (size_t)r * (size_t)dim;
        float *orow = out + (size_t)r * (size_t)dim;

        double sum = 0.0, sq = 0.0;
        int32_t i = 0;
#if SH_HAS_AVX2
        __m256d vsum0 = _mm256_setzero_pd(), vsum1 = _mm256_setzero_pd();
        __m256d vsq0  = _mm256_setzero_pd(), vsq1  = _mm256_setzero_pd();
        for (; i + 7 < dim; i += 8) {
            __m256 vf = _mm256_loadu_ps(xr + i);
            __m256d d0 = _mm256_cvtps_pd(_mm256_castps256_ps128(vf));
            __m256d d1 = _mm256_cvtps_pd(_mm256_extractf128_ps(vf, 1));
            vsum0 = _mm256_add_pd(vsum0, d0);
            vsum1 = _mm256_add_pd(vsum1, d1);
            vsq0  = _mm256_fmadd_pd(d0, d0, vsq0);
            vsq1  = _mm256_fmadd_pd(d1, d1, vsq1);
        }
        sum = hsum256_pd(_mm256_add_pd(vsum0, vsum1));
        sq  = hsum256_pd(_mm256_add_pd(vsq0, vsq1));
#endif
        for (; i < dim; i++) {
            double v = (double)xr[i];
            sum += v;
            sq += v * v;
        }

        double mean = sum / (double)dim;
        double var = sq / (double)dim - mean * mean;
        if (var < 0.0) var = 0.0;
        float inv = (float)(1.0 / sqrt(var + (double)eps));
        float m = (float)mean;

        i = 0;
#if SH_HAS_AVX2
        __m256 vm = _mm256_set1_ps(m);
        __m256 vinv = _mm256_set1_ps(inv);
        if (gamma && beta) {
            for (; i + 7 < dim; i += 8) {
                __m256 y = _mm256_mul_ps(_mm256_sub_ps(_mm256_loadu_ps(xr + i), vm), vinv);
                y = _mm256_fmadd_ps(y, _mm256_loadu_ps(gamma + i), _mm256_loadu_ps(beta + i));
                _mm256_storeu_ps(orow + i, y);
            }
        } else if (gamma) {
            for (; i + 7 < dim; i += 8) {
                __m256 y = _mm256_mul_ps(_mm256_sub_ps(_mm256_loadu_ps(xr + i), vm), vinv);
                y = _mm256_mul_ps(y, _mm256_loadu_ps(gamma + i));
                _mm256_storeu_ps(orow + i, y);
            }
        } else if (beta) {
            for (; i + 7 < dim; i += 8) {
                __m256 y = _mm256_fmadd_ps(_mm256_sub_ps(_mm256_loadu_ps(xr + i), vm), vinv,
                                           _mm256_loadu_ps(beta + i));
                _mm256_storeu_ps(orow + i, y);
            }
        } else {
            for (; i + 7 < dim; i += 8) {
                __m256 y = _mm256_mul_ps(_mm256_sub_ps(_mm256_loadu_ps(xr + i), vm), vinv);
                _mm256_storeu_ps(orow + i, y);
            }
        }
#endif
        for (; i < dim; i++) {
            float y = (xr[i] - m) * inv;
            if (gamma) y *= gamma[i];
            if (beta) y += beta[i];
            orow[i] = y;
        }
    }
}

/* Tanh-approx GELU: 0.5 * x * (1 + tanh(k0 * (x + k1 * x^3))) == x / (1 + exp(-2 * k0 * (x + k1 * x^3))) */
void sh_rl_gelu_inplace(float *x, int32_t n) {
    const float k0 = 0.7978845608f; /* sqrt(2/pi) */
    const float k1 = 0.044715f;
    int32_t i = 0;

#if SH_HAS_AVX2
    const __m256 vneg2k0 = _mm256_set1_ps(-2.0f * k0);
    const __m256 vk1 = _mm256_set1_ps(k1);
    const __m256 vone = _mm256_set1_ps(1.0f);

    for (; i + 15 < n; i += 16) {
        __m256 v0 = _mm256_loadu_ps(x + i);
        __m256 v1 = _mm256_loadu_ps(x + i + 8);
        __m256 u0 = _mm256_mul_ps(vneg2k0, _mm256_fmadd_ps(_mm256_mul_ps(vk1, _mm256_mul_ps(v0, v0)), v0, v0));
        __m256 u1 = _mm256_mul_ps(vneg2k0, _mm256_fmadd_ps(_mm256_mul_ps(vk1, _mm256_mul_ps(v1, v1)), v1, v1));
        __m256 e0 = sh_avx2_exp_ps(u0);
        __m256 e1 = sh_avx2_exp_ps(u1);
        _mm256_storeu_ps(x + i,     _mm256_div_ps(v0, _mm256_add_ps(vone, e0)));
        _mm256_storeu_ps(x + i + 8, _mm256_div_ps(v1, _mm256_add_ps(vone, e1)));
    }
    for (; i + 7 < n; i += 8) {
        __m256 v = _mm256_loadu_ps(x + i);
        __m256 u = _mm256_mul_ps(vneg2k0, _mm256_fmadd_ps(_mm256_mul_ps(vk1, _mm256_mul_ps(v, v)), v, v));
        __m256 e = sh_avx2_exp_ps(u);
        _mm256_storeu_ps(x + i, _mm256_div_ps(v, _mm256_add_ps(vone, e)));
    }
#endif

    for (; i < n; i++) {
        float v = x[i];
        float u = k0 * (v + k1 * v * v * v);
        x[i] = 0.5f * v * (1.0f + tanhf(u));
    }
}

#if SH_HAS_AVX2
static inline float dot_avx2(const float *a, const float *b, int32_t D) {
    __m256 s0 = _mm256_setzero_ps();
    int32_t d = 0;
    if (D >= 16) {
        __m256 s1 = _mm256_setzero_ps();
        for (; d + 15 < D; d += 16) {
            s0 = _mm256_fmadd_ps(_mm256_loadu_ps(a + d),     _mm256_loadu_ps(b + d),     s0);
            s1 = _mm256_fmadd_ps(_mm256_loadu_ps(a + d + 8), _mm256_loadu_ps(b + d + 8), s1);
        }
        s0 = _mm256_add_ps(s0, s1);
    }
    for (; d + 7 < D; d += 8) {
        s0 = _mm256_fmadd_ps(_mm256_loadu_ps(a + d), _mm256_loadu_ps(b + d), s0);
    }
    float r = hsum256_ps(s0);
    for (; d < D; d++) r += a[d] * b[d];
    return r;
}
#endif

/* Multi-head scaled dot-product self-attention */
void sh_rl_mhsa_f32(const float *qkv, const uint8_t *mask, float *out,
                    float *scratch, int32_t T, int32_t H, int32_t D) {
    if (T <= 0 || H <= 0 || D <= 0) return;

    const int32_t E = H * D;
    const int32_t stride = 3 * E;
    const float scale = 1.0f / sqrtf((float)D);

    for (int32_t h = 0; h < H; h++) {
        const int32_t hoff = h * D;
        const float *k_base = qkv + (size_t)E + hoff;
        const float *v_base = qkv + (size_t)(2 * E) + hoff;

        for (int32_t i = 0; i < T; i++) {
            const float *qi = qkv + (size_t)i * (size_t)stride + hoff;
            float max_s = -1e30f;

#if SH_HAS_AVX2
            int32_t j = 0;
            if (!mask) {
                /* 4-way key unroll: reuse loaded qi across 4 keys */
                for (; j + 3 < T; j += 4) {
                    const float *k0 = k_base + (size_t)(j + 0) * (size_t)stride;
                    const float *k1 = k_base + (size_t)(j + 1) * (size_t)stride;
                    const float *k2 = k_base + (size_t)(j + 2) * (size_t)stride;
                    const float *k3 = k_base + (size_t)(j + 3) * (size_t)stride;
                    __m256 a0 = _mm256_setzero_ps(), a1 = _mm256_setzero_ps();
                    __m256 a2 = _mm256_setzero_ps(), a3 = _mm256_setzero_ps();
                    int32_t d = 0;
                    for (; d + 7 < D; d += 8) {
                        __m256 vq = _mm256_loadu_ps(qi + d);
                        a0 = _mm256_fmadd_ps(vq, _mm256_loadu_ps(k0 + d), a0);
                        a1 = _mm256_fmadd_ps(vq, _mm256_loadu_ps(k1 + d), a1);
                        a2 = _mm256_fmadd_ps(vq, _mm256_loadu_ps(k2 + d), a2);
                        a3 = _mm256_fmadd_ps(vq, _mm256_loadu_ps(k3 + d), a3);
                    }
                    float s0 = hsum256_ps(a0), s1 = hsum256_ps(a1);
                    float s2 = hsum256_ps(a2), s3 = hsum256_ps(a3);
                    for (; d < D; d++) {
                        float qv = qi[d];
                        s0 += qv * k0[d]; s1 += qv * k1[d]; s2 += qv * k2[d]; s3 += qv * k3[d];
                    }
                    s0 *= scale; s1 *= scale; s2 *= scale; s3 *= scale;
                    scratch[j + 0] = s0; scratch[j + 1] = s1;
                    scratch[j + 2] = s2; scratch[j + 3] = s3;
                    if (s0 > max_s) max_s = s0;
                    if (s1 > max_s) max_s = s1;
                    if (s2 > max_s) max_s = s2;
                    if (s3 > max_s) max_s = s3;
                }
            }
            for (; j < T; j++) {
                if (mask && !mask[j]) { scratch[j] = -1e30f; continue; }
                const float *kj = k_base + (size_t)j * (size_t)stride;
                float dot = dot_avx2(qi, kj, D) * scale;
                scratch[j] = dot;
                if (dot > max_s) max_s = dot;
            }

            /* Vectorized softmax */
            float denom = 0.0f;
            j = 0;
            if (!mask) {
                __m256 vmax = _mm256_set1_ps(max_s);
                __m256 vden = _mm256_setzero_ps();
                for (; j + 7 < T; j += 8) {
                    __m256 w = sh_avx2_exp_ps(_mm256_sub_ps(_mm256_loadu_ps(scratch + j), vmax));
                    _mm256_storeu_ps(scratch + j, w);
                    vden = _mm256_add_ps(vden, w);
                }
                denom = hsum256_ps(vden);
            }
            for (; j < T; j++) {
                if (mask && !mask[j]) { scratch[j] = 0.0f; continue; }
                float w = expf(scratch[j] - max_s);
                scratch[j] = w;
                denom += w;
            }

            float inv = denom > 0.0f ? (1.0f / denom) : 0.0f;
            {
                __m256 vinv = _mm256_set1_ps(inv);
                int32_t k = 0;
                for (; k + 7 < T; k += 8) {
                    _mm256_storeu_ps(scratch + k, _mm256_mul_ps(_mm256_loadu_ps(scratch + k), vinv));
                }
                for (; k < T; k++) scratch[k] *= inv;
            }

            /* Register-tiled weighted sum of V: hold output vectors in YMM across entire j loop */
            float *oi = out + (size_t)i * (size_t)E + hoff;
            int32_t d = 0;
            for (; d + 31 < D; d += 32) {
                __m256 acc0 = _mm256_setzero_ps(), acc1 = _mm256_setzero_ps();
                __m256 acc2 = _mm256_setzero_ps(), acc3 = _mm256_setzero_ps();
                for (int32_t tj = 0; tj < T; tj++) {
                    float w = scratch[tj];
                    if (w == 0.0f) continue;
                    __m256 vw = _mm256_set1_ps(w);
                    const float *vj = v_base + (size_t)tj * (size_t)stride + d;
                    acc0 = _mm256_fmadd_ps(vw, _mm256_loadu_ps(vj + 0),  acc0);
                    acc1 = _mm256_fmadd_ps(vw, _mm256_loadu_ps(vj + 8),  acc1);
                    acc2 = _mm256_fmadd_ps(vw, _mm256_loadu_ps(vj + 16), acc2);
                    acc3 = _mm256_fmadd_ps(vw, _mm256_loadu_ps(vj + 24), acc3);
                }
                _mm256_storeu_ps(oi + d + 0,  acc0);
                _mm256_storeu_ps(oi + d + 8,  acc1);
                _mm256_storeu_ps(oi + d + 16, acc2);
                _mm256_storeu_ps(oi + d + 24, acc3);
            }
            for (; d + 7 < D; d += 8) {
                __m256 acc = _mm256_setzero_ps();
                for (int32_t tj = 0; tj < T; tj++) {
                    float w = scratch[tj];
                    if (w == 0.0f) continue;
                    const float *vj = v_base + (size_t)tj * (size_t)stride + d;
                    acc = _mm256_fmadd_ps(_mm256_set1_ps(w), _mm256_loadu_ps(vj), acc);
                }
                _mm256_storeu_ps(oi + d, acc);
            }
            if (d < D) {
                for (int32_t dd = d; dd < D; dd++) oi[dd] = 0.0f;
                for (int32_t tj = 0; tj < T; tj++) {
                    float w = scratch[tj];
                    if (w == 0.0f) continue;
                    const float *vj = v_base + (size_t)tj * (size_t)stride;
                    for (int32_t dd = d; dd < D; dd++) oi[dd] += w * vj[dd];
                }
            }
#else
            for (int32_t j = 0; j < T; j++) {
                if (mask && !mask[j]) { scratch[j] = -1e30f; continue; }
                const float *kj = k_base + (size_t)j * (size_t)stride;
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
                const float *vj = v_base + (size_t)j * (size_t)stride;
                for (int32_t d = 0; d < D; d++) oi[d] += w * vj[d];
            }
#endif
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
