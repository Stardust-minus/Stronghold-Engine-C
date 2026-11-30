#define _GNU_SOURCE

#include "stronghold/sh_cluster.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* =========================================================================
 * Internal Validation & Utility Helpers
 * ========================================================================= */

static void sh_zero_mem(void *ptr, size_t len) {
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len--) {
        *p++ = 0;
    }
}

static bool sh_store_hmac_key(
    uint8_t dst[SH_SHA256_BLOCK_SIZE], size_t *dst_len,
    const uint8_t *key, size_t key_len) {
    if (!key || key_len < SH_SHA256_DIGEST_SIZE) return false;
    memset(dst, 0, SH_SHA256_BLOCK_SIZE);
    if (key_len > SH_SHA256_BLOCK_SIZE) {
        sh_sha256(key, key_len, dst);
        *dst_len = SH_SHA256_DIGEST_SIZE;
    } else {
        memcpy(dst, key, key_len);
        *dst_len = key_len;
    }
    return true;
}

static inline bool is_ascii_alnum(unsigned char c) {
    return (c >= 'A' && c <= 'Z') ||
           (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9');
}

/* Matches ^[A-Za-z0-9_-][A-Za-z0-9_.:-]*$ with 1 <= len <= max_len */
static bool is_safe_id_n(const char *s, size_t len, size_t max_len) {
    if (!s || len == 0 || len > max_len) return false;
    unsigned char c0 = (unsigned char)s[0];
    if (!is_ascii_alnum(c0) && c0 != '_' && c0 != '-') return false;
    for (size_t i = 1; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!is_ascii_alnum(c) && c != '_' && c != '.' && c != ':' && c != '-') {
            return false;
        }
    }
    return true;
}

static bool is_safe_id(const char *s, size_t max_len) {
    if (!s) return false;
    size_t len = strnlen(s, max_len + 1u);
    return is_safe_id_n(s, len, max_len);
}

/* Matches link.js scope: ^[A-Za-z0-9_-][A-Za-z0-9_.-]*$ with 1 <= len <= 64 */
static bool is_link_scope(const char *s) {
    if (!s) return false;
    size_t len = strnlen(s, SH_LINK_SCOPE_MAX + 1u);
    if (len == 0 || len > SH_LINK_SCOPE_MAX) return false;
    unsigned char c0 = (unsigned char)s[0];
    if (!is_ascii_alnum(c0) && c0 != '_' && c0 != '-') return false;
    for (size_t i = 1; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!is_ascii_alnum(c) && c != '_' && c != '.' && c != '-') return false;
    }
    return true;
}

/* Matches ^[A-Za-z0-9_-]{1,16}$ */
static bool is_key_label_n(const char *s, size_t len) {
    if (!s || len == 0 || len > SH_KEY_LABEL_MAX) return false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!is_ascii_alnum(c) && c != '_' && c != '-') return false;
    }
    return true;
}

static bool is_key_label(const char *s) {
    if (!s) return false;
    return is_key_label_n(s, strnlen(s, SH_KEY_LABEL_MAX + 1u));
}

/* Matches ^(0|[1-9]\d{0,15})$ and <= SH_MAX_SAFE_INT */
static bool parse_decimal_time(const char *s, size_t len, int64_t *out) {
    if (!s || len == 0 || len > 16u) return false;
    if (len > 1u && s[0] == '0') return false;
    uint64_t acc = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < '0' || c > '9') return false;
        acc = acc * 10u + (uint64_t)(c - '0');
        if (acc > (uint64_t)SH_MAX_SAFE_INT) return false;
    }
    *out = (int64_t)acc;
    return true;
}

/* Matches ^(0|[1-9]\d?)$ (0..99) */
static bool parse_small_uint(const char *s, size_t len, uint8_t *out) {
    if (!s || len == 0 || len > 2u) return false;
    if (len == 2u && s[0] == '0') return false;
    uint32_t acc = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < '0' || c > '9') return false;
        acc = acc * 10u + (uint32_t)(c - '0');
    }
    if (acc > 99u) return false;
    *out = (uint8_t)acc;
    return true;
}

/* Matches ^[a-z0-9]{1,32}(?:@[A-Za-z0-9_]{1,16})?$ */
static bool is_valid_ver_n(const char *s, size_t len) {
    if (!s || len == 0 || len > 49u) return false;
    size_t i = 0;
    while (i < len && s[i] != '@') {
        unsigned char c = (unsigned char)s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) return false;
        i++;
    }
    if (i == 0 || i > 32u) return false;
    if (i == len) return true;
    /* s[i] == '@' */
    i++;
    size_t tag_len = len - i;
    if (tag_len == 0 || tag_len > 16u) return false;
    for (; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!is_ascii_alnum(c) && c != '_') return false;
    }
    return true;
}

static bool is_valid_diff_n(const char *s, size_t len) {
    return (len == 5u && memcmp(s, "FUNNY", 5u) == 0) ||
           (len == 6u && memcmp(s, "NORMAL", 6u) == 0) ||
           (len == 4u && memcmp(s, "HARD", 4u) == 0) ||
           (len == 5u && memcmp(s, "ABYSS", 5u) == 0);
}

static bool is_canonical_b16_n(const char *s, size_t len) {
    if (!s || len != 22u) return false;
    uint8_t tmp[16];
    size_t dec = 0;
    return sh_b64url_decode(s, len, tmp, sizeof(tmp), &dec) && dec == 16u;
}

static bool is_canonical_b12_n(const char *s, size_t len) {
    if (!s || len != 16u) return false;
    uint8_t tmp[12];
    size_t dec = 0;
    return sh_b64url_decode(s, len, tmp, sizeof(tmp), &dec) && dec == 12u;
}

static bool decode_canonical_mac_n(const char *s, size_t len, uint8_t out[32]) {
    if (!s || len != 43u) return false;
    size_t dec = 0;
    return sh_b64url_decode(s, len, out, 32u, &dec) && dec == 32u;
}

static bool is_valid_utf8(const uint8_t *buf, size_t len) {
    size_t i = 0;
    while (i < len) {
        uint8_t c = buf[i];
        if (c <= 0x7Fu) {
            i++;
        } else if (c >= 0xC2u && c <= 0xDFu) {
            if (i + 1u >= len) return false;
            if ((buf[i + 1u] & 0xC0u) != 0x80u) return false;
            i += 2u;
        } else if (c == 0xE0u) {
            if (i + 2u >= len) return false;
            if (buf[i + 1u] < 0xA0u || buf[i + 1u] > 0xBFu ||
                (buf[i + 2u] & 0xC0u) != 0x80u) return false;
            i += 3u;
        } else if ((c >= 0xE1u && c <= 0xECu) || (c >= 0xEEu && c <= 0xEFu)) {
            if (i + 2u >= len) return false;
            if ((buf[i + 1u] & 0xC0u) != 0x80u ||
                (buf[i + 2u] & 0xC0u) != 0x80u) return false;
            i += 3u;
        } else if (c == 0xEDu) {
            /* Reject UTF-16 surrogates U+D800..U+DFFF */
            if (i + 2u >= len) return false;
            if (buf[i + 1u] < 0x80u || buf[i + 1u] > 0x9Fu ||
                (buf[i + 2u] & 0xC0u) != 0x80u) return false;
            i += 3u;
        } else if (c == 0xF0u) {
            if (i + 3u >= len) return false;
            if (buf[i + 1u] < 0x90u || buf[i + 1u] > 0xBFu ||
                (buf[i + 2u] & 0xC0u) != 0x80u ||
                (buf[i + 3u] & 0xC0u) != 0x80u) return false;
            i += 4u;
        } else if (c >= 0xF1u && c <= 0xF3u) {
            if (i + 3u >= len) return false;
            if ((buf[i + 1u] & 0xC0u) != 0x80u ||
                (buf[i + 2u] & 0xC0u) != 0x80u ||
                (buf[i + 3u] & 0xC0u) != 0x80u) return false;
            i += 4u;
        } else if (c == 0xF4u) {
            if (i + 3u >= len) return false;
            if (buf[i + 1u] < 0x80u || buf[i + 1u] > 0x8Fu ||
                (buf[i + 2u] & 0xC0u) != 0x80u ||
                (buf[i + 3u] & 0xC0u) != 0x80u) return false;
            i += 4u;
        } else {
            return false;
        }
    }
    return true;
}

/* =========================================================================
 * B1. Admission Tickets (exact match to server/cluster/tickets.js)
 * ========================================================================= */

static bool ticket_claims_valid(const ShTicketClaims *c) {
    if (!c) return false;
    if (!is_safe_id(c->session_id, SH_TICKET_MAX_STR)) return false;
    if (!is_safe_id(c->room_code, SH_TICKET_MAX_STR)) return false;
    if (!is_safe_id(c->assignment_id, SH_TICKET_MAX_STR)) return false;
    if (!is_safe_id(c->node_id, SH_TICKET_MAX_STR)) return false;
    if (strcmp(c->role, "player") != 0 && strcmp(c->role, "spectator") != 0) return false;
    if (!is_safe_id(c->build, SH_TICKET_MAX_STR)) return false;
    if (c->protocol <= 0 || c->protocol > SH_MAX_SAFE_INT) return false;
    return true;
}

static size_t ticket_format_canonical_json(
    const ShTicketPayload *p, char *out, size_t out_cap) {
    int n = snprintf(
        out, out_cap,
        "{\"v\":%" PRId64 ",\"iss\":\"%s\",\"iat\":%" PRId64 ",\"exp\":%" PRId64
        ",\"jti\":\"%s\",\"sessionId\":\"%s\",\"roomCode\":\"%s\""
        ",\"assignmentId\":\"%s\",\"nodeId\":\"%s\",\"role\":\"%s\""
        ",\"build\":\"%s\",\"protocol\":%" PRId64 "}",
        p->v, p->iss, p->iat, p->exp, p->jti,
        p->claims.session_id, p->claims.room_code,
        p->claims.assignment_id, p->claims.node_id,
        p->claims.role, p->claims.build, p->claims.protocol);
    if (n <= 0 || (size_t)n >= out_cap) return 0;
    return (size_t)n;
}

SH_API bool sh_ticket_authority_init(
    ShTicketAuthority *auth,
    const uint8_t *key, size_t key_len,
    const char *issuer,
    int64_t ttl_ms,
    int64_t future_skew_ms) {
    if (!auth) return false;
    memset(auth, 0, sizeof(*auth));

    const char *iss = issuer ? issuer : SH_TICKET_DEFAULT_ISSUER;
    if (!is_safe_id(iss, SH_TICKET_MAX_STR)) return false;
    if (ttl_ms <= 0 || ttl_ms > SH_MAX_SAFE_INT) return false;
    if (future_skew_ms < 0 || future_skew_ms > SH_TICKET_MAX_FUTURE_SKEW_MS) return false;
    if (!sh_store_hmac_key(auth->key, &auth->key_len, key, key_len)) return false;

    size_t iss_len = strlen(iss);
    memcpy(auth->issuer, iss, iss_len + 1u);
    auth->ttl_ms = ttl_ms;
    auth->future_skew_ms = future_skew_ms;
    return true;
}

SH_API size_t sh_ticket_sign(
    const ShTicketAuthority *auth,
    const ShTicketClaims *claims,
    int64_t now_ms,
    const char *opt_jti,
    char *out_token, size_t out_cap) {
    if (!auth || auth->key_len < SH_SHA256_DIGEST_SIZE || !out_token || out_cap == 0) return 0;
    if (!ticket_claims_valid(claims)) return 0;
    if (now_ms < 0 || now_ms > SH_MAX_SAFE_INT - auth->ttl_ms) return 0;

    ShTicketPayload payload;
    memset(&payload, 0, sizeof(payload));
    payload.v = 1;
    memcpy(payload.iss, auth->issuer, sizeof(payload.iss));
    payload.iat = now_ms;
    payload.exp = now_ms + auth->ttl_ms;
    payload.claims = *claims;

    if (opt_jti) {
        size_t jlen = strnlen(opt_jti, SH_TICKET_JTI_LEN + 1u);
        if (!is_canonical_b16_n(opt_jti, jlen)) return 0;
        memcpy(payload.jti, opt_jti, SH_TICKET_JTI_LEN + 1u);
    } else {
        uint8_t rnd[16];
        if (!sh_random_bytes(rnd, sizeof(rnd))) return 0;
        if (sh_b64url_encode(rnd, sizeof(rnd), payload.jti, sizeof(payload.jti)) != SH_TICKET_JTI_LEN) {
            return 0;
        }
    }

    char json_buf[3072];
    size_t json_len = ticket_format_canonical_json(&payload, json_buf, sizeof(json_buf));
    if (json_len == 0) return 0;

    char body_buf[SH_TICKET_MAX_BYTES + 1u];
    size_t body_len = sh_b64url_encode(
        (const uint8_t *)json_buf, json_len, body_buf, sizeof(body_buf));
    if (body_len == 0) return 0;

    size_t total_len = body_len + 1u + SH_TICKET_SIG_LEN;
    if (total_len > SH_TICKET_MAX_BYTES || total_len + 1u > out_cap) return 0;

    uint8_t mac[SH_SHA256_DIGEST_SIZE];
    sh_hmac_sha256(auth->key, auth->key_len, (const uint8_t *)body_buf, body_len, mac);

    char sig_buf[SH_TICKET_SIG_LEN + 1u];
    if (sh_b64url_encode(mac, sizeof(mac), sig_buf, sizeof(sig_buf)) != SH_TICKET_SIG_LEN) {
        return 0;
    }

    memcpy(out_token, body_buf, body_len);
    out_token[body_len] = '.';
    memcpy(out_token + body_len + 1u, sig_buf, SH_TICKET_SIG_LEN);
    out_token[total_len] = '\0';
    return total_len;
}

static bool ticket_expect_lit(
    const char *buf, size_t len, size_t *pos, const char *lit) {
    size_t n = strlen(lit);
    if (*pos + n > len) return false;
    if (memcmp(buf + *pos, lit, n) != 0) return false;
    *pos += n;
    return true;
}

static bool ticket_read_quoted_str(
    const char *buf, size_t len, size_t *pos, char *dst, size_t dst_cap) {
    size_t start = *pos;
    size_t i = start;
    while (i < len && buf[i] != '"') {
        if ((unsigned char)buf[i] < 0x20u || buf[i] == '\\') return false;
        i++;
    }
    if (i >= len || buf[i] != '"') return false;
    size_t slen = i - start;
    if (slen == 0 || slen >= dst_cap) return false;
    memcpy(dst, buf + start, slen);
    dst[slen] = '\0';
    *pos = i; /* stops at closing quote */
    return true;
}

static bool ticket_read_uint(
    const char *buf, size_t len, size_t *pos, int64_t *out) {
    size_t start = *pos;
    size_t i = start;
    while (i < len && buf[i] >= '0' && buf[i] <= '9') {
        i++;
    }
    size_t n = i - start;
    if (!parse_decimal_time(buf + start, n, out)) return false;
    *pos = i;
    return true;
}

SH_API bool sh_ticket_verify(
    const ShTicketAuthority *auth,
    const char *token, size_t token_len,
    const ShTicketClaims *expected,
    int64_t now_ms,
    ShTicketPayload *out_payload) {
    if (!auth || auth->key_len < SH_SHA256_DIGEST_SIZE || !token || !expected) return false;
    if (token_len == 0 || token_len > SH_TICKET_MAX_BYTES) return false;
    if (now_ms < 0 || now_ms > SH_MAX_SAFE_INT) return false;

    /* Find single '.' separator */
    size_t sep = 0;
    bool found_sep = false;
    for (size_t i = 0; i < token_len; i++) {
        if (token[i] == '.') {
            if (found_sep) return false;
            sep = i;
            found_sep = true;
        }
    }
    if (!found_sep || sep == 0) return false;

    const char *body = token;
    size_t body_len = sep;
    const char *sig = token + sep + 1u;
    size_t sig_len = token_len - sep - 1u;
    if (sig_len != SH_TICKET_SIG_LEN) return false;

    /* Strict canonical base64url decode of signature and body */
    uint8_t sig_bytes[SH_SHA256_DIGEST_SIZE];
    if (!decode_canonical_mac_n(sig, sig_len, sig_bytes)) return false;

    uint8_t payload_bytes[SH_TICKET_MAX_BYTES];
    size_t payload_len = 0;
    if (!sh_b64url_decode(body, body_len, payload_bytes, sizeof(payload_bytes), &payload_len)) {
        return false;
    }
    if (payload_len == 0) return false;

    /* Constant-time HMAC-SHA256 verification over ASCII base64url body */
    uint8_t expected_mac[SH_SHA256_DIGEST_SIZE];
    sh_hmac_sha256(auth->key, auth->key_len, (const uint8_t *)body, body_len, expected_mac);
    if (!sh_ct_equal(sig_bytes, expected_mac, SH_SHA256_DIGEST_SIZE)) return false;

    /* Strict exact-order canonical JSON parse (zero extra whitespace/keys) */
    const char *js = (const char *)payload_bytes;
    size_t pos = 0;
    ShTicketPayload p;
    memset(&p, 0, sizeof(p));

    if (!ticket_expect_lit(js, payload_len, &pos, "{\"v\":")) return false;
    if (!ticket_read_uint(js, payload_len, &pos, &p.v)) return false;
    if (p.v != 1) return false;

    if (!ticket_expect_lit(js, payload_len, &pos, ",\"iss\":\"")) return false;
    if (!ticket_read_quoted_str(js, payload_len, &pos, p.iss, sizeof(p.iss))) return false;
    if (!ticket_expect_lit(js, payload_len, &pos, "\",\"iat\":")) return false;
    if (!ticket_read_uint(js, payload_len, &pos, &p.iat)) return false;

    if (!ticket_expect_lit(js, payload_len, &pos, ",\"exp\":")) return false;
    if (!ticket_read_uint(js, payload_len, &pos, &p.exp)) return false;

    if (!ticket_expect_lit(js, payload_len, &pos, ",\"jti\":\"")) return false;
    if (!ticket_read_quoted_str(js, payload_len, &pos, p.jti, sizeof(p.jti))) return false;

    if (!ticket_expect_lit(js, payload_len, &pos, "\",\"sessionId\":\"")) return false;
    if (!ticket_read_quoted_str(js, payload_len, &pos, p.claims.session_id, sizeof(p.claims.session_id))) return false;

    if (!ticket_expect_lit(js, payload_len, &pos, "\",\"roomCode\":\"")) return false;
    if (!ticket_read_quoted_str(js, payload_len, &pos, p.claims.room_code, sizeof(p.claims.room_code))) return false;

    if (!ticket_expect_lit(js, payload_len, &pos, "\",\"assignmentId\":\"")) return false;
    if (!ticket_read_quoted_str(js, payload_len, &pos, p.claims.assignment_id, sizeof(p.claims.assignment_id))) return false;

    if (!ticket_expect_lit(js, payload_len, &pos, "\",\"nodeId\":\"")) return false;
    if (!ticket_read_quoted_str(js, payload_len, &pos, p.claims.node_id, sizeof(p.claims.node_id))) return false;

    if (!ticket_expect_lit(js, payload_len, &pos, "\",\"role\":\"")) return false;
    if (!ticket_read_quoted_str(js, payload_len, &pos, p.claims.role, sizeof(p.claims.role))) return false;

    if (!ticket_expect_lit(js, payload_len, &pos, "\",\"build\":\"")) return false;
    if (!ticket_read_quoted_str(js, payload_len, &pos, p.claims.build, sizeof(p.claims.build))) return false;

    if (!ticket_expect_lit(js, payload_len, &pos, "\",\"protocol\":")) return false;
    if (!ticket_read_uint(js, payload_len, &pos, &p.claims.protocol)) return false;

    if (!ticket_expect_lit(js, payload_len, &pos, "}")) return false;
    if (pos != payload_len) return false;

    /* Semantic & field validation */
    if (!ticket_claims_valid(&p.claims)) return false;
    if (strcmp(p.iss, auth->issuer) != 0) return false;
    if (p.iat < 0 || p.exp <= p.iat || (p.exp - p.iat) > auth->ttl_ms) return false;
    if (!is_canonical_b16_n(p.jti, strlen(p.jti))) return false;

    /* Exact canonical re-serialization byte equality */
    char re_json[3072];
    size_t re_json_len = ticket_format_canonical_json(&p, re_json, sizeof(re_json));
    if (re_json_len != payload_len || memcmp(re_json, payload_bytes, payload_len) != 0) {
        return false;
    }
    char re_b64[SH_TICKET_MAX_BYTES + 1u];
    size_t re_b64_len = sh_b64url_encode(
        (const uint8_t *)re_json, re_json_len, re_b64, sizeof(re_b64));
    if (re_b64_len != body_len || memcmp(re_b64, body, body_len) != 0) {
        return false;
    }

    /* Live expected claims match */
    if (!ticket_claims_valid(expected)) return false;
    if (strcmp(expected->session_id, p.claims.session_id) != 0 ||
        strcmp(expected->room_code, p.claims.room_code) != 0 ||
        strcmp(expected->assignment_id, p.claims.assignment_id) != 0 ||
        strcmp(expected->node_id, p.claims.node_id) != 0 ||
        strcmp(expected->role, p.claims.role) != 0 ||
        strcmp(expected->build, p.claims.build) != 0 ||
        expected->protocol != p.claims.protocol) {
        return false;
    }

    /* Clock skew & strict expiry check: iat - now <= futureSkewMs && now < exp */
    if (p.iat > now_ms && (p.iat - now_ms) > auth->future_skew_ms) return false;
    if (p.exp <= now_ms) return false;

    if (out_payload) *out_payload = p;
    return true;
}

/* =========================================================================
 * B2. Bounded Single-Use Replay Nonce Cache (Backward-Shift Linear Probing)
 * ========================================================================= */

static uint64_t nonce_hash64(const uint8_t nonce16[16]) {
    uint64_t h0 = 0, h1 = 0;
    memcpy(&h0, nonce16, 8);
    memcpy(&h1, nonce16 + 8, 8);
    uint64_t h = h0 ^ (h1 * UINT64_C(0x9e3779b97f4a7c15));
    h ^= h >> 30;
    h *= UINT64_C(0xbf58476d1ce4e5b9);
    h ^= h >> 27;
    h *= UINT64_C(0x94d049bb133111eb);
    h ^= h >> 31;
    return h;
}

static size_t next_pow2(size_t n) {
    if (n <= 64u) return 64u;
    n--;
    n |= n >> 1;
    n |= n >> 2;
    n |= n >> 4;
    n |= n >> 8;
    n |= n >> 16;
    if (sizeof(size_t) >= 8u) n |= n >> 32;
    return n + 1u;
}

SH_API bool sh_nonce_cache_init(
    ShNonceCache *cache, size_t capacity, int64_t max_age_ms, int64_t max_future_ms) {
    if (!cache) return false;
    memset(cache, 0, sizeof(*cache));
    if (max_age_ms < 1 || max_age_ms > SH_RPC_MAX_AGE_MS) return false;
    if (max_future_ms < 0 || max_future_ms > SH_RPC_MAX_FUTURE_MS) return false;

    size_t cap = capacity == 0 ? SH_NONCE_DEFAULT_CAPACITY : next_pow2(capacity);
    if (cap > (1u << 20)) cap = (1u << 20);

    ShNonceEntry *entries = (ShNonceEntry *)calloc(cap, sizeof(ShNonceEntry));
    if (!entries) return false;

    cache->entries = entries;
    cache->capacity = cap;
    cache->count = 0;
    cache->tombstones = 0;
    cache->max_age_ms = max_age_ms;
    cache->max_future_ms = max_future_ms;
    return true;
}

SH_API void sh_nonce_cache_destroy(ShNonceCache *cache) {
    if (!cache) return;
    free(cache->entries);
    memset(cache, 0, sizeof(*cache));
}

static void nonce_delete_at(ShNonceCache *cache, size_t hole) {
    size_t mask = cache->capacity - 1u;
    size_t j = (hole + 1u) & mask;
    while (cache->entries[j].state == 1u) {
        size_t home = (size_t)(nonce_hash64(cache->entries[j].nonce) & mask);
        size_t dist_hole = (hole - home) & mask;
        size_t dist_j    = (j - home) & mask;
        if (dist_hole < dist_j) {
            cache->entries[hole] = cache->entries[j];
            hole = j;
        }
        j = (j + 1u) & mask;
    }
    cache->entries[hole].state = 0u;
    if (cache->count > 0) cache->count--;
}

SH_API size_t sh_nonce_cache_sweep(ShNonceCache *cache, int64_t now_ms) {
    if (!cache || !cache->entries || cache->count == 0) return 0;

    /* Two passes guarantee entries shifted across index wrap-around are also checked */
    for (int pass = 0; pass < 2; pass++) {
        bool wrapped = false;
        size_t i = 0;
        while (i < cache->capacity) {
            if (cache->entries[i].state == 1u && cache->entries[i].expires_at_ms <= now_ms) {
                if (i == cache->capacity - 1u) wrapped = true;
                nonce_delete_at(cache, i);
                /* Do not increment i: backward-shift may have moved a new entry into slot i */
                continue;
            }
            i++;
        }
        if (!wrapped) break;
    }
    return cache->count;
}

SH_API bool sh_nonce_cache_check_and_insert(
    ShNonceCache *cache, const uint8_t nonce16[16], int64_t now_ms, int64_t expires_at_ms) {
    if (!cache || !cache->entries || !nonce16) return false;

    sh_nonce_cache_sweep(cache, now_ms);

    size_t mask = cache->capacity - 1u;
    size_t idx = (size_t)(nonce_hash64(nonce16) & mask);

    for (size_t step = 0; step < cache->capacity; step++) {
        ShNonceEntry *e = &cache->entries[idx];
        if (e->state == 0u) {
            /* Keep at least 1 empty slot so linear probing always terminates */
            if (cache->count + 1u >= cache->capacity) return false;
            memcpy(e->nonce, nonce16, 16u);
            e->expires_at_ms = expires_at_ms;
            e->state = 1u;
            cache->count++;
            return true;
        }
        if (e->state == 1u && memcmp(e->nonce, nonce16, 16u) == 0) {
            return false; /* Replay detected */
        }
        idx = (idx + 1u) & mask;
    }
    return false;
}

/* =========================================================================
 * B3. Private HTTP RPC Auth (stronghold-rpc-v1, exact match to rpc.js)
 * ========================================================================= */

static size_t rpc_body_limit(const char *path) {
    if (!path) return 0;
    if (strcmp(path, SH_RPC_PATH) == 0) return SH_RPC_MAX_BYTES;
    if (strcmp(path, SH_RPC_PREPARE_PATH) == 0) return SH_RPC_PREPARE_MAX_BYTES;
    return 0;
}

static bool rpc_compute_mac(
    const ShRpcAuth *auth,
    const char *path,
    const char *time_str,
    const char *nonce_hex,
    const uint8_t *body, size_t body_len,
    uint8_t out_mac[SH_SHA256_DIGEST_SIZE]) {
    uint8_t body_hash[SH_SHA256_DIGEST_SIZE];
    sh_sha256(body, body_len, body_hash);

    char body_hex[SH_SHA256_HEX_SIZE + 1u];
    sh_hex_encode(body_hash, sizeof(body_hash), body_hex, sizeof(body_hex));

    /* stronghold-rpc-v1\nPOST\n<path>\n<scope>\n<timestamp>\n<nonce>\n<sha256_hex> */
    char msg[512];
    int n = snprintf(
        msg, sizeof(msg),
        "stronghold-rpc-v1\nPOST\n%s\n%s\n%s\n%s\n%s",
        path, auth->scope, time_str, nonce_hex, body_hex);
    if (n <= 0 || (size_t)n >= sizeof(msg)) return false;

    sh_hmac_sha256(auth->key, auth->key_len, (const uint8_t *)msg, (size_t)n, out_mac);
    return true;
}

SH_API bool sh_rpc_auth_init(
    ShRpcAuth *auth,
    const uint8_t *key, size_t key_len,
    const char *scope,
    int64_t max_age_ms,
    int64_t max_future_ms,
    size_t nonce_cap) {
    if (!auth) return false;
    memset(auth, 0, sizeof(*auth));

    if (!is_safe_id(scope, SH_TICKET_MAX_STR)) return false;
    if (max_age_ms == 0) max_age_ms = SH_RPC_DEFAULT_MAX_AGE_MS;
    if (max_age_ms < 1 || max_age_ms > SH_RPC_MAX_AGE_MS) return false;
    if (max_future_ms < 0 || max_future_ms > SH_RPC_MAX_FUTURE_MS) return false;
    if (!sh_store_hmac_key(auth->key, &auth->key_len, key, key_len)) return false;
    if (!sh_nonce_cache_init(&auth->nonces, nonce_cap, max_age_ms, max_future_ms)) {
        sh_zero_mem(auth, sizeof(*auth));
        return false;
    }

    size_t slen = strlen(scope);
    memcpy(auth->scope, scope, slen + 1u);
    auth->max_age_ms = max_age_ms;
    auth->max_future_ms = max_future_ms;
    return true;
}

SH_API void sh_rpc_auth_destroy(ShRpcAuth *auth) {
    if (!auth) return;
    sh_nonce_cache_destroy(&auth->nonces);
    sh_zero_mem(auth, sizeof(*auth));
}

SH_API bool sh_rpc_sign(
    const ShRpcAuth *auth,
    const char *path,
    const uint8_t *body, size_t body_len,
    int64_t now_ms,
    const char *opt_nonce_hex,
    ShRpcHeaders *out_headers) {
    if (!auth || auth->key_len < SH_SHA256_DIGEST_SIZE || !out_headers) return false;
    if (now_ms < 0 || now_ms > SH_MAX_SAFE_INT) return false;

    const char *p = path ? path : SH_RPC_PATH;
    size_t limit = rpc_body_limit(p);
    if (limit == 0 || body_len > limit) return false;
    if (body_len > 0 && !body) return false;

    memset(out_headers, 0, sizeof(*out_headers));
    memcpy(out_headers->scope, auth->scope, sizeof(out_headers->scope));
    int tn = snprintf(out_headers->time_str, sizeof(out_headers->time_str), "%" PRId64, now_ms);
    if (tn <= 0 || (size_t)tn >= sizeof(out_headers->time_str)) return false;

    if (opt_nonce_hex) {
        uint8_t tmp[16];
        size_t dec = 0;
        if (strnlen(opt_nonce_hex, 33u) != 32u ||
            !sh_hex_decode_lower(opt_nonce_hex, 32u, tmp, sizeof(tmp), &dec) ||
            dec != 16u) {
            return false;
        }
        memcpy(out_headers->nonce, opt_nonce_hex, 33u);
    } else {
        uint8_t rnd[16];
        if (!sh_random_bytes(rnd, sizeof(rnd))) return false;
        if (sh_hex_encode(rnd, sizeof(rnd), out_headers->nonce, sizeof(out_headers->nonce)) != 32u) {
            return false;
        }
    }

    uint8_t mac[SH_SHA256_DIGEST_SIZE];
    if (!rpc_compute_mac(auth, p, out_headers->time_str, out_headers->nonce, body, body_len, mac)) {
        return false;
    }
    sh_hex_encode(mac, sizeof(mac), out_headers->signature, sizeof(out_headers->signature));
    return true;
}

SH_API bool sh_rpc_verify(
    ShRpcAuth *auth,
    const char *path,
    const ShRpcHeaders *headers,
    const uint8_t *body, size_t body_len,
    int64_t now_ms) {
    if (!auth || auth->key_len < SH_SHA256_DIGEST_SIZE || !headers) return false;
    if (now_ms < 0 || now_ms > SH_MAX_SAFE_INT) return false;

    const char *p = path ? path : SH_RPC_PATH;
    size_t limit = rpc_body_limit(p);
    if (limit == 0 || body_len > limit) return false;
    if (body_len > 0 && !body) return false;

    if (strcmp(headers->scope, auth->scope) != 0) return false;

    int64_t at = 0;
    size_t tlen = strnlen(headers->time_str, sizeof(headers->time_str));
    if (!parse_decimal_time(headers->time_str, tlen, &at)) return false;

    uint8_t nonce_bytes[16];
    size_t ndec = 0;
    if (strnlen(headers->nonce, 33u) != 32u ||
        !sh_hex_decode_lower(headers->nonce, 32u, nonce_bytes, sizeof(nonce_bytes), &ndec) ||
        ndec != 16u) {
        return false;
    }

    uint8_t sig_bytes[SH_SHA256_DIGEST_SIZE];
    size_t sdec = 0;
    if (strnlen(headers->signature, 65u) != 64u ||
        !sh_hex_decode_lower(headers->signature, 64u, sig_bytes, sizeof(sig_bytes), &sdec) ||
        sdec != SH_SHA256_DIGEST_SIZE) {
        return false;
    }

    /* Window check: at <= now + maxFutureMs && at + maxAgeMs > now */
    if (at > now_ms + auth->max_future_ms) return false;
    if (at + auth->max_age_ms <= now_ms) return false;

    /* Verify HMAC BEFORE touching replay cache */
    uint8_t expected_mac[SH_SHA256_DIGEST_SIZE];
    if (!rpc_compute_mac(auth, p, headers->time_str, headers->nonce, body, body_len, expected_mac)) {
        return false;
    }
    if (!sh_ct_equal(sig_bytes, expected_mac, SH_SHA256_DIGEST_SIZE)) return false;

    return sh_nonce_cache_check_and_insert(
        &auth->nonces, nonce_bytes, now_ms, at + auth->max_age_ms);
}

/* =========================================================================
 * B4. Multiplexed Ingress Link Mutual Auth (stronghold-link-v1)
 * ========================================================================= */

static bool link_compute_req_mac(
    const ShLinkAuth *auth,
    const char *time_str,
    const char *nonce_hex,
    uint8_t out_mac[SH_SHA256_DIGEST_SIZE]) {
    /* stronghold-link-v1\nGET\n/_cluster/link\n<scope>\n<time>\n<nonce>\n */
    char msg[256];
    int n = snprintf(
        msg, sizeof(msg),
        "stronghold-link-v1\nGET\n%s\n%s\n%s\n%s\n",
        SH_LINK_PATH, auth->scope, time_str, nonce_hex);
    if (n <= 0 || (size_t)n >= sizeof(msg)) return false;
    sh_hmac_sha256(auth->key, auth->key_len, (const uint8_t *)msg, (size_t)n, out_mac);
    return true;
}

static bool link_compute_accept_mac(
    const ShLinkAuth *auth,
    const char *nonce_hex,
    uint8_t out_mac[SH_SHA256_DIGEST_SIZE]) {
    /* stronghold-link-v1-accept\n<scope>\n<nonce>\n */
    char msg[256];
    int n = snprintf(
        msg, sizeof(msg),
        "stronghold-link-v1-accept\n%s\n%s\n",
        auth->scope, nonce_hex);
    if (n <= 0 || (size_t)n >= sizeof(msg)) return false;
    sh_hmac_sha256(auth->key, auth->key_len, (const uint8_t *)msg, (size_t)n, out_mac);
    return true;
}

SH_API bool sh_link_auth_init(
    ShLinkAuth *auth,
    const uint8_t *key, size_t key_len,
    const char *scope,
    int64_t max_age_ms,
    int64_t max_future_ms,
    size_t nonce_cap) {
    if (!auth) return false;
    memset(auth, 0, sizeof(*auth));

    if (!is_link_scope(scope)) return false;
    if (max_age_ms == 0) max_age_ms = SH_RPC_DEFAULT_MAX_AGE_MS;
    if (max_age_ms < 1 || max_age_ms > SH_RPC_MAX_AGE_MS) return false;
    if (max_future_ms < 0 || max_future_ms > SH_RPC_MAX_FUTURE_MS) return false;
    if (!sh_store_hmac_key(auth->key, &auth->key_len, key, key_len)) return false;
    if (!sh_nonce_cache_init(&auth->nonces, nonce_cap, max_age_ms, max_future_ms)) {
        sh_zero_mem(auth, sizeof(*auth));
        return false;
    }

    size_t slen = strlen(scope);
    memcpy(auth->scope, scope, slen + 1u);
    auth->max_age_ms = max_age_ms;
    auth->max_future_ms = max_future_ms;
    return true;
}

SH_API void sh_link_auth_destroy(ShLinkAuth *auth) {
    if (!auth) return;
    sh_nonce_cache_destroy(&auth->nonces);
    sh_zero_mem(auth, sizeof(*auth));
}

SH_API bool sh_link_sign(
    const ShLinkAuth *auth,
    int64_t now_ms,
    const char *opt_nonce_hex,
    ShRpcHeaders *out_headers) {
    if (!auth || auth->key_len < SH_SHA256_DIGEST_SIZE || !out_headers) return false;
    if (now_ms < 0 || now_ms > SH_MAX_SAFE_INT) return false;

    memset(out_headers, 0, sizeof(*out_headers));
    memcpy(out_headers->scope, auth->scope, strlen(auth->scope) + 1u);
    int tn = snprintf(out_headers->time_str, sizeof(out_headers->time_str), "%" PRId64, now_ms);
    if (tn <= 0 || (size_t)tn >= sizeof(out_headers->time_str)) return false;

    if (opt_nonce_hex) {
        uint8_t tmp[16];
        size_t dec = 0;
        if (strnlen(opt_nonce_hex, 33u) != 32u ||
            !sh_hex_decode_lower(opt_nonce_hex, 32u, tmp, sizeof(tmp), &dec) ||
            dec != 16u) {
            return false;
        }
        memcpy(out_headers->nonce, opt_nonce_hex, 33u);
    } else {
        uint8_t rnd[16];
        if (!sh_random_bytes(rnd, sizeof(rnd))) return false;
        if (sh_hex_encode(rnd, sizeof(rnd), out_headers->nonce, sizeof(out_headers->nonce)) != 32u) {
            return false;
        }
    }

    uint8_t mac[SH_SHA256_DIGEST_SIZE];
    if (!link_compute_req_mac(auth, out_headers->time_str, out_headers->nonce, mac)) {
        return false;
    }
    sh_hex_encode(mac, sizeof(mac), out_headers->signature, sizeof(out_headers->signature));
    return true;
}

SH_API bool sh_link_verify(
    ShLinkAuth *auth,
    const ShRpcHeaders *headers,
    int64_t now_ms,
    char out_nonce[33]) {
    if (!auth || auth->key_len < SH_SHA256_DIGEST_SIZE || !headers) return false;
    if (now_ms < 0 || now_ms > SH_MAX_SAFE_INT) return false;

    if (strcmp(headers->scope, auth->scope) != 0) return false;

    int64_t at = 0;
    size_t tlen = strnlen(headers->time_str, sizeof(headers->time_str));
    if (!parse_decimal_time(headers->time_str, tlen, &at)) return false;

    uint8_t nonce_bytes[16];
    size_t ndec = 0;
    if (strnlen(headers->nonce, 33u) != 32u ||
        !sh_hex_decode_lower(headers->nonce, 32u, nonce_bytes, sizeof(nonce_bytes), &ndec) ||
        ndec != 16u) {
        return false;
    }

    uint8_t sig_bytes[SH_SHA256_DIGEST_SIZE];
    size_t sdec = 0;
    if (strnlen(headers->signature, 65u) != 64u ||
        !sh_hex_decode_lower(headers->signature, 64u, sig_bytes, sizeof(sig_bytes), &sdec) ||
        sdec != SH_SHA256_DIGEST_SIZE) {
        return false;
    }

    if (at > now_ms + auth->max_future_ms) return false;
    if (at + auth->max_age_ms <= now_ms) return false;

    uint8_t expected_mac[SH_SHA256_DIGEST_SIZE];
    if (!link_compute_req_mac(auth, headers->time_str, headers->nonce, expected_mac)) {
        return false;
    }
    if (!sh_ct_equal(sig_bytes, expected_mac, SH_SHA256_DIGEST_SIZE)) return false;

    if (!sh_nonce_cache_check_and_insert(
            &auth->nonces, nonce_bytes, now_ms, at + auth->max_age_ms)) {
        return false;
    }

    if (out_nonce) memcpy(out_nonce, headers->nonce, 33u);
    return true;
}

SH_API bool sh_link_proof(
    const ShLinkAuth *auth, const char *nonce, char out_proof[65]) {
    if (!auth || auth->key_len < SH_SHA256_DIGEST_SIZE || !nonce || !out_proof) return false;
    uint8_t tmp[16];
    size_t dec = 0;
    if (strnlen(nonce, 33u) != 32u ||
        !sh_hex_decode_lower(nonce, 32u, tmp, sizeof(tmp), &dec) ||
        dec != 16u) {
        return false;
    }
    uint8_t mac[SH_SHA256_DIGEST_SIZE];
    if (!link_compute_accept_mac(auth, nonce, mac)) return false;
    sh_hex_encode(mac, sizeof(mac), out_proof, 65u);
    return true;
}

SH_API bool sh_link_verify_proof(
    const ShLinkAuth *auth, const char *nonce, const char *proof) {
    if (!auth || auth->key_len < SH_SHA256_DIGEST_SIZE || !nonce || !proof) return false;
    uint8_t tmp[16];
    size_t dec = 0;
    if (strnlen(nonce, 33u) != 32u ||
        !sh_hex_decode_lower(nonce, 32u, tmp, sizeof(tmp), &dec) ||
        dec != 16u) {
        return false;
    }
    uint8_t proof_bytes[SH_SHA256_DIGEST_SIZE];
    size_t pdec = 0;
    if (strnlen(proof, 65u) != 64u ||
        !sh_hex_decode_lower(proof, 64u, proof_bytes, sizeof(proof_bytes), &pdec) ||
        pdec != SH_SHA256_DIGEST_SIZE) {
        return false;
    }
    uint8_t expected[SH_SHA256_DIGEST_SIZE];
    if (!link_compute_accept_mac(auth, nonce, expected)) return false;
    return sh_ct_equal(proof_bytes, expected, SH_SHA256_DIGEST_SIZE);
}

/* =========================================================================
 * B5. OnlineLimit Hot-Reload File Watcher (exact match to onlineLimit.js)
 * ========================================================================= */

static void ol_skip_ws(const char *s, size_t len, size_t *pos) {
    while (*pos < len) {
        char c = s[*pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            (*pos)++;
        } else {
            break;
        }
    }
}

static bool ol_parse_int(const char *s, size_t len, size_t *pos, int32_t max_val, int32_t *out) {
    if (*pos >= len) return false;
    char c0 = s[*pos];
    if (c0 < '0' || c0 > '9') return false; /* rejects booleans, strings, negatives, null, etc. */

    size_t start = *pos;
    if (c0 == '0') {
        (*pos)++;
        /* Reject leading zero like 01 */
        if (*pos < len && s[*pos] >= '0' && s[*pos] <= '9') return false;
    } else {
        while (*pos < len && s[*pos] >= '0' && s[*pos] <= '9') {
            (*pos)++;
        }
    }
    /* Reject floats or scientific notation */
    if (*pos < len && (s[*pos] == '.' || s[*pos] == 'e' || s[*pos] == 'E')) {
        return false;
    }

    size_t digits = *pos - start;
    if (digits == 0 || digits > 10u) return false;
    int64_t val = 0;
    for (size_t i = start; i < *pos; i++) {
        val = val * 10 + (s[i] - '0');
        if (val > (int64_t)max_val) return false;
    }
    *out = (int32_t)val;
    return true;
}

SH_API bool sh_online_limit_parse(
    const char *json, size_t json_len, ShOnlineLimitValues *out_values) {
    if (!json || !out_values) return false;

    ShOnlineLimitValues v;
    memset(&v, 0, sizeof(v));

    size_t pos = 0;
    ol_skip_ws(json, json_len, &pos);
    if (pos >= json_len || json[pos] != '{') return false;
    pos++;

    ol_skip_ws(json, json_len, &pos);
    if (pos < json_len && json[pos] == '}') {
        pos++;
        ol_skip_ws(json, json_len, &pos);
        if (pos != json_len) return false;
        *out_values = v;
        return true;
    }

    uint32_t seen_mask = 0;
    for (;;) {
        ol_skip_ws(json, json_len, &pos);
        if (pos >= json_len || json[pos] != '"') return false;
        pos++;

        size_t kstart = pos;
        while (pos < json_len && json[pos] != '"') {
            unsigned char ch = (unsigned char)json[pos];
            if (ch < 0x20u || ch == '\\') return false;
            pos++;
        }
        if (pos >= json_len || json[pos] != '"') return false;
        size_t klen = pos - kstart;
        const char *kptr = json + kstart;
        pos++;

        ol_skip_ws(json, json_len, &pos);
        if (pos >= json_len || json[pos] != ':') return false;
        pos++;
        ol_skip_ws(json, json_len, &pos);

        int32_t num = 0;
        if (klen == 5u && memcmp(kptr, "limit", 5u) == 0) {
            if (seen_mask & (1u << 0)) return false;
            seen_mask |= (1u << 0);
            if (!ol_parse_int(json, json_len, &pos, SH_ONLINE_LIMIT_MAX, &num)) return false;
            v.limit = num;
        } else if (klen == 8u && memcmp(kptr, "maxRooms", 8u) == 0) {
            if (seen_mask & (1u << 1)) return false;
            seen_mask |= (1u << 1);
            if (!ol_parse_int(json, json_len, &pos, SH_ONLINE_LIMIT_MAX, &num)) return false;
            v.max_rooms = num;
            v.has_max_rooms = 1u;
        } else if (klen == 15u && memcmp(kptr, "maxRoomsPerAddr", 15u) == 0) {
            if (seen_mask & (1u << 2)) return false;
            seen_mask |= (1u << 2);
            if (!ol_parse_int(json, json_len, &pos, SH_ONLINE_LIMIT_MAX, &num)) return false;
            v.max_rooms_per_addr = num;
            v.has_max_rooms_per_addr = 1u;
        } else if (klen == 17u && memcmp(kptr, "maxMatchesPerAddr", 17u) == 0) {
            if (seen_mask & (1u << 3)) return false;
            seen_mask |= (1u << 3);
            if (!ol_parse_int(json, json_len, &pos, SH_ONLINE_LIMIT_MAX, &num)) return false;
            v.max_matches_per_addr = num;
            v.has_max_matches_per_addr = 1u;
        } else if (klen == 7u && memcmp(kptr, "maxBots", 7u) == 0) {
            if (seen_mask & (1u << 4)) return false;
            seen_mask |= (1u << 4);
            if (!ol_parse_int(json, json_len, &pos, SH_ONLINE_LIMIT_MAX, &num)) return false;
            v.max_bots = num;
            v.has_max_bots = 1u;
        } else if (klen == 14u && memcmp(kptr, "maxBotsPerAddr", 14u) == 0) {
            if (seen_mask & (1u << 5)) return false;
            seen_mask |= (1u << 5);
            if (!ol_parse_int(json, json_len, &pos, SH_ONLINE_LIMIT_MAX, &num)) return false;
            v.max_bots_per_addr = num;
            v.has_max_bots_per_addr = 1u;
        } else if (klen == 11u && memcmp(kptr, "maintenance", 11u) == 0) {
            if (seen_mask & (1u << 6)) return false;
            seen_mask |= (1u << 6);
            /* Strict 0 or 1 integer ONLY (rejects JSON boolean true/false) */
            if (!ol_parse_int(json, json_len, &pos, 1, &num)) return false;
            v.maintenance = (num == 1);
        } else {
            /* Unknown key -> fail closed */
            return false;
        }

        ol_skip_ws(json, json_len, &pos);
        if (pos >= json_len) return false;
        if (json[pos] == ',') {
            pos++;
            continue;
        }
        if (json[pos] == '}') {
            pos++;
            break;
        }
        return false;
    }

    ol_skip_ws(json, json_len, &pos);
    if (pos != json_len) return false;

    *out_values = v;
    return true;
}

SH_API bool sh_online_limit_init(
    ShOnlineLimit *ol,
    const char *path,
    int64_t poll_ms,
    ShMaintenanceChangeFn on_maintenance,
    void *user_data) {
    if (!ol || !path || path[0] == '\0') return false;
    size_t plen = strnlen(path, SH_ONLINE_LIMIT_PATH_MAX);
    if (plen == 0 || plen >= SH_ONLINE_LIMIT_PATH_MAX) return false;

    memset(ol, 0, sizeof(*ol));
    memcpy(ol->path, path, plen + 1u);
    if (poll_ms <= 0) {
        ol->poll_ms = SH_ONLINE_LIMIT_DEFAULT_POLL_MS;
    } else if (poll_ms < SH_ONLINE_LIMIT_MIN_POLL_MS) {
        ol->poll_ms = SH_ONLINE_LIMIT_MIN_POLL_MS;
    } else {
        ol->poll_ms = poll_ms;
    }
    ol->last_poll_ms = INT64_MIN;
    ol->on_maintenance = on_maintenance;
    ol->user_data = user_data;
    return true;
}

static bool ol_read_file(const char *path, char *buf, size_t max_bytes, size_t *out_len) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    size_t total = 0;
    for (;;) {
        ssize_t n = read(fd, buf + total, max_bytes - total);
        if (n > 0) {
            total += (size_t)n;
            if (total == max_bytes) {
                /* Probe 1 extra byte to reject oversized files */
                char extra = 0;
                ssize_t m = read(fd, &extra, 1u);
                close(fd);
                if (m != 0) return false;
                *out_len = total;
                return true;
            }
            continue;
        }
        if (n == 0) {
            close(fd);
            *out_len = total;
            return true;
        }
        if (errno == EINTR) continue;
        close(fd);
        return false;
    }
}

SH_API bool sh_online_limit_poll(ShOnlineLimit *ol, int64_t now_ms, bool force) {
    if (!ol || ol->path[0] == '\0') return false;
    if (!force && ol->last_poll_ms != INT64_MIN && (now_ms - ol->last_poll_ms) < ol->poll_ms) {
        return false;
    }
    ol->last_poll_ms = now_ms;

    struct stat st;
    if (stat(ol->path, &st) != 0) {
        if (errno == ENOENT) {
            if (!ol->is_missing) {
                bool prev_maint = ol->values.maintenance;
                ShOnlineLimitValues zero_vals;
                memset(&zero_vals, 0, sizeof(zero_vals));
                bool changed = (memcmp(&ol->values, &zero_vals, sizeof(zero_vals)) != 0);
                ol->values = zero_vals;
                ol->is_missing = true;
                ol->has_stamp = false;
                if (prev_maint && ol->on_maintenance) {
                    ol->on_maintenance(false, ol->user_data);
                }
                return changed || prev_maint;
            }
            return false;
        }
        ol->error_count++;
        return false;
    }

    int64_t m_sec  = (int64_t)st.st_mtim.tv_sec;
    int64_t m_nsec = (int64_t)st.st_mtim.tv_nsec;
    int64_t f_size = (int64_t)st.st_size;
    uint64_t f_ino = (uint64_t)st.st_ino;

    if (ol->has_stamp && !ol->is_missing &&
        ol->stamp_mtime_sec == m_sec &&
        ol->stamp_mtime_nsec == m_nsec &&
        ol->stamp_size == f_size &&
        ol->stamp_ino == f_ino) {
        return false;
    }

    ol->has_stamp = true;
    ol->is_missing = false;
    ol->stamp_mtime_sec = m_sec;
    ol->stamp_mtime_nsec = m_nsec;
    ol->stamp_size = f_size;
    ol->stamp_ino = f_ino;

    char file_buf[65536];
    size_t file_len = 0;
    if (!ol_read_file(ol->path, file_buf, sizeof(file_buf), &file_len)) {
        ol->error_count++;
        return false;
    }

    ShOnlineLimitValues parsed;
    if (!sh_online_limit_parse(file_buf, file_len, &parsed)) {
        /* Fail closed: preserve ALL previous values */
        ol->error_count++;
        return false;
    }

    bool prev_maint = ol->values.maintenance;
    bool changed = (memcmp(&ol->values, &parsed, sizeof(parsed)) != 0);
    ol->values = parsed;
    ol->reload_count++;
    if (parsed.maintenance != prev_maint && ol->on_maintenance) {
        ol->on_maintenance(parsed.maintenance, ol->user_data);
    }
    return changed;
}

/* =========================================================================
 * B6. Keyring, Signed Identity Cookies (id1.*) & Match Receipts (rc1.*)
 * ========================================================================= */

static const ShKeyGen *keyring_find(const ShKeyring *ring, const char *label, size_t label_len) {
    if (!ring || ring->count == 0 || ring->count > SH_KEYRING_MAX_KEYS) return NULL;
    for (size_t i = 0; i < ring->count; i++) {
        size_t gl = strlen(ring->gens[i].label);
        if (gl == label_len && memcmp(ring->gens[i].label, label, gl) == 0) {
            return &ring->gens[i];
        }
    }
    return NULL;
}

SH_API bool sh_keyring_init(
    ShKeyring *ring, const char *label, const uint8_t *key, size_t key_len) {
    if (!ring || !is_key_label(label)) return false;
    memset(ring, 0, sizeof(*ring));
    if (!sh_store_hmac_key(ring->gens[0].key, &ring->gens[0].key_len, key, key_len)) {
        return false;
    }
    memcpy(ring->gens[0].label, label, strlen(label) + 1u);
    ring->count = 1u;
    ring->ephemeral = false;
    return true;
}

SH_API bool sh_keyring_add_previous(
    ShKeyring *ring, const char *label, const uint8_t *key, size_t key_len) {
    if (!ring || ring->count != 1u || !is_key_label(label)) return false;
    if (strcmp(ring->gens[0].label, label) == 0) return false;
    if (!sh_store_hmac_key(ring->gens[1].key, &ring->gens[1].key_len, key, key_len)) {
        return false;
    }
    memcpy(ring->gens[1].label, label, strlen(label) + 1u);
    ring->count = 2u;
    return true;
}

SH_API bool sh_keyring_rotate(
    ShKeyring *ring, const char *new_label, const uint8_t *new_key, size_t new_key_len) {
    if (!ring || ring->count == 0 || ring->count > SH_KEYRING_MAX_KEYS) return false;
    if (!is_key_label(new_label)) return false;
    if (strcmp(ring->gens[0].label, new_label) == 0) return false;

    ShKeyGen next;
    memset(&next, 0, sizeof(next));
    if (!sh_store_hmac_key(next.key, &next.key_len, new_key, new_key_len)) return false;
    memcpy(next.label, new_label, strlen(new_label) + 1u);

    ring->gens[1] = ring->gens[0];
    ring->gens[0] = next;
    ring->count = 2u;
    return true;
}

static bool decode_key_b64_any(
    const char *in, size_t len, uint8_t *out, size_t out_cap, size_t *out_len) {
    if (len == 0 || len > 512u) return false;
    /* Normalize base64/base64url with optional '=' padding (matches identity.js parseKeyring) */
    char norm[512];
    size_t pad = 0;
    size_t n = 0;
    for (size_t i = 0; i < len; i++) {
        char c = in[i];
        if (c == '=') {
            pad++;
            if (pad > 2u) return false;
            continue;
        }
        if (pad > 0) return false;
        if (c == '+') c = '-';
        else if (c == '/') c = '_';
        else if (!is_ascii_alnum((unsigned char)c) && c != '-' && c != '_') return false;
        norm[n++] = c;
    }
    /* Accept padded or unpadded base64url; decode loosely on trailing bits like Node Buffer.from(..., 'base64')
     * by zeroing any non-canonical tail only if canonical decode fails? No, standard key files are valid base64. */
    if ((n & 3u) == 1u) return false;
    size_t dec = 0;
    if (!sh_b64url_decode(norm, n, out, out_cap, &dec)) return false;
    *out_len = dec;
    return true;
}

SH_API bool sh_keyring_parse(ShKeyring *ring, const char *text, size_t text_len) {
    if (!ring || !text) return false;
    ShKeyring tmp;
    memset(&tmp, 0, sizeof(tmp));

    size_t pos = 0;
    while (pos < text_len) {
        size_t line_end = pos;
        while (line_end < text_len && text[line_end] != '\n' && text[line_end] != '\r') {
            line_end++;
        }
        size_t lstart = pos;
        size_t lend = line_end;
        while (lstart < lend && (text[lstart] == ' ' || text[lstart] == '\t')) lstart++;
        while (lend > lstart && (text[lend - 1u] == ' ' || text[lend - 1u] == '\t')) lend--;

        if (lstart < lend && text[lstart] != '#') {
            size_t tok1_end = lstart;
            while (tok1_end < lend && text[tok1_end] != ' ' && text[tok1_end] != '\t') tok1_end++;
            size_t tok2_start = tok1_end;
            while (tok2_start < lend && (text[tok2_start] == ' ' || text[tok2_start] == '\t')) tok2_start++;
            if (tok2_start >= lend) return false;
            /* Ensure no 3rd token */
            for (size_t k = tok2_start; k < lend; k++) {
                if (text[k] == ' ' || text[k] == '\t') return false;
            }

            size_t label_len = tok1_end - lstart;
            if (!is_key_label_n(text + lstart, label_len)) return false;
            if (tmp.count >= SH_KEYRING_MAX_KEYS) return false;

            char label[SH_KEY_LABEL_MAX + 1u];
            memcpy(label, text + lstart, label_len);
            label[label_len] = '\0';
            if (tmp.count == 1u && strcmp(tmp.gens[0].label, label) == 0) return false;

            uint8_t key_bytes[384];
            size_t key_len = 0;
            if (!decode_key_b64_any(text + tok2_start, lend - tok2_start,
                                    key_bytes, sizeof(key_bytes), &key_len) ||
                key_len < SH_SHA256_DIGEST_SIZE) {
                sh_zero_mem(key_bytes, sizeof(key_bytes));
                return false;
            }
            if (!sh_store_hmac_key(tmp.gens[tmp.count].key, &tmp.gens[tmp.count].key_len,
                                   key_bytes, key_len)) {
                sh_zero_mem(key_bytes, sizeof(key_bytes));
                return false;
            }
            sh_zero_mem(key_bytes, sizeof(key_bytes));
            memcpy(tmp.gens[tmp.count].label, label, label_len + 1u);
            tmp.count++;
        }

        pos = line_end;
        if (pos < text_len && text[pos] == '\r') pos++;
        if (pos < text_len && text[pos] == '\n') pos++;
    }

    if (tmp.count == 0) return false;
    *ring = tmp;
    return true;
}

/* Split dot-separated string into exact_parts slices */
typedef struct ShSlice {
    const char *ptr;
    size_t      len;
} ShSlice;

static bool split_dots(const char *s, size_t len, ShSlice *parts, size_t exact_parts) {
    size_t count = 0;
    size_t start = 0;
    for (size_t i = 0; i <= len; i++) {
        if (i == len || s[i] == '.') {
            if (count >= exact_parts) return false;
            parts[count].ptr = s + start;
            parts[count].len = i - start;
            count++;
            start = i + 1u;
        }
    }
    return count == exact_parts;
}

SH_API bool sh_identity_issue(
    const ShKeyring *ring,
    const ShIdentity *prev,
    int64_t now_ms,
    const uint8_t *opt_id16,
    ShIdentity *out_id) {
    if (!ring || ring->count == 0 || !out_id) return false;
    if (now_ms < 0 || now_ms > SH_MAX_SAFE_INT) return false;

    const ShKeyGen *gen = &ring->gens[0];
    ShIdentity id_out;
    memset(&id_out, 0, sizeof(id_out));
    memcpy(id_out.k, gen->label, strlen(gen->label) + 1u);
    id_out.iat = now_ms;

    if (prev) {
        if (!is_canonical_b16_n(prev->id, strnlen(prev->id, 23u)) ||
            !is_canonical_b16_n(prev->sub, strnlen(prev->sub, 23u))) {
            return false;
        }
        memcpy(id_out.id, prev->id, 23u);
        memcpy(id_out.sub, prev->sub, 23u);
    } else {
        uint8_t raw_id[16];
        if (opt_id16) {
            memcpy(raw_id, opt_id16, 16u);
        } else {
            if (!sh_random_bytes(raw_id, sizeof(raw_id))) return false;
        }
        if (sh_b64url_encode(raw_id, 16u, id_out.id, sizeof(id_out.id)) != 22u) return false;

        /* sub = b64url(HMAC_SHA256(key, "sub|" + id)[0..15]) */
        char sub_msg[32];
        memcpy(sub_msg, "sub|", 4u);
        memcpy(sub_msg + 4u, id_out.id, 22u);
        uint8_t sub_hmac[SH_SHA256_DIGEST_SIZE];
        sh_hmac_sha256(gen->key, gen->key_len, (const uint8_t *)sub_msg, 26u, sub_hmac);
        if (sh_b64url_encode(sub_hmac, 16u, id_out.sub, sizeof(id_out.sub)) != 22u) return false;
    }

    char body[SH_IDENTITY_MAX_LEN];
    int blen = snprintf(
        body, sizeof(body),
        "id1.%s.%s.%s.%" PRId64,
        id_out.k, id_out.id, id_out.sub, id_out.iat);
    if (blen <= 0 || (size_t)blen >= sizeof(body)) return false;

    uint8_t mac[SH_SHA256_DIGEST_SIZE];
    sh_hmac_sha256(gen->key, gen->key_len, (const uint8_t *)body, (size_t)blen, mac);
    char mac_b64[44];
    if (sh_b64url_encode(mac, sizeof(mac), mac_b64, sizeof(mac_b64)) != 43u) return false;

    size_t total = (size_t)blen + 1u + 43u;
    if (total > SH_IDENTITY_MAX_LEN) return false;

    memcpy(id_out.token, body, (size_t)blen);
    id_out.token[blen] = '.';
    memcpy(id_out.token + blen + 1u, mac_b64, 43u);
    id_out.token[total] = '\0';

    *out_id = id_out;
    return true;
}

SH_API bool sh_identity_verify(
    const ShKeyring *ring,
    const char *token, size_t token_len,
    int64_t now_ms,
    ShIdentity *out_id) {
    if (!ring || ring->count == 0 || !token) return false;
    if (token_len == 0 || token_len > SH_IDENTITY_MAX_LEN) return false;
    if (now_ms < 0 || now_ms > SH_MAX_SAFE_INT) return false;

    ShSlice p[6];
    if (!split_dots(token, token_len, p, 6u)) return false;
    if (p[0].len != 3u || memcmp(p[0].ptr, "id1", 3u) != 0) return false;
    if (!is_key_label_n(p[1].ptr, p[1].len)) return false;
    if (!is_canonical_b16_n(p[2].ptr, p[2].len)) return false;
    if (!is_canonical_b16_n(p[3].ptr, p[3].len)) return false;

    int64_t iat = 0;
    if (!parse_decimal_time(p[4].ptr, p[4].len, &iat)) return false;

    uint8_t sig_bytes[SH_SHA256_DIGEST_SIZE];
    if (!decode_canonical_mac_n(p[5].ptr, p[5].len, sig_bytes)) return false;

    const ShKeyGen *gen = keyring_find(ring, p[1].ptr, p[1].len);
    if (!gen) return false;

    /* Body is everything before the final '.' */
    size_t body_len = (size_t)((p[5].ptr - 1) - token);
    uint8_t expected[SH_SHA256_DIGEST_SIZE];
    sh_hmac_sha256(gen->key, gen->key_len, (const uint8_t *)token, body_len, expected);
    if (!sh_ct_equal(sig_bytes, expected, SH_SHA256_DIGEST_SIZE)) return false;

    if (iat > now_ms + SH_RECEIPT_FUTURE_SKEW_MS) return false;

    if (out_id) {
        memset(out_id, 0, sizeof(*out_id));
        memcpy(out_id->token, token, token_len);
        out_id->token[token_len] = '\0';
        memcpy(out_id->k, p[1].ptr, p[1].len);
        out_id->k[p[1].len] = '\0';
        memcpy(out_id->id, p[2].ptr, 22u);
        out_id->id[22] = '\0';
        memcpy(out_id->sub, p[3].ptr, 22u);
        out_id->sub[22] = '\0';
        out_id->iat = iat;
    }
    return true;
}

SH_API size_t sh_receipt_issue(
    const ShKeyring *ring,
    const ShReceipt *fields,
    int64_t now_ms,
    char *out_rc, size_t out_cap) {
    if (!ring || ring->count == 0 || !fields || !out_rc || out_cap == 0) return 0;
    if (now_ms < 0 || now_ms > SH_MAX_SAFE_INT) return 0;

    const ShKeyGen *gen = &ring->gens[0];
    if (!is_canonical_b16_n(fields->sub, strnlen(fields->sub, 23u))) return 0;

    char rec[17];
    if (fields->rec[0] == '\0') {
        uint8_t raw[12];
        if (!sh_random_bytes(raw, sizeof(raw))) return 0;
        if (sh_b64url_encode(raw, sizeof(raw), rec, sizeof(rec)) != 16u) return 0;
    } else {
        if (!is_canonical_b12_n(fields->rec, strnlen(fields->rec, 17u))) return 0;
        memcpy(rec, fields->rec, 17u);
    }

    if (strcmp(fields->mode, "solo") != 0 && strcmp(fields->mode, "coop") != 0) return 0;
    if (!is_valid_diff_n(fields->diff, strnlen(fields->diff, 16u))) return 0;
    if (!is_valid_ver_n(fields->ver, strnlen(fields->ver, 64u))) return 0;
    if (fields->w > 1u || fields->rp > SH_RECEIPT_MAX_ROUNDS ||
        fields->tr > SH_RECEIPT_MAX_TROPHIES ||
        fields->ai > 1u || fields->mod > 1u || fields->elo > 1u) {
        return 0;
    }

    char body[SH_RECEIPT_MAX_LEN];
    int blen = snprintf(
        body, sizeof(body),
        "rc1.%s.%s.%s.%s.%s.%s.%u.%u.%u.%u.%u.%u.%" PRId64,
        gen->label, fields->sub, rec, fields->mode, fields->diff, fields->ver,
        (unsigned)fields->w, (unsigned)fields->rp, (unsigned)fields->tr,
        (unsigned)fields->ai, (unsigned)fields->mod, (unsigned)fields->elo,
        now_ms);
    if (blen <= 0 || (size_t)blen >= sizeof(body)) return 0;

    uint8_t mac[SH_SHA256_DIGEST_SIZE];
    sh_hmac_sha256(gen->key, gen->key_len, (const uint8_t *)body, (size_t)blen, mac);
    char mac_b64[44];
    if (sh_b64url_encode(mac, sizeof(mac), mac_b64, sizeof(mac_b64)) != 43u) return 0;

    size_t total = (size_t)blen + 1u + 43u;
    if (total > SH_RECEIPT_MAX_LEN || total + 1u > out_cap) return 0;

    memcpy(out_rc, body, (size_t)blen);
    out_rc[blen] = '.';
    memcpy(out_rc + blen + 1u, mac_b64, 43u);
    out_rc[total] = '\0';
    return total;
}

SH_API bool sh_receipt_verify(
    const ShKeyring *ring,
    const char *rc, size_t rc_len,
    int64_t now_ms,
    ShReceipt *out_fields) {
    if (!ring || ring->count == 0 || !rc) return false;
    if (rc_len == 0 || rc_len > SH_RECEIPT_MAX_LEN) return false;
    if (now_ms < 0 || now_ms > SH_MAX_SAFE_INT) return false;

    ShSlice p[15];
    if (!split_dots(rc, rc_len, p, 15u)) return false;

    if (p[0].len != 3u || memcmp(p[0].ptr, "rc1", 3u) != 0) return false;
    if (!is_key_label_n(p[1].ptr, p[1].len)) return false;
    if (!is_canonical_b16_n(p[2].ptr, p[2].len)) return false;
    if (!is_canonical_b12_n(p[3].ptr, p[3].len)) return false;

    bool mode_ok = (p[4].len == 4u &&
                    (memcmp(p[4].ptr, "solo", 4u) == 0 || memcmp(p[4].ptr, "coop", 4u) == 0));
    if (!mode_ok) return false;
    if (!is_valid_diff_n(p[5].ptr, p[5].len)) return false;
    if (!is_valid_ver_n(p[6].ptr, p[6].len)) return false;

    if (p[7].len != 1u || (p[7].ptr[0] != '0' && p[7].ptr[0] != '1')) return false;
    uint8_t rp = 0, tr = 0;
    if (!parse_small_uint(p[8].ptr, p[8].len, &rp)) return false;
    if (!parse_small_uint(p[9].ptr, p[9].len, &tr)) return false;
    if (p[10].len != 1u || (p[10].ptr[0] != '0' && p[10].ptr[0] != '1')) return false;
    if (p[11].len != 1u || (p[11].ptr[0] != '0' && p[11].ptr[0] != '1')) return false;
    if (p[12].len != 1u || (p[12].ptr[0] != '0' && p[12].ptr[0] != '1')) return false;

    int64_t at = 0;
    if (!parse_decimal_time(p[13].ptr, p[13].len, &at)) return false;

    uint8_t sig_bytes[SH_SHA256_DIGEST_SIZE];
    if (!decode_canonical_mac_n(p[14].ptr, p[14].len, sig_bytes)) return false;

    const ShKeyGen *gen = keyring_find(ring, p[1].ptr, p[1].len);
    if (!gen) return false;

    size_t body_len = (size_t)((p[14].ptr - 1) - rc);
    uint8_t expected[SH_SHA256_DIGEST_SIZE];
    sh_hmac_sha256(gen->key, gen->key_len, (const uint8_t *)rc, body_len, expected);
    if (!sh_ct_equal(sig_bytes, expected, SH_SHA256_DIGEST_SIZE)) return false;

    if (at > now_ms + SH_RECEIPT_FUTURE_SKEW_MS) return false;

    if (out_fields) {
        memset(out_fields, 0, sizeof(*out_fields));
        memcpy(out_fields->k, p[1].ptr, p[1].len);
        memcpy(out_fields->sub, p[2].ptr, 22u);
        memcpy(out_fields->rec, p[3].ptr, 16u);
        memcpy(out_fields->mode, p[4].ptr, 4u);
        memcpy(out_fields->diff, p[5].ptr, p[5].len);
        memcpy(out_fields->ver, p[6].ptr, p[6].len);
        out_fields->w   = (uint8_t)(p[7].ptr[0] == '1');
        out_fields->rp  = rp;
        out_fields->tr  = tr;
        out_fields->ai  = (uint8_t)(p[10].ptr[0] == '1');
        out_fields->mod = (uint8_t)(p[11].ptr[0] == '1');
        out_fields->elo = (uint8_t)(p[12].ptr[0] == '1');
        out_fields->at  = at;
    }
    return true;
}

/* =========================================================================
 * B7. 24 KiB Cluster Receipt Chunker (end.chunk / end.commit)
 * ========================================================================= */

typedef enum ShChunkRecState {
    SH_REC_EMPTY     = 0,
    SH_REC_RECEIVING = 1,
    SH_REC_APPLIED   = 2
} ShChunkRecState;

struct ShReceiptChunkRecord {
    ShChunkRecState    state;
    char               node_id[SH_TICKET_MAX_STR + 1u];
    ShReceiptChunkMeta meta;
    int64_t            until_ms;
    uint32_t           received_count;
    uint8_t           *buf;
    uint8_t           *part_present;
    uint8_t          (*part_hashes)[SH_SHA256_DIGEST_SIZE];
};

static bool chunk_meta_valid(const ShReceiptChunkMeta *m) {
    if (!m) return false;
    if (!is_safe_id(m->assignment_id, SH_TICKET_MAX_STR)) return false;
    if (!is_safe_id(m->node_generation, SH_TICKET_MAX_STR)) return false;
    if (m->actor_generation < 1 || m->actor_generation > SH_MAX_SAFE_INT) return false;
    if (m->total_bytes == 0 || m->total_bytes > SH_RECEIPT_MAX_PAYLOAD_BYTES) return false;
    uint32_t expected_parts = (m->total_bytes + SH_RECEIPT_CHUNK_BYTES - 1u) / SH_RECEIPT_CHUNK_BYTES;
    if (m->parts != expected_parts || m->parts == 0 || m->parts > SH_RECEIPT_MAX_PARTS) return false;
    uint8_t tmp[SH_SHA256_DIGEST_SIZE];
    size_t dec = 0;
    if (strnlen(m->sha256, 65u) != 64u ||
        !sh_hex_decode_lower(m->sha256, 64u, tmp, sizeof(tmp), &dec) ||
        dec != SH_SHA256_DIGEST_SIZE) {
        return false;
    }
    return true;
}

static bool chunk_meta_equal(const ShReceiptChunkMeta *a, const ShReceiptChunkMeta *b) {
    return strcmp(a->assignment_id, b->assignment_id) == 0 &&
           strcmp(a->node_generation, b->node_generation) == 0 &&
           a->actor_generation == b->actor_generation &&
           a->parts == b->parts &&
           a->total_bytes == b->total_bytes &&
           strcmp(a->sha256, b->sha256) == 0;
}

SH_API bool sh_receipt_chunker_prepare(
    const char *assignment_id,
    const char *node_generation,
    int64_t actor_generation,
    const uint8_t *payload, size_t payload_len,
    ShReceiptChunkMeta *out_meta) {
    if (!out_meta || !payload) return false;
    if (!is_safe_id(assignment_id, SH_TICKET_MAX_STR)) return false;
    if (!is_safe_id(node_generation, SH_TICKET_MAX_STR)) return false;
    if (actor_generation < 1 || actor_generation > SH_MAX_SAFE_INT) return false;
    if (payload_len == 0 || payload_len > SH_RECEIPT_MAX_PAYLOAD_BYTES) return false;
    if (!is_valid_utf8(payload, payload_len)) return false;

    memset(out_meta, 0, sizeof(*out_meta));
    memcpy(out_meta->assignment_id, assignment_id, strlen(assignment_id) + 1u);
    memcpy(out_meta->node_generation, node_generation, strlen(node_generation) + 1u);
    out_meta->actor_generation = actor_generation;
    out_meta->total_bytes = (uint32_t)payload_len;
    out_meta->parts = (uint32_t)((payload_len + SH_RECEIPT_CHUNK_BYTES - 1u) / SH_RECEIPT_CHUNK_BYTES);

    uint8_t digest[SH_SHA256_DIGEST_SIZE];
    sh_sha256(payload, payload_len, digest);
    sh_hex_encode(digest, sizeof(digest), out_meta->sha256, sizeof(out_meta->sha256));
    return true;
}

SH_API size_t sh_receipt_chunker_slice(
    const uint8_t *payload, size_t payload_len,
    uint32_t part_index,
    char *out_b64url, size_t out_cap) {
    if (!payload || payload_len == 0 || payload_len > SH_RECEIPT_MAX_PAYLOAD_BYTES) return 0;
    if (!out_b64url || out_cap == 0) return 0;
    size_t offset = (size_t)part_index * SH_RECEIPT_CHUNK_BYTES;
    if (offset >= payload_len) return 0;
    size_t remain = payload_len - offset;
    size_t slice_len = remain < SH_RECEIPT_CHUNK_BYTES ? remain : SH_RECEIPT_CHUNK_BYTES;
    return sh_b64url_encode(payload + offset, slice_len, out_b64url, out_cap);
}

static void chunk_record_clear(ShReceiptChunker *rc, ShReceiptChunkRecord *rec) {
    if (rec->state == SH_REC_EMPTY) return;
    if (rec->state == SH_REC_RECEIVING && rec->buf) {
        if (rc->buffered_bytes >= rec->meta.total_bytes) {
            rc->buffered_bytes -= rec->meta.total_bytes;
        } else {
            rc->buffered_bytes = 0;
        }
    }
    free(rec->buf);
    free(rec->part_present);
    free(rec->part_hashes);
    memset(rec, 0, sizeof(*rec));
    if (rc->active_records > 0) rc->active_records--;
}

SH_API bool sh_receipt_chunker_init(
    ShReceiptChunker *rc,
    int64_t ttl_ms,
    uint32_t max_records,
    size_t max_buffered_bytes) {
    if (!rc) return false;
    memset(rc, 0, sizeof(*rc));

    if (ttl_ms == 0) ttl_ms = SH_RECEIPT_DEFAULT_TTL_MS;
    if (ttl_ms < 1 || ttl_ms > SH_RECEIPT_MAX_TTL_MS) return false;
    if (max_records == 0) max_records = SH_RECEIPT_MAX_RECORDS;
    if (max_records > SH_RECEIPT_MAX_RECORDS) return false;
    if (max_buffered_bytes == 0) max_buffered_bytes = SH_RECEIPT_MAX_BUFFERED_BYTES;
    if (max_buffered_bytes > SH_RECEIPT_MAX_BUFFERED_BYTES) return false;

    ShReceiptChunkRecord *recs =
        (ShReceiptChunkRecord *)calloc(max_records, sizeof(ShReceiptChunkRecord));
    if (!recs) return false;

    rc->records = recs;
    rc->max_records = max_records;
    rc->active_records = 0;
    rc->max_buffered_bytes = max_buffered_bytes;
    rc->buffered_bytes = 0;
    rc->ttl_ms = ttl_ms;
    return true;
}

SH_API void sh_receipt_chunker_destroy(ShReceiptChunker *rc) {
    if (!rc) return;
    if (rc->records) {
        for (uint32_t i = 0; i < rc->max_records; i++) {
            chunk_record_clear(rc, &rc->records[i]);
        }
        free(rc->records);
    }
    memset(rc, 0, sizeof(*rc));
}

SH_API void sh_receipt_chunker_sweep(ShReceiptChunker *rc, int64_t now_ms) {
    if (!rc || !rc->records) return;
    for (uint32_t i = 0; i < rc->max_records; i++) {
        ShReceiptChunkRecord *rec = &rc->records[i];
        if (rec->state != SH_REC_EMPTY && rec->until_ms <= now_ms) {
            chunk_record_clear(rc, rec);
        }
    }
}

static ShReceiptChunkRecord *chunk_find_record(
    ShReceiptChunker *rc, const char *assignment_id, ShReceiptChunkRecord **out_free) {
    ShReceiptChunkRecord *free_slot = NULL;
    for (uint32_t i = 0; i < rc->max_records; i++) {
        ShReceiptChunkRecord *rec = &rc->records[i];
        if (rec->state == SH_REC_EMPTY) {
            if (!free_slot) free_slot = rec;
        } else if (strcmp(rec->meta.assignment_id, assignment_id) == 0) {
            if (out_free) *out_free = free_slot;
            return rec;
        }
    }
    if (out_free) *out_free = free_slot;
    return NULL;
}

SH_API ShReceiptChunkStatus sh_receipt_chunker_put_chunk(
    ShReceiptChunker *rc,
    const char *node_id,
    const ShReceiptChunkMeta *meta,
    uint32_t part_index,
    const char *b64url_data, size_t b64url_len,
    int64_t now_ms) {
    if (!rc || !rc->records || !is_safe_id(node_id, SH_TICKET_MAX_STR) ||
        !chunk_meta_valid(meta) || !b64url_data) {
        return SH_CHUNK_BAD_REQUEST;
    }
    if (part_index >= meta->parts) return SH_CHUNK_BAD_REQUEST;
    if (now_ms < 0 || now_ms > SH_MAX_SAFE_INT - rc->ttl_ms) return SH_CHUNK_BAD_REQUEST;

    /* Exact expected slice size & canonical base64url length */
    size_t offset = (size_t)part_index * SH_RECEIPT_CHUNK_BYTES;
    size_t remain = (size_t)meta->total_bytes - offset;
    size_t expected_size = remain < SH_RECEIPT_CHUNK_BYTES ? remain : SH_RECEIPT_CHUNK_BYTES;
    size_t expected_b64 = sh_b64url_encoded_len(expected_size);
    if (b64url_len != expected_b64) return SH_CHUNK_BAD_REQUEST;

    uint8_t decoded[SH_RECEIPT_CHUNK_BYTES];
    size_t dec_len = 0;
    if (!sh_b64url_decode(b64url_data, b64url_len, decoded, sizeof(decoded), &dec_len) ||
        dec_len != expected_size) {
        return SH_CHUNK_BAD_REQUEST;
    }

    uint8_t part_digest[SH_SHA256_DIGEST_SIZE];
    sh_sha256(decoded, dec_len, part_digest);

    sh_receipt_chunker_sweep(rc, now_ms);

    ShReceiptChunkRecord *free_slot = NULL;
    ShReceiptChunkRecord *rec = chunk_find_record(rc, meta->assignment_id, &free_slot);
    if (rec) {
        if (strcmp(rec->node_id, node_id) != 0 || !chunk_meta_equal(&rec->meta, meta)) {
            return SH_CHUNK_CONFLICT;
        }
        if (rec->part_present[part_index]) {
            if (!sh_ct_equal(rec->part_hashes[part_index], part_digest, SH_SHA256_DIGEST_SIZE)) {
                return SH_CHUNK_CONFLICT;
            }
            return SH_CHUNK_DUPLICATE;
        }
        if (rec->state == SH_REC_APPLIED) {
            return SH_CHUNK_CONFLICT;
        }
    } else {
        if (!free_slot || rc->active_records >= rc->max_records ||
            rc->buffered_bytes + meta->total_bytes > rc->max_buffered_bytes) {
            return SH_CHUNK_BUSY;
        }
        uint8_t *buf = (uint8_t *)malloc(meta->total_bytes);
        uint8_t *present = (uint8_t *)calloc(meta->parts, 1u);
        uint8_t (*hashes)[SH_SHA256_DIGEST_SIZE] =
            (uint8_t (*)[SH_SHA256_DIGEST_SIZE])calloc(meta->parts, SH_SHA256_DIGEST_SIZE);
        if (!buf || !present || !hashes) {
            free(buf);
            free(present);
            free(hashes);
            return SH_CHUNK_BUSY;
        }
        rec = free_slot;
        rec->state = SH_REC_RECEIVING;
        memcpy(rec->node_id, node_id, strlen(node_id) + 1u);
        rec->meta = *meta;
        rec->until_ms = now_ms + rc->ttl_ms;
        rec->received_count = 0;
        rec->buf = buf;
        rec->part_present = present;
        rec->part_hashes = hashes;
        rc->active_records++;
        rc->buffered_bytes += meta->total_bytes;
    }

    memcpy(rec->buf + offset, decoded, dec_len);
    memcpy(rec->part_hashes[part_index], part_digest, SH_SHA256_DIGEST_SIZE);
    rec->part_present[part_index] = 1u;
    rec->received_count++;
    return SH_CHUNK_OK;
}

SH_API ShReceiptChunkStatus sh_receipt_chunker_commit(
    ShReceiptChunker *rc,
    const char *node_id,
    const ShReceiptChunkMeta *meta,
    int64_t now_ms,
    uint8_t *out_payload, size_t out_cap,
    size_t *out_len) {
    if (!rc || !rc->records || !is_safe_id(node_id, SH_TICKET_MAX_STR) ||
        !chunk_meta_valid(meta)) {
        return SH_CHUNK_BAD_REQUEST;
    }
    if (now_ms < 0 || now_ms > SH_MAX_SAFE_INT - rc->ttl_ms) return SH_CHUNK_BAD_REQUEST;

    sh_receipt_chunker_sweep(rc, now_ms);

    ShReceiptChunkRecord *rec = chunk_find_record(rc, meta->assignment_id, NULL);
    if (!rec) return SH_CHUNK_NOT_READY;
    if (strcmp(rec->node_id, node_id) != 0 || !chunk_meta_equal(&rec->meta, meta)) {
        return SH_CHUNK_CONFLICT;
    }
    if (rec->state == SH_REC_APPLIED) {
        if (out_len) *out_len = 0;
        return SH_CHUNK_DUPLICATE;
    }
    if (rec->received_count != meta->parts) {
        return SH_CHUNK_NOT_READY;
    }

    /* Full-payload SHA-256 verification and strict UTF-8 validation */
    uint8_t actual_hash[SH_SHA256_DIGEST_SIZE];
    uint8_t expected_hash[SH_SHA256_DIGEST_SIZE];
    size_t dec = 0;
    sh_sha256(rec->buf, meta->total_bytes, actual_hash);
    if (!sh_hex_decode_lower(meta->sha256, 64u, expected_hash, sizeof(expected_hash), &dec) ||
        dec != SH_SHA256_DIGEST_SIZE ||
        !sh_ct_equal(actual_hash, expected_hash, SH_SHA256_DIGEST_SIZE) ||
        !is_valid_utf8(rec->buf, meta->total_bytes)) {
        chunk_record_clear(rc, rec);
        return SH_CHUNK_BAD_REQUEST;
    }

    if (out_payload) {
        if (out_cap < meta->total_bytes) return SH_CHUNK_BAD_REQUEST;
        memcpy(out_payload, rec->buf, meta->total_bytes);
    }
    if (out_len) *out_len = meta->total_bytes;

    /* Transition to compact idempotent tombstone */
    free(rec->buf);
    rec->buf = NULL;
    if (rc->buffered_bytes >= meta->total_bytes) {
        rc->buffered_bytes -= meta->total_bytes;
    } else {
        rc->buffered_bytes = 0;
    }
    rec->state = SH_REC_APPLIED;
    rec->until_ms = now_ms + rc->ttl_ms;
    return SH_CHUNK_OK;
}

SH_API void sh_receipt_chunker_stats(
    const ShReceiptChunker *rc,
    size_t *out_buffered_bytes,
    uint32_t *out_receiving,
    uint32_t *out_tombstones) {
    if (!rc) return;
    uint32_t receiving = 0;
    uint32_t tombstones = 0;
    if (rc->records) {
        for (uint32_t i = 0; i < rc->max_records; i++) {
            if (rc->records[i].state == SH_REC_RECEIVING) receiving++;
            else if (rc->records[i].state == SH_REC_APPLIED) tombstones++;
        }
    }
    if (out_buffered_bytes) *out_buffered_bytes = rc->buffered_bytes;
    if (out_receiving) *out_receiving = receiving;
    if (out_tombstones) *out_tombstones = tombstones;
}
