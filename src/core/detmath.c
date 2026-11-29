/* src/core/detmath.c — Bit-exact IEEE-754 deterministic math (port of server/sim/detmath.js)
 * MUST be compiled with -ffp-contract=off -fno-fast-math. */

#include "stronghold/sh_detmath.h"
#include <math.h>
#include <string.h>

static inline uint64_t f64_to_bits(double x) {
    uint64_t u;
    memcpy(&u, &x, sizeof(u));
    return u;
}

static inline double bits_to_f64(uint64_t u) {
    double x;
    memcpy(&x, &u, sizeof(x));
    return x;
}

static inline int32_t hi_word(double x) {
    return (int32_t)(f64_to_bits(x) >> 32);
}

static inline uint32_t lo_word(double x) {
    return (uint32_t)(f64_to_bits(x) & UINT64_C(0xffffffff));
}

static inline double from_words(int32_t h, uint32_t l) {
    return bits_to_f64(((uint64_t)(uint32_t)h << 32) | (uint64_t)l);
}

static inline double pow2_exact(int32_t e) {
    return from_words((e + 1023) << 20, 0u);
}

double sh_js_round(double x) {
    if (!isfinite(x) || x == 0.0) return x;
    if (x >= -0.5 && x < 0.0) return -0.0;
    if (fabs(x) >= 4503599627370496.0) return x; /* >= 2^52: already integer */
    double f = floor(x);
    return (x - f >= 0.5) ? (f + 1.0) : f;
}

int32_t sh_js_round_i32(double x) {
    return (int32_t)sh_js_round(x);
}

double sh_hypot(double x, double y) {
    if (!isfinite(x) || !isfinite(y)) {
        /* ECMA-262 Math.hypot: if either argument is ±Infinity, result is +Infinity even if the other is NaN */
        if (isinf(x) || isinf(y)) return INFINITY;
        return NAN;
    }
    const double P500 = pow2_exact(500);
    const double PM500 = pow2_exact(-500);
    const double P600 = pow2_exact(600);
    const double PM600 = pow2_exact(-600);
    double ax = fabs(x), ay = fabs(y);
    double m = ax > ay ? ax : ay;
    if (m > P500) {
        double a = x * PM600, b = y * PM600;
        return sqrt(a * a + b * b) * P600;
    }
    if (m < PM500 && m != 0.0) {
        double a = x * P600, b = y * P600;
        return sqrt(a * a + b * b) * PM600;
    }
    return sqrt(x * x + y * y);
}

double sh_round_half_even(double x) {
#if defined(__SSE4_1__)
    if (!isfinite(x)) return x;
    __m128d v = _mm_set_sd(x);
    __m128d r = _mm_round_sd(v, v, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC);
    return _mm_cvtsd_f64(r) + 0.0;
#else
    if (!isfinite(x)) return x;
    double ax = fabs(x);
    if (ax >= 4503599627370496.0) return x + 0.0;
    double f = floor(x);
    if (x - f != 0.5) return sh_js_round(x) + 0.0;
    int64_t fi = (int64_t)f;
    return ((fi & 1) == 0 ? f : f + 1.0) + 0.0;
#endif
}

/* ---- integer powers (Dekker double-double, no FMA) ---------------------- */

static void mul2(double ah, double al, double bh, double bl, double *out_h, double *out_l) {
    const double SPLIT = 134217729.0; /* 2^27 + 1 */
    double p = ah * bh;
    double t = SPLIT * ah;
    double ahh = t - (t - ah), ahl = ah - ahh;
    t = SPLIT * bh;
    double bhh = t - (t - bh), bhl = bh - bhh;
    double e = ((ahh * bhh - p) + ahh * bhl + ahl * bhh) + ahl * bhl + (ah * bl + al * bh);
    double s = p + e;
    *out_h = s;
    *out_l = e - (s - p);
}

double sh_powi(double x, int32_t n) {
    const double P500 = pow2_exact(500);
    if (!isfinite(x) || fabs(x) > P500) return pow(x, (double)n);
    if (x == 0.0) {
        bool odd = (n % 2) != 0;
        if (n == 0) return 1.0;
        if (n > 0) return odd ? x : 0.0;
        return odd ? (1.0 / x) : INFINITY;
    }
    if (n < 0) {
        if (n == INT32_MIN) return 1.0 / pow(x, -(double)n);
        return 1.0 / sh_powi(x, -n);
    }
    double acc_h = 1.0, acc_l = 0.0;
    double base_h = x, base_l = 0.0;
    uint32_t k = (uint32_t)n;
    while (k > 0u) {
        if (k & 1u) mul2(acc_h, acc_l, base_h, base_l, &acc_h, &acc_l);
        k >>= 1u;
        if (k > 0u) mul2(base_h, base_l, base_h, base_l, &base_h, &base_l);
    }
    return acc_h + acc_l;
}

/* ---- sin / cos (fdlibm 5.3) --------------------------------------------- */

static const double S1 = -1.66666666666666324348e-01;
static const double S2 =  8.33333333332248946124e-03;
static const double S3 = -1.98412698298579493134e-04;
static const double S4 =  2.75573137070700676789e-06;
static const double S5 = -2.50507602534068634195e-08;
static const double S6 =  1.58969099521155010221e-10;

static double k_sin(double x, double y, int iy) {
    if ((hi_word(x) & 0x7fffffff) < 0x3e400000 && trunc(x) == 0.0) return x;
    double z = x * x, v = z * x;
    double r = S2 + z * (S3 + z * (S4 + z * (S5 + z * S6)));
    if (iy == 0) return x + v * (S1 + z * r);
    return x - ((z * (0.5 * y - v * r) - y) - v * S1);
}

static const double C1 =  4.16666666666666019037e-02;
static const double C2 = -1.38888888888741095749e-03;
static const double C3 =  2.48015872894767294178e-05;
static const double C4 = -2.75573143513906633035e-07;
static const double C5 =  2.08757232129817482790e-09;
static const double C6 = -1.13596475577881948265e-11;

static double k_cos(double x, double y) {
    int32_t ix = hi_word(x) & 0x7fffffff;
    if (ix < 0x3e400000 && trunc(x) == 0.0) return 1.0;
    double z = x * x;
    double r = z * (C1 + z * (C2 + z * (C3 + z * (C4 + z * (C5 + z * C6)))));
    if (ix < 0x3fd33333) return 1.0 - (0.5 * z - (z * r - x * y));
    double qx = ix > 0x3fe90000 ? 0.28125 : from_words(ix - 0x00200000, 0u);
    return (1.0 - qx) - ((0.5 * z - qx) - (z * r - x * y));
}

static const int32_t NPIO2_HW[32] = {
    0x3FF921FB, 0x400921FB, 0x4012D97C, 0x401921FB, 0x401F6A7A, 0x4022D97C, 0x4025FDBB, 0x402921FB,
    0x402C463A, 0x402F6A7A, 0x4031475C, 0x4032D97C, 0x40346B9C, 0x4035FDBB, 0x40378FDB, 0x403921FB,
    0x403AB41B, 0x403C463A, 0x403DD85A, 0x403F6A7A, 0x40407E4C, 0x4041475C, 0x4042106C, 0x4042D97C,
    0x4043A28C, 0x40446B9C, 0x404534AC, 0x4045FDBB, 0x4046C6CB, 0x40478FDB, 0x404858EB, 0x404921FB,
};
static const double INV_PIO2 = 6.36619772367581382433e-01;
static const double PIO2_1   = 1.57079632673412561417e+00;
static const double PIO2_1T  = 6.07710050650619224932e-11;
static const double PIO2_2   = 6.07710050630396597660e-11;
static const double PIO2_2T  = 2.02226624879595063154e-21;
static const double PIO2_3   = 2.02226624871116645580e-21;
static const double PIO2_3T  = 8.47842766036889956997e-32;
static const double TWO_PI   = 6.283185307179586;

static int32_t rem_pio2(double x0, double Y[2]) {
    double x = x0;
    if ((hi_word(x) & 0x7fffffff) > 0x413921fb) x = fmod(x, TWO_PI);
    int32_t hx = hi_word(x), ix = hx & 0x7fffffff;
    if (ix <= 0x3fe921fb) {
        Y[0] = x; Y[1] = 0.0;
        return 0;
    }
    if (ix < 0x4002d97c) {
        if (hx > 0) {
            double z = x - PIO2_1;
            if (ix != 0x3ff921fb) {
                Y[0] = z - PIO2_1T; Y[1] = (z - Y[0]) - PIO2_1T;
            } else {
                z -= PIO2_2; Y[0] = z - PIO2_2T; Y[1] = (z - Y[0]) - PIO2_2T;
            }
            return 1;
        }
        double z = x + PIO2_1;
        if (ix != 0x3ff921fb) {
            Y[0] = z + PIO2_1T; Y[1] = (z - Y[0]) + PIO2_1T;
        } else {
            z += PIO2_2; Y[0] = z + PIO2_2T; Y[1] = (z - Y[0]) + PIO2_2T;
        }
        return -1;
    }
    double t = fabs(x);
    int32_t n = (int32_t)trunc(t * INV_PIO2 + 0.5);
    double r = t - (double)n * PIO2_1;
    double w = (double)n * PIO2_1T;
    Y[0] = r - w;
    if (!(n < 32 && ix != NPIO2_HW[n - 1])) {
        int32_t j = ix >> 20;
        if (j - ((hi_word(Y[0]) >> 20) & 0x7ff) > 16) {
            t = r; w = (double)n * PIO2_2; r = t - w; w = (double)n * PIO2_2T - ((t - r) - w); Y[0] = r - w;
            if (j - ((hi_word(Y[0]) >> 20) & 0x7ff) > 49) {
                t = r; w = (double)n * PIO2_3; r = t - w; w = (double)n * PIO2_3T - ((t - r) - w); Y[0] = r - w;
            }
        }
    }
    Y[1] = (r - Y[0]) - w;
    if (hx < 0) {
        Y[0] = -Y[0]; Y[1] = -Y[1];
        return -n;
    }
    return n;
}

double sh_sin(double x) {
    if (!isfinite(x)) return NAN;
    if ((hi_word(x) & 0x7fffffff) <= 0x3fe921fb) return k_sin(x, 0.0, 0);
    double Y[2];
    switch (rem_pio2(x, Y) & 3) {
        case 0: return k_sin(Y[0], Y[1], 1);
        case 1: return k_cos(Y[0], Y[1]);
        case 2: return -k_sin(Y[0], Y[1], 1);
        default: return -k_cos(Y[0], Y[1]);
    }
}

double sh_cos(double x) {
    if (!isfinite(x)) return NAN;
    if ((hi_word(x) & 0x7fffffff) <= 0x3fe921fb) return k_cos(x, 0.0);
    double Y[2];
    switch (rem_pio2(x, Y) & 3) {
        case 0: return k_cos(Y[0], Y[1]);
        case 1: return -k_sin(Y[0], Y[1], 1);
        case 2: return -k_cos(Y[0], Y[1]);
        default: return k_sin(Y[0], Y[1], 1);
    }
}

/* ---- atan2 (fdlibm, FreeBSD msun) --------------------------------------- */

static const double ATAN_HI[4] = {
    4.63647609000806093515e-01, 7.85398163397448278999e-01,
    9.82793723247329054082e-01, 1.57079632679489655800e+00,
};
static const double ATAN_LO[4] = {
    2.26987774529616870924e-17, 3.06161699786838301793e-17,
    1.39033110312309984516e-17, 6.12323399573676603587e-17,
};
static const double AT[11] = {
     3.33333333333329318027e-01, -1.99999999998764832476e-01,
     1.42857142725034663711e-01, -1.11111104054623557880e-01,
     9.09088713343650656196e-02, -7.69187620504482999495e-02,
     6.66107313738753120669e-02, -5.83357013379057348645e-02,
     4.97687799461593236017e-02, -3.65315727442169155270e-02,
     1.62858201153657823623e-02,
};

static double k_atan(double x0) {
    double x = x0;
    int32_t hx = hi_word(x), ix = hx & 0x7fffffff;
    int id;
    if (ix >= 0x44100000) {
        if (ix > 0x7ff00000 || (ix == 0x7ff00000 && lo_word(x) != 0u)) return x + x;
        return hx > 0 ? (ATAN_HI[3] + ATAN_LO[3]) : (-ATAN_HI[3] - ATAN_LO[3]);
    }
    if (ix < 0x3fdc0000) {
        if (ix < 0x3e200000) return x;
        id = -1;
    } else {
        x = fabs(x);
        if (ix < 0x3ff30000) {
            if (ix < 0x3fe60000) { id = 0; x = (2.0 * x - 1.0) / (2.0 + x); }
            else { id = 1; x = (x - 1.0) / (x + 1.0); }
        } else if (ix < 0x40038000) {
            id = 2; x = (x - 1.5) / (1.0 + 1.5 * x);
        } else {
            id = 3; x = -1.0 / x;
        }
    }
    double z = x * x, w = z * z;
    double s1 = z * (AT[0] + w * (AT[2] + w * (AT[4] + w * (AT[6] + w * (AT[8] + w * AT[10])))));
    double s2 = w * (AT[1] + w * (AT[3] + w * (AT[5] + w * (AT[7] + w * AT[9]))));
    if (id < 0) return x - x * (s1 + s2);
    double r = ATAN_HI[id] - ((x * (s1 + s2) - ATAN_LO[id]) - x);
    return hx < 0 ? -r : r;
}

static const double PI_O_2 = 1.5707963267948965580E+00;
static const double PI_VAL = 3.1415926535897931160E+00;
static const double PI_LO  = 1.2246467991473532e-16;

double sh_atan2(double y, double x) {
    if (isnan(x) || isnan(y)) return NAN;
    int32_t hx = hi_word(x), ix = hx & 0x7fffffff;
    uint32_t lx = lo_word(x);
    int32_t hy = hi_word(y), iy = hy & 0x7fffffff;
    uint32_t ly = lo_word(y);
    if ((((uint32_t)hx - 0x3ff00000u) | lx) == 0u) return k_atan(y);
    uint32_t m = (((uint32_t)hy >> 31) & 1u) | (((uint32_t)hx >> 30) & 2u);
    if (((uint32_t)iy | ly) == 0u) {
        if (m == 2u) return PI_VAL;
        if (m == 3u) return -PI_VAL;
        return y;
    }
    if (((uint32_t)ix | lx) == 0u) return hy < 0 ? -PI_O_2 : PI_O_2;
    if (ix == 0x7ff00000) {
        if (iy == 0x7ff00000) {
            static const double INF_INF[4] = {
                7.8539816339744827900E-01,
                -7.8539816339744827900E-01,
                3.0 * 7.8539816339744827900E-01,
                -3.0 * 7.8539816339744827900E-01,
            };
            return INF_INF[m];
        }
        static const double INF_FIN[4] = { 0.0, -0.0, 3.1415926535897931160E+00, -3.1415926535897931160E+00 };
        return INF_FIN[m];
    }
    if (iy == 0x7ff00000) return hy < 0 ? -PI_O_2 : PI_O_2;
    int32_t k = (iy - ix) >> 20;
    double z;
    if (k > 60) {
        z = PI_O_2 + 0.5 * PI_LO;
        m &= 1u;
    } else if (hx < 0 && k < -60) {
        z = 0.0;
    } else {
        z = k_atan(fabs(y / x));
    }
    switch (m) {
        case 0u: return z;
        case 1u: return -z;
        case 2u: return PI_VAL - (z - PI_LO);
        default: return (z - PI_LO) - PI_VAL;
    }
}
