#define _GNU_SOURCE

#include "stronghold/sh_cluster.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#if defined(__linux__)
#  include <sys/random.h>
#endif

/* =========================================================================
 * Internal Helpers
 * ========================================================================= */

static inline uint32_t sh_rotr32(uint32_t x, uint32_t n) {
    return (x >> n) | (x << (32u - n));
}

static inline uint32_t sh_load_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |
           ((uint32_t)p[3]);
}

static inline void sh_store_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v);
}

static inline void sh_store_be64(uint8_t *p, uint64_t v) {
    p[0] = (uint8_t)(v >> 56);
    p[1] = (uint8_t)(v >> 48);
    p[2] = (uint8_t)(v >> 40);
    p[3] = (uint8_t)(v >> 32);
    p[4] = (uint8_t)(v >> 24);
    p[5] = (uint8_t)(v >> 16);
    p[6] = (uint8_t)(v >> 8);
    p[7] = (uint8_t)(v);
}

static void sh_secure_zero(void *ptr, size_t len) {
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len--) {
        *p++ = 0;
    }
}

/* =========================================================================
 * FIPS 180-4 SHA-256
 * ========================================================================= */

static const uint32_t SH_SHA256_K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static void sh_sha256_compress(uint32_t state[8], const uint8_t block[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = sh_load_be32(block + (size_t)i * 4u);
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = sh_rotr32(w[i - 15], 7) ^ sh_rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = sh_rotr32(w[i - 2], 17) ^ sh_rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint32_t a = state[0];
    uint32_t b = state[1];
    uint32_t c = state[2];
    uint32_t d = state[3];
    uint32_t e = state[4];
    uint32_t f = state[5];
    uint32_t g = state[6];
    uint32_t h = state[7];

    for (int i = 0; i < 64; i++) {
        uint32_t S1 = sh_rotr32(e, 6) ^ sh_rotr32(e, 11) ^ sh_rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t temp1 = h + S1 + ch + SH_SHA256_K[i] + w[i];
        uint32_t S0 = sh_rotr32(a, 2) ^ sh_rotr32(a, 13) ^ sh_rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t temp2 = S0 + maj;

        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }

    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

SH_API void sh_sha256_init(ShSha256Ctx *ctx) {
    if (!ctx) return;
    ctx->state[0] = 0x6a09e667u;
    ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u;
    ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu;
    ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu;
    ctx->state[7] = 0x5be0cd19u;
    ctx->total_len = 0;
    ctx->buf_len = 0;
}

SH_API void sh_sha256_update(ShSha256Ctx *ctx, const uint8_t *data, size_t len) {
    if (!ctx || len == 0) return;
    if (!data) return;

    ctx->total_len += (uint64_t)len;

    if (ctx->buf_len > 0) {
        size_t need = 64u - ctx->buf_len;
        if (len < need) {
            memcpy(ctx->buf + ctx->buf_len, data, len);
            ctx->buf_len += len;
            return;
        }
        memcpy(ctx->buf + ctx->buf_len, data, need);
        sh_sha256_compress(ctx->state, ctx->buf);
        data += need;
        len -= need;
        ctx->buf_len = 0;
    }

    while (len >= 64u) {
        sh_sha256_compress(ctx->state, data);
        data += 64u;
        len -= 64u;
    }

    if (len > 0) {
        memcpy(ctx->buf, data, len);
        ctx->buf_len = len;
    }
}

SH_API void sh_sha256_final(ShSha256Ctx *ctx, uint8_t out[SH_SHA256_DIGEST_SIZE]) {
    if (!ctx || !out) return;

    uint64_t total_bits = ctx->total_len * 8u;
    ctx->buf[ctx->buf_len++] = 0x80u;

    if (ctx->buf_len > 56u) {
        memset(ctx->buf + ctx->buf_len, 0, 64u - ctx->buf_len);
        sh_sha256_compress(ctx->state, ctx->buf);
        ctx->buf_len = 0;
    }

    memset(ctx->buf + ctx->buf_len, 0, 56u - ctx->buf_len);
    sh_store_be64(ctx->buf + 56u, total_bits);
    sh_sha256_compress(ctx->state, ctx->buf);

    for (int i = 0; i < 8; i++) {
        sh_store_be32(out + (size_t)i * 4u, ctx->state[i]);
    }

    sh_secure_zero(ctx, sizeof(*ctx));
}

SH_API void sh_sha256(const uint8_t *data, size_t len, uint8_t out[SH_SHA256_DIGEST_SIZE]) {
    if (!out) return;
    ShSha256Ctx ctx;
    sh_sha256_init(&ctx);
    if (len > 0 && data) {
        sh_sha256_update(&ctx, data, len);
    }
    sh_sha256_final(&ctx, out);
}

/* =========================================================================
 * Hex Encode / Strict Lowercase Hex Decode
 * ========================================================================= */

SH_API size_t sh_hex_encode(const uint8_t *in, size_t in_len, char *out, size_t out_cap) {
    static const char HEX[16] = "0123456789abcdef";
    if (!out || out_cap == 0) return 0;
    if (in_len > (SIZE_MAX - 1u) / 2u) return 0;
    size_t needed = in_len * 2u;
    if (out_cap < needed + 1u) return 0;
    if (in_len > 0 && !in) return 0;

    for (size_t i = 0; i < in_len; i++) {
        uint8_t b = in[i];
        out[i * 2u]      = HEX[b >> 4];
        out[i * 2u + 1u] = HEX[b & 0x0Fu];
    }
    out[needed] = '\0';
    return needed;
}

static inline int sh_hex_nibble_lower(unsigned char c) {
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'a' && c <= 'f') return (int)(c - 'a' + 10);
    return -1;
}

SH_API bool sh_hex_decode_lower(
    const char *hex, size_t hex_len, uint8_t *out, size_t out_cap, size_t *out_len) {
    if ((hex_len & 1u) != 0u) return false;
    size_t decoded = hex_len / 2u;
    if (decoded > out_cap) return false;
    if (decoded > 0 && (!hex || !out)) return false;

    for (size_t i = 0; i < decoded; i++) {
        int hi = sh_hex_nibble_lower((unsigned char)hex[i * 2u]);
        int lo = sh_hex_nibble_lower((unsigned char)hex[i * 2u + 1u]);
        if (hi < 0 || lo < 0) return false;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    if (out_len) *out_len = decoded;
    return true;
}

/* =========================================================================
 * RFC 2104 HMAC-SHA256
 * ========================================================================= */

SH_API void sh_hmac_sha256(
    const uint8_t *key, size_t key_len,
    const uint8_t *msg, size_t msg_len,
    uint8_t out[SH_SHA256_DIGEST_SIZE]) {
    if (!out) return;

    uint8_t k_block[SH_SHA256_BLOCK_SIZE];
    uint8_t k_ipad[SH_SHA256_BLOCK_SIZE];
    uint8_t k_opad[SH_SHA256_BLOCK_SIZE];
    uint8_t inner_digest[SH_SHA256_DIGEST_SIZE];

    memset(k_block, 0, sizeof(k_block));
    if (key_len > SH_SHA256_BLOCK_SIZE) {
        sh_sha256(key, key_len, k_block);
    } else if (key_len > 0 && key) {
        memcpy(k_block, key, key_len);
    }

    for (size_t i = 0; i < SH_SHA256_BLOCK_SIZE; i++) {
        k_ipad[i] = (uint8_t)(k_block[i] ^ 0x36u);
        k_opad[i] = (uint8_t)(k_block[i] ^ 0x5cu);
    }

    ShSha256Ctx ctx;
    sh_sha256_init(&ctx);
    sh_sha256_update(&ctx, k_ipad, sizeof(k_ipad));
    if (msg_len > 0 && msg) {
        sh_sha256_update(&ctx, msg, msg_len);
    }
    sh_sha256_final(&ctx, inner_digest);

    sh_sha256_init(&ctx);
    sh_sha256_update(&ctx, k_opad, sizeof(k_opad));
    sh_sha256_update(&ctx, inner_digest, sizeof(inner_digest));
    sh_sha256_final(&ctx, out);

    sh_secure_zero(k_block, sizeof(k_block));
    sh_secure_zero(k_ipad, sizeof(k_ipad));
    sh_secure_zero(k_opad, sizeof(k_opad));
    sh_secure_zero(inner_digest, sizeof(inner_digest));
}

/* =========================================================================
 * Constant-Time Comparison
 * ========================================================================= */

SH_API bool sh_ct_equal(const uint8_t *a, const uint8_t *b, size_t len) {
    if (len == 0) return true;
    if (!a || !b) return false;
    volatile uint8_t diff = 0;
    for (size_t i = 0; i < len; i++) {
        diff = (uint8_t)(diff | (uint8_t)(a[i] ^ b[i]));
    }
    return diff == 0u;
}

/* =========================================================================
 * RFC 4648 Unpadded Base64url (Strict Canonical Decode)
 * ========================================================================= */

SH_API size_t sh_b64url_encoded_len(size_t in_len) {
    size_t full = in_len / 3u;
    size_t rem  = in_len % 3u;
    return full * 4u + (rem == 0u ? 0u : (rem == 1u ? 2u : 3u));
}

SH_API size_t sh_b64url_encode(const uint8_t *in, size_t in_len, char *out, size_t out_cap) {
    static const char B64URL[65] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    if (!out || out_cap == 0) return 0;
    if (in_len > (SIZE_MAX / 4u) * 3u - 3u) return 0;
    size_t enc_len = sh_b64url_encoded_len(in_len);
    if (out_cap < enc_len + 1u) return 0;
    if (in_len > 0 && !in) return 0;

    size_t i = 0;
    size_t o = 0;
    while (i + 3u <= in_len) {
        uint32_t v = ((uint32_t)in[i] << 16) |
                     ((uint32_t)in[i + 1u] << 8) |
                     ((uint32_t)in[i + 2u]);
        out[o++] = B64URL[(v >> 18) & 0x3Fu];
        out[o++] = B64URL[(v >> 12) & 0x3Fu];
        out[o++] = B64URL[(v >> 6)  & 0x3Fu];
        out[o++] = B64URL[v & 0x3Fu];
        i += 3u;
    }

    size_t rem = in_len - i;
    if (rem == 1u) {
        uint32_t v = (uint32_t)in[i] << 16;
        out[o++] = B64URL[(v >> 18) & 0x3Fu];
        out[o++] = B64URL[(v >> 12) & 0x3Fu];
    } else if (rem == 2u) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1u] << 8);
        out[o++] = B64URL[(v >> 18) & 0x3Fu];
        out[o++] = B64URL[(v >> 12) & 0x3Fu];
        out[o++] = B64URL[(v >> 6)  & 0x3Fu];
    }

    out[o] = '\0';
    return o;
}

static inline int sh_b64url_val(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return (int)(c - 'A');
    if (c >= 'a' && c <= 'z') return (int)(c - 'a' + 26);
    if (c >= '0' && c <= '9') return (int)(c - '0' + 52);
    if (c == '-') return 62;
    if (c == '_') return 63;
    return -1;
}

SH_API bool sh_b64url_decode(
    const char *in, size_t in_len, uint8_t *out, size_t out_cap, size_t *out_len) {
    size_t rem = in_len & 3u;
    if (rem == 1u) return false; /* Invalid unpadded base64url length */

    size_t full = in_len / 4u;
    size_t decoded_len = full * 3u + (rem == 0u ? 0u : (rem == 2u ? 1u : 2u));
    if (decoded_len > out_cap) return false;
    if (in_len > 0 && !in) return false;
    if (decoded_len > 0 && !out) return false;

    size_t i = 0;
    size_t o = 0;
    for (size_t g = 0; g < full; g++) {
        int v0 = sh_b64url_val((unsigned char)in[i]);
        int v1 = sh_b64url_val((unsigned char)in[i + 1u]);
        int v2 = sh_b64url_val((unsigned char)in[i + 2u]);
        int v3 = sh_b64url_val((unsigned char)in[i + 3u]);
        if ((v0 | v1 | v2 | v3) < 0) return false;
        uint32_t v = ((uint32_t)v0 << 18) |
                     ((uint32_t)v1 << 12) |
                     ((uint32_t)v2 << 6)  |
                     ((uint32_t)v3);
        out[o++] = (uint8_t)(v >> 16);
        out[o++] = (uint8_t)(v >> 8);
        out[o++] = (uint8_t)(v);
        i += 4u;
    }

    if (rem == 2u) {
        int v0 = sh_b64url_val((unsigned char)in[i]);
        int v1 = sh_b64url_val((unsigned char)in[i + 1u]);
        if ((v0 | v1) < 0) return false;
        /* Canonical check: lower 4 trailing bits of v1 MUST be 0 */
        if ((v1 & 0x0F) != 0) return false;
        out[o++] = (uint8_t)(((uint32_t)v0 << 2) | ((uint32_t)v1 >> 4));
    } else if (rem == 3u) {
        int v0 = sh_b64url_val((unsigned char)in[i]);
        int v1 = sh_b64url_val((unsigned char)in[i + 1u]);
        int v2 = sh_b64url_val((unsigned char)in[i + 2u]);
        if ((v0 | v1 | v2) < 0) return false;
        /* Canonical check: lower 2 trailing bits of v2 MUST be 0 */
        if ((v2 & 0x03) != 0) return false;
        uint32_t v = ((uint32_t)v0 << 10) | ((uint32_t)v1 << 4) | ((uint32_t)v2 >> 2);
        out[o++] = (uint8_t)(v >> 8);
        out[o++] = (uint8_t)(v);
    }

    if (out_len) *out_len = o;
    return true;
}

/* =========================================================================
 * CSPRNG (Linux getrandom() with /dev/urandom fallback)
 * ========================================================================= */

SH_API bool sh_random_bytes(uint8_t *out, size_t len) {
    if (len == 0) return true;
    if (!out) return false;

    size_t got = 0;

#if defined(__linux__)
    bool use_urandom = false;
    while (got < len) {
        ssize_t n = getrandom(out + got, len - got, 0);
        if (n > 0) {
            got += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == ENOSYS) {
            use_urandom = true;
            break;
        }
        return false;
    }
    if (!use_urandom) return true;
#endif

    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    while (got < len) {
        ssize_t n = read(fd, out + got, len - got);
        if (n > 0) {
            got += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        close(fd);
        return false;
    }
    close(fd);
    return true;
}
